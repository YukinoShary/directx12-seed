struct PointLight
{
    float3 position;
    float range;
    float3 color;
    float intensity;
};

StructuredBuffer<PointLight> gPointLights : register(t16);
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
    [unroll]
    for (int i = 0; i < 2; ++i)
    {
        float3 toLight = gPointLights[i].position - inWorldPosition;
        float distanceToLight = length(toLight);
        float3 l = toLight / max(distanceToLight, 0.0001f);
        float rangeAttenuation = saturate(1.0f - distanceToLight / gPointLights[i].range);
        rangeAttenuation *= rangeAttenuation;

        float3 lightColor = gPointLights[i].color * gPointLights[i].intensity * rangeAttenuation;
        float ndotl = saturate(dot(n, l));
        // Blend the toon band with plain lambert so the terminator is not a hard step.
        float shade = isToon ? lerp(ToonRamp(ndotl), ndotl, 0.65f) : ndotl;
        float3 halfVector = normalize(l + viewDirection);
        float ndoth = saturate(dot(n, halfVector));
        diffuseSum += lightColor * 0.40f * shade;
        specularSum += lightColor * 0.20f * pow(ndoth, specPower) * step(0.0001f, ndotl);
    }

    // XMMatrixLookAtLH stores right/up in the ROWS of the view matrix; reading the columns
    // (m[0][0], m[1][0], m[2][0]) gives a transposed, wrong vector for the headlight offset.
    float3 camRight = float3(gViewMatrix[0][0], gViewMatrix[0][1], gViewMatrix[0][2]);
    float3 camUp = float3(gViewMatrix[1][0], gViewMatrix[1][1], gViewMatrix[1][2]);
    // Camera-attached point light (headlight), offset up/left of the lens.
    float3 headPos = gCameraPosition.xyz - 0.4f * camRight + 0.5f * camUp;
    float3 toHead = headPos - inWorldPosition;
    float headDist = length(toHead);
    float3 dirLightDir = toHead / max(headDist, 0.0001f);
    float headAtten = 1.0f / (1.0f + 0.08f * headDist * headDist);
    float3 dirLightColor = float3(1.0f, 1.0f, 1.0f);
    float dirLightIntensity = 0.55f;

    float headNdotL = saturate(dot(n, dirLightDir));
    float3 dirHalfVector = normalize(dirLightDir + viewDirection);
    float headNdotH = saturate(dot(n, dirHalfVector));
    float3 headColor = dirLightColor * dirLightIntensity * headAtten;
    // Same soft terminator as the point lights, otherwise the headlight -- the strongest
    // light in the default view -- would put a hard toon step across the model.
    diffuseSum += headColor * (isToon ? lerp(ToonRamp(headNdotL), headNdotL, 0.65f) : headNdotL);
    specularSum += headColor * pow(headNdotH, specPower) * step(0.0001f, headNdotL);

    float3 lit = albedo * (gMaterialAmbient.rgb * 0.6f + diffuseSum) +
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
