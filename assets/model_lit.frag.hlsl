struct PointLight
{
    float3 position;
    float range;
    float3 color;
    float intensity;
};

StructuredBuffer<PointLight> gPointLights : register(t16);
Texture2D gAlbedo : register(t0);
SamplerState gSampler : register(s0);

cbuffer MaterialCB : register(b1)
{
    float4 gMaterialColor;
};

cbuffer SceneCB : register(b0)
{
    row_major float4x4 gProjectionMatrix : packoffset(c0);
    row_major float4x4 gModelMatrix : packoffset(c4);
    row_major float4x4 gViewMatrix : packoffset(c8);
    float4 gCameraPosition : packoffset(c12);
};

static float4 outFragColor;
static float3 inNormal;
static float2 inUv;
static float3 inWorldPosition;

struct SPIRV_Cross_Input
{
    float3 inNormal : NORMAL;
    float2 inUv : TEXCOORD0;
    float3 inWorldPosition : TEXCOORD1;
};

struct SPIRV_Cross_Output
{
    float4 outFragColor : SV_Target0;
};

void frag_main()
{
    float3 n = normalize(inNormal);
    float3 viewDirection = normalize(gCameraPosition.xyz - inWorldPosition);
    float4 texel = gAlbedo.Sample(gSampler, inUv);
    float hasTexture = step(0.001f, dot(texel, texel));
    float3 albedo = lerp(gMaterialColor.rgb, texel.rgb * gMaterialColor.rgb, hasTexture);
    float3 baseColor = albedo;

    float3 pointLit = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (int i = 0; i < 2; ++i)
    {
        float3 toLight = gPointLights[i].position - inWorldPosition;
        float distanceToLight = length(toLight);
        float3 l = toLight / max(distanceToLight, 0.0001f);
        float rangeAttenuation = saturate(1.0f -
                                          distanceToLight / gPointLights[i].range);
        rangeAttenuation *= rangeAttenuation;

        float ndotl = saturate(dot(n, l));
        float3 diffuse = baseColor * gPointLights[i].color *
                         (gPointLights[i].intensity * 0.45f * ndotl *
                          rangeAttenuation);

        float3 halfVector = normalize(l + viewDirection);
        float specularFactor = pow(saturate(dot(n, halfVector)), 64.0f);
        float3 specular = gPointLights[i].color *
                          (gPointLights[i].intensity * 0.9f *
                           specularFactor * rangeAttenuation);
        pointLit += diffuse + specular;
    }

    float3 dirLightDir = normalize(float3(0.0f, 0.0f, 1.0f));
    float dirNdotL = saturate(dot(n, dirLightDir));
    float3 dirLightColor = float3(1.0f, 1.0f, 1.0f);
    float dirLightIntensity = 0.75f;
    float3 dirLit = baseColor * dirLightColor * (dirLightIntensity * dirNdotL);
    float3 dirHalfVector = normalize(dirLightDir + viewDirection);
    float dirSpecularFactor = pow(saturate(dot(n, dirHalfVector)), 64.0f);
    float3 dirSpecular = dirLightColor * (0.9f * dirSpecularFactor);

    float3 ambient = baseColor * 0.70f;
    float3 lit = pointLit + dirLit + dirSpecular + ambient;
    float alpha = lerp(gMaterialColor.a, texel.a * gMaterialColor.a, hasTexture);
    float transparentMask = 1.0f - step(0.999f, alpha);
    float3 clearcoat = float3(0.0f, 0.0f, 0.0f);

    if (transparentMask > 0.0f)
    {
        float3 clearcoatF0 = float3(0.04f, 0.04f, 0.04f);
        float viewNdotH = saturate(dot(n, normalize(viewDirection + dirLightDir)));
        float fresnel = 0.04f + 0.96f * pow(1.0f - saturate(dot(n, viewDirection)), 5.0f);
        float clearcoatSpecular = pow(viewNdotH, 128.0f) * fresnel;
        clearcoat = clearcoatF0 * clearcoatSpecular * 2.5f;
    }

    outFragColor = float4(lit + clearcoat, alpha);
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    inNormal = stage_input.inNormal;
    inUv = stage_input.inUv;
    inWorldPosition = stage_input.inWorldPosition;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.outFragColor = outFragColor;
    return stage_output;
}
