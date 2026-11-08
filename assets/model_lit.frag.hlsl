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
    float4 gMaterialSpecular;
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

float Wrap(float ndotl, float w)
{
    return saturate((ndotl + w) / (1.0f + w));
}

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
        float rangeAttenuation = saturate(1.0f - distanceToLight / gPointLights[i].range);
        rangeAttenuation *= rangeAttenuation;

        float ndotl = Wrap(dot(n, l), 0.4f);
        float3 diffuse = baseColor * gPointLights[i].color *
                         gPointLights[i].intensity * 0.30f * ndotl *
                          rangeAttenuation;

        float3 halfVector = normalize(l + viewDirection);
        float specularFactor = pow(saturate(dot(n, halfVector)), 32.0f);
        float3 specular = gPointLights[i].color *
                          (gPointLights[i].intensity * 0.05f *
                           specularFactor * saturate(dot(n, l)) *
                           rangeAttenuation);
        pointLit += diffuse + specular;
    }

    float3 camRight = float3(gViewMatrix[0][0], gViewMatrix[1][0], gViewMatrix[2][0]);
    float3 camUp = float3(gViewMatrix[0][1], gViewMatrix[1][1], gViewMatrix[2][1]);
    // Camera-attached point light (headlight), offset up/left of the lens.
    float3 headPos = gCameraPosition.xyz - 0.4f * camRight + 0.5f * camUp;
    float3 toHead = headPos - inWorldPosition;
    float headDist = length(toHead);
    float3 dirLightDir = toHead / max(headDist, 0.0001f);
    float headAtten = 1.0f / (1.0f + 0.08f * headDist * headDist);
    float3 dirLightColor = float3(1.0f, 1.0f, 1.0f);
    float dirLightIntensity = 0.65f;

    // Material driven specular: dielectric (skin) vs metal.
    float3 specColor = gMaterialSpecular.rgb;
    float specPeak = max(specColor.r, max(specColor.g, specColor.b));
    float specPower = gMaterialSpecular.a;
    specColor = (specPeak < 0.01f) ? float3(0.04f, 0.04f, 0.04f) : specColor;
    specPower = (specPower < 1.0f) ? 32.0f : clamp(specPower, 8.0f, 256.0f);
    float metal = saturate((specPeak - 0.2f) / 0.6f);
    float3 f0 = lerp(max(specColor * 0.2f, 0.04f), baseColor, metal);

    float headNdotL = dot(n, dirLightDir);
    float3 dirLit = baseColor * (1.0f - metal * 0.7f) * dirLightColor *
                    (dirLightIntensity * Wrap(headNdotL, 0.4f) * headAtten);
    float3 dirHalfVector = normalize(dirLightDir + viewDirection);
    float hDotV = saturate(dot(dirHalfVector, viewDirection));
    float3 fresnel = f0 + (1.0f - f0) * pow(1.0f - hDotV, 5.0f);
    float dirSpecularFactor = pow(saturate(dot(n, dirHalfVector)), specPower) *
                              (specPower + 8.0f) / 25.1327f;
    float3 dirSpecular = dirLightColor * fresnel *
                         (dirSpecularFactor * saturate(headNdotL) * headAtten * 1.2f);

    float3 ambientSky = float3(0.55f, 0.57f, 0.62f);
    float3 ambientGround = float3(0.30f, 0.28f, 0.26f);
    float3 ambient = baseColor * lerp(ambientGround, ambientSky, n.y * 0.5f + 0.5f);
    float3 lit = pointLit + dirLit + dirSpecular + ambient;
    float peak = max(lit.r, max(lit.g, lit.b));
    lit *= (peak > 1.0f) ? (1.0f / peak) : 1.0f;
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
