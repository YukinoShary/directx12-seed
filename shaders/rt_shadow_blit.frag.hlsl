Texture2D gVisibility : register(t0);
SamplerState gSampler : register(s0);

// Shadow strength arrives as a root 32-bit constant (RaytracingShadowPass::SetShadowStrength),
// so it can be changed every frame instead of recompiling this shader.
cbuffer ShadowParams : register(b0)
{
    float gShadowStrength;
};

// Drawn over the HDR target with SRC_ALPHA/INV_SRC_ALPHA blending: black where the
// surface is occluded, a no-op where it is lit (or where the primary ray missed).
float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET
{
    const float visibility = gVisibility.Sample(gSampler, uv).r;
    const float darkness = (1.0f - saturate(visibility)) * saturate(gShadowStrength);
    return float4(0.0f, 0.0f, 0.0f, darkness);
}