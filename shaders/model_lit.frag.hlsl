Texture2D gAlbedo : register(t0);
Texture2D gSphereMap : register(t1);
Texture2D gAoMap : register(t2);
StructuredBuffer<float4> gAOGI : register(t4); // linearized resolved: RGB = GI, A = AO
StructuredBuffer<float> gShadowVisibility : register(t5); // linearized resolved shadow visibility
SamplerState gSampler : register(s0);

cbuffer MaterialCB : register(b1)
{
    float4 gMaterialColor;
    float4 gMaterialSpecular;
    float4 gMaterialAmbient;
    float4 gMaterialEmissive;
    float4 gMaterialToon;      // x type(0 none,1 tex,2 internal) y index z sphere w edgeSize
    float4 gMaterialEdgeColor;
    float4 gMaterialExtra;     // x: 1 when a baked AO map is bound
};

cbuffer SceneCB : register(b0)
{
    row_major float4x4 gProjectionMatrix : packoffset(c0);
    row_major float4x4 gModelMatrix : packoffset(c4);
    row_major float4x4 gViewMatrix : packoffset(c8);
    float4 gCameraPosition : packoffset(c12);
    row_major float4x4 gInvViewProj : packoffset(c13);
    float4 gMoonDirection : packoffset(c17); // xyz: direction towards the moon, w: angular radius
    float4 gMoonColor : packoffset(c18);     // rgb: moonlight colour, a: ambient intensity
    float4 gSkyParams : packoffset(c19);     // x: time, z/w: 1/width, 1/height
    float4 gAOGIParams : packoffset(c20);    // x: enabled, y: GI strength, z: AO strength, w: width
    float4 gShadowParams : packoffset(c21);  // x: enabled, y: shadow strength, z/w: unused
};

// Filled by Renderer from SpotLightConfig::Output every frame.
struct SpotLightData
{
    float4 position;   // xyz: light position
    float4 target;     // xyz: point the spotlight aims at (defines direction)
    float4 color;      // rgb: light colour
    float4 params;     // x: intensity, y: range, z: inner cone (deg), w: outer cone (deg)
    float4 shadow;     // x: area-light radius, y: shadow strength (unused here)
};

StructuredBuffer<SpotLightData> gLightData : register(t3);

static float4 outFragColor;
static float3 inNormal;
static float2 inUv;
static float3 inWorldPosition;
static float4 inClipPos;

struct SPIRV_Cross_Input
{ 
    float3 inNormal : NORMAL;
    float2 inUv : TEXCOORD0;
    float3 inWorldPosition : TEXCOORD1;
    float4 svPosition : SV_Position;
};

struct SPIRV_Cross_Output
{
    float4 outFragColor : SV_Target0;
};

// Albedo / sphere textures are 8-bit sRGB content stored in BC3_UNORM, so they have to be
// decoded before any lighting math. Everything downstream is linear; the tonemap pass
// encodes again when it resolves the HDR target.
float3 SrgbToLinear(float3 c)
{
    return (c <= 0.04045f) ? (c / 12.92f) : pow((c + 0.055f) / 1.055f, 2.4f);
}

float Wrap(float ndotl, float w)
{
    return saturate((ndotl + w) / (1.0f + w));
}

float ToonRamp(float ndotl)
{
    // No toon texture is available, so approximate MMD toon ramps procedurally.
    // Internal toon03/04/06 and sink textures get a hard-ish band; softness grows with index.
    float softness = (gMaterialToon.x > 1.5f) ? 0.04f + 0.01f * gMaterialToon.y : 0.10f;
    return smoothstep(0.25f - softness, 0.25f + softness, ndotl);
}

void frag_main()
{
    float3 n = normalize(inNormal);
    float3 viewDirection = normalize(gCameraPosition.xyz - inWorldPosition);
    float4 texel = gAlbedo.Sample(gSampler, inUv);
    // z: 1 when a diffuse map is bound (per material, not derived from the texel -- the
    // old test read fully transparent texels as "no texture" and made the skirt opaque).
    float hasTexture = gMaterialExtra.z;
    float3 albedo = lerp(gMaterialColor.rgb, SrgbToLinear(texel.rgb) * gMaterialColor.rgb, hasTexture);
    if (gMaterialExtra.x > 0.5f)
    {
        // Baked ambient occlusion from the model's own AO map (same UV set).
        albedo *= gAoMap.Sample(gSampler, inUv).rgb;
    }
    float3 specColor = gMaterialSpecular.rgb;
    bool isToon = gMaterialToon.x > 0.5f;
    float specPower = (gMaterialSpecular.a < 1.0f) ? 32.0f : clamp(gMaterialSpecular.a, 1.0f, 256.0f);

    float3 diffuseSum = float3(0.0f, 0.0f, 0.0f);
    float3 specularSum = float3(0.0f, 0.0f, 0.0f);

    // ---- Spotlight: configured from config/spotlight.json and editable in the UI ----
    // The same buffer feeds the ray traced shadow light in Renderer.cpp.
    const SpotLightData light = gLightData[0];
    const float3 lightPosition = light.position.xyz;
    const float3 spotDelta = light.target.xyz - lightPosition;
    const float spotDeltaLength = length(spotDelta);
    const float3 spotAxis = (spotDeltaLength > 1e-5f)
        ? (spotDelta / spotDeltaLength)
        : float3(0.0f, -1.0f, 0.0f);
    const float spotInnerCos = cos(radians(max(light.params.z, 0.01f)));
    const float spotOuterCos = cos(radians(clamp(light.params.w, 0.01f, 89.9f)));

    float3 toLight = lightPosition - inWorldPosition;
    float distanceToLight = length(toLight);
    float3 l = toLight / max(distanceToLight, 0.0001f);

    // Cone falloff: 1 inside the inner cone, 0 outside the outer cone.
    float cosAngle = dot(-l, spotAxis);
    float cone = saturate((cosAngle - spotOuterCos) / max(spotInnerCos - spotOuterCos, 0.0001f));
    cone *= cone;

    float rangeAttenuation = saturate(1.0f - distanceToLight / max(light.params.y, 0.001f));
    rangeAttenuation *= rangeAttenuation;

    float3 lightColor = light.color.rgb * light.params.x * cone * rangeAttenuation;
    float ndotl = saturate(dot(n, l));
    // Blend the toon band with plain lambert so the terminator is not a hard step.
    float shade = isToon ? lerp(ToonRamp(ndotl), ndotl, 0.65f) : ndotl;
    float3 halfVector = normalize(l + viewDirection);
    float ndoth = saturate(dot(n, halfVector));
    diffuseSum += lightColor * 0.40f * shade;
    specularSum += lightColor * 0.20f * pow(ndoth, specPower) * step(0.0001f, ndotl);

    // Ray-traced ambient occlusion and one-bounce diffuse GI for the main view. The
    // resolved texture is loaded at the exact pixel; reflection/glass UBO slots set the
    // enable flag to zero and keep neutral values.
    float ao = 1.0f;
    float3 gi = float3(0.0f, 0.0f, 0.0f);
    // The resolved buffer is read through a root SRV. When AO/GI is disabled that SRV is a
    // small fallback UBO, so the load index must stay valid even if D3DCompile hoists the
    // load above this branch. Index 0 is always inside the fallback buffer.
    const bool aogiEnabled = gAOGIParams.x > 0.5f;
    const uint2 aogiPixel = (uint2)inClipPos.xy;
    const uint aogiWidth = max(1u, (uint)round(1.0f / max(gSkyParams.z, 1e-6f)));
    const uint aogiHeight = max(1u, (uint)round(1.0f / max(gSkyParams.w, 1e-6f)));
    // Clamp the index before loading. The compiler can hoist a load inside a bounds
    // branch above the guard; an unconditional clamped index keeps the VA in range
    // and avoids the D3DCompile miscompilation that caused a TDR when zoomed in.
    const uint2 safePixel = min(aogiPixel, uint2(aogiWidth - 1u, aogiHeight - 1u));
    const uint aogiIndex = aogiEnabled
        ? min(safePixel.y * aogiWidth + safePixel.x, aogiWidth * aogiHeight - 1u)
        : 0u;
    const float4 aogi = gAOGI.Load(aogiIndex);
    if (aogiEnabled)
    {
        ao = lerp(1.0f, saturate(aogi.a), saturate(gAOGIParams.z));
        gi = max(aogi.rgb, 0.0f) * gAOGIParams.y;
    }

    // The resolved visibility buffer is applied only to the spotlight's direct diffuse and
    // specular terms. Ambient, GI and emissive contributions stay unshadowed.
    float directShadow = 1.0f;
    const bool shadowEnabled = gShadowParams.x > 0.5f;
    const uint shadowIndex = shadowEnabled
        ? min(safePixel.y * aogiWidth + safePixel.x, aogiWidth * aogiHeight - 1u)
        : 0u;
    const float visibility = gShadowVisibility.Load(shadowIndex);
    if (shadowEnabled)
    {
        directShadow = 1.0f - (1.0f - saturate(visibility)) * saturate(gShadowParams.y);
        diffuseSum *= directShadow;
        specularSum *= directShadow;
    }

    // Moonlight is the ambient light of the scene (the light AO / GI operate on).
    const float3 ambientLight = gMaterialAmbient.rgb * gMoonColor.rgb * gMoonColor.a;
    float3 lit = albedo * (ambientLight * ao + diffuseSum + gi) +
                 specColor * albedo * specularSum * 0.45f + gMaterialEmissive.rgb;
    // MMD sphere map: 1 = multiply, 2 = add (MMD "加算"), 3 = subtexture.
    static const float kSphereAddStrength = 1.0f;
    if (gMaterialToon.z > 0.5f)
    {
        const float3 sphereNormalView = mul(float4(n, 0.0f), gViewMatrix).xyz;
        const float2 sphereUv = sphereNormalView.xy * 0.5f + 0.5f;
        const float3 sphereColor = SrgbToLinear(gSphereMap.Sample(gSampler, sphereUv).rgb);
        if (gMaterialToon.z > 1.5f && gMaterialToon.z < 2.5f)
        {
            // MMD adds the sphere map as-is. Lower kSphereAddStrength to 0.5f if the
            // highlight reads too hot on the white hair.
            lit += sphereColor * kSphereAddStrength;
        }
        else
        {
            lit *= sphereColor;
        }
    }
    // Edge/outline: MMD draws it as an inverted hull, not as a fresnel rim.
    // The rim approximation tinted the face pink and fogged the hair strands, so it is gone.
    lit = saturate(lit);
    float alpha = (hasTexture > 0.5f) ? texel.a : gMaterialColor.a;
    if (gMaterialExtra.y > 0.5f)
    {
        // Skirt layer: translucent body with a jagged (cutout) edge.
        // Texels below the cutoff are discarded; the rest keep their texture alpha
        // and are alpha-blended by the transparent PSO.
        static const float kMaskCutoff = 0.05f;
        float maskCoverage = (hasTexture > 0.5f) ? texel.a : 1.0f;
        clip(maskCoverage - kMaskCutoff);
        alpha = maskCoverage;
    }
    float transparentMask = 1.0f - step(0.999f, alpha);
    float3 clearcoat = float3(0.0f, 0.0f, 0.0f);

    if (transparentMask > 0.0f)
    {
        float3 clearcoatF0 = float3(0.04f, 0.04f, 0.04f);
        float viewNdotH = saturate(dot(n, normalize(viewDirection + l)));
        float fresnel = 0.04f + 0.96f * pow(1.0f - saturate(dot(n, viewDirection)), 5.0f);
        float clearcoatSpecular = pow(viewNdotH, 128.0f) * fresnel;
        clearcoat = clearcoatF0 * clearcoatSpecular * 2.5f * directShadow;
    }

    outFragColor = float4(lit + clearcoat, alpha);
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    inNormal = stage_input.inNormal;
    inUv = stage_input.inUv;
    inWorldPosition = stage_input.inWorldPosition;
    inClipPos = stage_input.svPosition;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.outFragColor = outFragColor;
    return stage_output;
}
