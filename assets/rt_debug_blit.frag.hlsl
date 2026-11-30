Texture2D gSource : register(t0);
SamplerState gSampler : register(s0);

// Straight alpha-blend of the ray tracing debug image onto the HDR scene target.
float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET
{
    return gSource.Sample(gSampler, uv);
}