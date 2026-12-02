Texture2D gVisibility : register(t0);
SamplerState gSampler : register(s0);

// How much of the scene the shadow removes at full occlusion.
static const float kShadowStrength = 0.65f;

// Drawn over the HDR target with SRC_ALPHA/INV_SRC_ALPHA blending: black where the
// surface is occluded, a no-op where it is lit (or where the primary ray missed).
float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET
{
    const float visibility = gVisibility.Sample(gSampler, uv).r;
    const float darkness = (1.0f - saturate(visibility)) * kShadowStrength;
    return float4(0.0f, 0.0f, 0.0f, darkness);
}