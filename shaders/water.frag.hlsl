// Water ground: reflects the planar reflection target with a Fresnel blend and a small
// procedural ripple perturbation. Rendered with the model vertex shader.

Texture2D gReflection : register(t0);
SamplerState gSampler : register(s0);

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
};

// Input order matches the vertex shader's output signature (NORMAL, TEXCOORD0, TEXCOORD1,
// SV_Position); D3D12 links interstage signatures by hardware register packing.
float4 main(float3 normal : NORMAL, float2 uv : TEXCOORD0,
            float3 worldPos : TEXCOORD1, float4 position : SV_Position) : SV_Target0
{
    // Small scrolling ripples: perturb the flat up normal with the gradient of a couple
    // of sine waves so the reflection wobbles a little.
    const float time = gSkyParams.x;
    const float2 p = worldPos.xz;
    const float2 slope = float2(
        cos(p.x * 1.7f + time * 1.3f) * 0.5f +
            cos((p.x + p.y) * 2.7f - time * 0.9f) * 0.25f,
        cos(p.y * 1.3f - time * 1.1f) * 0.5f +
            cos((p.x - p.y) * 3.1f + time * 0.7f) * 0.25f);
    const float3 n = normalize(normal + float3(slope.x * 0.035f, 0.0f, slope.y * 0.035f));

    const float3 viewDir = normalize(gCameraPosition.xyz - worldPos);
    const float ndv = saturate(dot(n, viewDir));
    const float fresnel = 0.04f + 0.96f * pow(1.0f - ndv, 5.0f);

    // Planar reflection: the reflection target was rendered with the world mirrored
    // across the water plane, so the water pixel reads the reflection at the same screen
    // position.
    float2 screenUv = position.xy * gSkyParams.zw;
    screenUv += n.xz * 0.02f;
    const float3 reflection =
        gReflection.Sample(gSampler, clamp(screenUv, 0.0f, 1.0f)).rgb;

    const float3 deepColor = float3(0.006f, 0.014f, 0.028f);
    float3 color = lerp(deepColor, reflection, fresnel);

    // Moon glint on the ripples.
    const float3 toMoon = normalize(gMoonDirection.xyz);
    const float3 halfVector = normalize(toMoon + viewDir);
    const float glint = pow(saturate(dot(n, halfVector)), 256.0f);
    color += gMoonColor.rgb * gMoonColor.a * glint * 1.5f;

    return float4(color, 1.0f);
}
