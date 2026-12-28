// Stage 6.3: temporal accumulation of ray traced AO + one-bounce GI.
//
// t0 rawColor = (GI.rgb, AO)
// t1 rawDepth = (ndcZ, eyeDistance, hit, 0)
// t2 previous accumulated color
// t3 previous depth (ndcZ, eyeDistance, hit, accumulated frame count)
//
// A separate depth history is required because the color history has no spare channel for
// the reprojection depth and accumulation count. Invalid history (light edit, disocclusion,
// background) falls back to this frame's raw samples. Otherwise the new sample is folded
// into a running average instead of a fixed exponential weight, so a static view keeps
// converging toward the Monte Carlo mean. The count saturates at gParams.x.

Texture2D<float4> gRawColor : register(t0);
Texture2D<float4> gRawDepth : register(t1);
Texture2D<float4> gHistoryColor : register(t2);
Texture2D<float4> gHistoryDepth : register(t3);
SamplerState gSampler : register(s0);

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: maximum accumulated frames, y: relative depth tolerance
    float4 gParams2;   // x: history valid, y: spatial sigma
};

struct PSOutput
{
    float4 color : SV_Target0;
    float4 depth : SV_Target1;
};

PSOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    PSOutput result;
    const int2 pixel = int2(position.xy);
    const float4 raw = gRawColor.Load(int3(pixel, 0));
    const float4 depth = gRawDepth.Load(int3(pixel, 0));

    if (depth.z < 0.5f)
    {
        result.color = float4(0.0f, 0.0f, 0.0f, 1.0f);
        result.depth = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return result;
    }

    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 world = mul(float4(ndc, depth.x, 1.0f), gInvViewProj);
    world /= world.w;

    const float4 previousClip = mul(world, gPrevViewProj);
    float2 previousUv = previousClip.xy / max(previousClip.w, 1e-5f);
    previousUv = float2(previousUv.x * 0.5f + 0.5f, 0.5f - previousUv.y * 0.5f);

    const float maxHistoryFrames = max(gParams.x, 1.0f);
    float4 accumulated = raw;
    float sampleCount = 1.0f;
    const bool inBounds = all(previousUv >= 0.0f) && all(previousUv <= 1.0f);

    if (gParams2.x > 0.5f && inBounds && previousClip.w > 0.0f)
    {
        const float4 previousColor = gHistoryColor.SampleLevel(gSampler, previousUv, 0);
        const float4 previousDepth = gHistoryDepth.SampleLevel(gSampler, previousUv, 0);
        const float depthDifference = abs(previousDepth.y - depth.y);
        const float tolerance = gParams.y * depth.y + 0.02f;

        if (previousDepth.z > 0.5f && depthDifference < tolerance)
        {
            const float previousCount = min(previousDepth.w, maxHistoryFrames);
            if (previousCount > 0.0f)
            {
                const float alpha = 1.0f / (previousCount + 1.0f);
                accumulated = lerp(raw, previousColor, 1.0f - alpha);
                sampleCount = min(previousCount + 1.0f, maxHistoryFrames);
            }
        }
    }

    result.color = accumulated;
    result.depth = float4(depth.xyz, sampleCount);
    return result;
}
