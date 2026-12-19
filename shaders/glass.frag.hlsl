// Semi-transparent glass wall. Rendered with model_lit.vert.hlsl and alpha blending.
// Material values come from MaterialCB: gMaterialColor.rgb = tint, .a = alpha,
// gMaterialExtra.x = reflectivity (Schlick F0). It also samples the same dynamic spotlight
// buffer as the model shader so the glass reacts to light changes.

Texture2D gAlbedo : register(t0);
Texture2D gSphereMap : register(t1);
Texture2D gAoMap : register(t2);
SamplerState gSampler : register(s0);

cbuffer MaterialCB : register(b1)
{
    float4 gMaterialColor;
    float4 gMaterialSpecular;
    float4 gMaterialAmbient;
    float4 gMaterialEmissive;
    float4 gMaterialToon;
    float4 gMaterialEdgeColor;
    float4 gMaterialExtra;
};

cbuffer SceneCB : register(b0)
{
    row_major float4x4 gProjectionMatrix : packoffset(c0);
    row_major float4x4 gModelMatrix : packoffset(c4);
    row_major float4x4 gViewMatrix : packoffset(c8);
    float4 gCameraPosition : packoffset(c12);
    row_major float4x4 gInvViewProj : packoffset(c13);
    float4 gMoonDirection : packoffset(c17);
    float4 gMoonColor : packoffset(c18);
    float4 gSkyParams : packoffset(c19);
};

struct SpotLightData
{
    float4 position;
    float4 target;
    float4 color;
    float4 params;
    float4 shadow;
};

StructuredBuffer<SpotLightData> gLightData : register(t3);

// Same night-sky gradient + analytic moon as sky.frag.hlsl, used for the reflection.
float3 SkyColor(float3 viewDir)
{
    const float3 toMoon = normalize(gMoonDirection.xyz);

    const float height = saturate(viewDir.y);
    static const float3 kZenith = float3(0.008f, 0.014f, 0.038f);
    static const float3 kHorizon = float3(0.045f, 0.065f, 0.115f);
    float3 sky = lerp(kHorizon, kZenith, pow(height, 0.6f));
    if (viewDir.y < 0.0f)
    {
        sky = lerp(kHorizon * 0.5f, kHorizon, saturate(1.0f + viewDir.y * 4.0f));
    }

    const float cosAngle = dot(viewDir, toMoon);
    const float radius = gMoonDirection.w;
    const float disk = smoothstep(cos(radius * 1.08f), cos(radius * 0.92f), cosAngle);
    const float mare = 0.80f + 0.20f * saturate(
        0.5f + 0.5f * sin(viewDir.x * 90.0f) * sin(viewDir.y * 110.0f));
    const float3 moon = gMoonColor.rgb * (gMoonColor.a * 4.0f) * disk * mare;
    const float halo = pow(saturate(cosAngle), 180.0f);
    return sky + moon + gMoonColor.rgb * gMoonColor.a * halo * 0.35f;
}

float4 main(float3 normal : NORMAL, float2 uv : TEXCOORD0,
            float3 worldPos : TEXCOORD1, float4 position : SV_Position) : SV_Target0
{
    const float3 n = normalize(normal);
    const float3 viewDir = normalize(gCameraPosition.xyz - worldPos);

    // Dynamic spotlight (same data as model_lit.frag.hlsl).
    const SpotLightData light = gLightData[0];
    const float3 lightPosition = light.position.xyz;
    const float3 spotDelta = light.target.xyz - lightPosition;
    const float spotDeltaLength = length(spotDelta);
    const float3 spotAxis = (spotDeltaLength > 1e-5f)
        ? (spotDelta / spotDeltaLength)
        : float3(0.0f, -1.0f, 0.0f);
    const float spotInnerCos = cos(radians(max(light.params.z, 0.01f)));
    const float spotOuterCos = cos(radians(clamp(light.params.w, 0.01f, 89.9f)));

    const float3 toLight = lightPosition - worldPos;
    const float distanceToLight = length(toLight);
    const float3 l = toLight / max(distanceToLight, 0.0001f);
    const float cosAngle = dot(-l, spotAxis);
    float cone = saturate((cosAngle - spotOuterCos) / max(spotInnerCos - spotOuterCos, 0.0001f));
    cone *= cone;
    float rangeAttenuation = saturate(1.0f - distanceToLight / max(light.params.y, 0.001f));
    rangeAttenuation *= rangeAttenuation;
    const float3 lightColor = light.color.rgb * light.params.x * cone * rangeAttenuation;

    const float ndotl = saturate(dot(n, l));
    const float3 halfVector = normalize(l + viewDir);
    const float specPower = clamp(gMaterialSpecular.a, 1.0f, 256.0f);

    const float3 ambientLight = gMaterialAmbient.rgb * gMoonColor.rgb * gMoonColor.a;
    float3 base = gMaterialColor.rgb * (ambientLight + lightColor * 0.4f * ndotl);
    base += gMaterialEmissive.rgb;

    // Fresnel-weighted sky reflection.
    const float f0 = saturate(gMaterialExtra.x);
    const float fresnel = f0 + (1.0f - f0) * pow(1.0f - saturate(dot(n, viewDir)), 5.0f);
    const float3 reflected = SkyColor(reflect(-viewDir, n));
    float3 color = lerp(base, reflected, fresnel);

    // Spot highlight on the glass surface.
    const float spec = pow(saturate(dot(n, halfVector)), specPower);
    color += lightColor * spec * gMaterialSpecular.rgb * 0.5f;

    return float4(color, saturate(gMaterialColor.a));
}
