// Stage 6.4: edge-aware 5x5 spatial resolve for AO / GI.
//
// t0 accumulated color = (GI.rgb, AO)
// t1 accumulated depth = (ndcZ, eyeDistance, hit, frameCount)
// t2 shared primary hit = world normal + validity
//
// Neighbours are weighted by screen-space distance, relative eye distance, and world-normal
// agreement. Depth and normal terms keep AO/GI from bleeding across silhouettes and
// geometric creases; the wider kernel is mainly for newly exposed pixels that have no
// usable history yet.

struct AOGIFirstHitSurface
{
    float4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
    float4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
    uint4 ids;             // x: material, y: instance, z: geometry, w: flags
};

Texture2D<float4> gHistoryColor : register(t0);
Texture2D<float4> gHistoryDepth : register(t1);
StructuredBuffer<AOGIFirstHitSurface> gFirstHit : register(t2);

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: max history frames, y: relative depth tolerance
    float4 gParams2;   // x: history valid, y: depth sigma, z: unused, w: spatial sigma
};

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const float4 centerDepth = gHistoryDepth.Load(int3(pixel, 0));

    if (centerDepth.z < 0.5f)
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }

    uint width = 0;
    uint height = 0;
    gHistoryColor.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const float sigma = gParams2.y * centerDepth.y + 0.01f;
    const float spatialSigma = max(gParams2.w, 0.01f);
    const float spatialDenominator = 2.0f * spatialSigma * spatialSigma;

    const uint centerIndex = (uint)pixel.y * width + (uint)pixel.x;
    const AOGIFirstHitSurface centerHit = gFirstHit[centerIndex];
    const float centerNormalLengthSq = dot(centerHit.normalAndValid.xyz,
        centerHit.normalAndValid.xyz);
    float3 centerNormal = float3(0.0f, 0.0f, 0.0f);
    bool centerNormalValid = false;
    if (centerHit.normalAndValid.w > 0.5f && centerNormalLengthSq > 1e-8f)
    {
        centerNormal = centerHit.normalAndValid.xyz * rsqrt(centerNormalLengthSq);
        centerNormalValid = true;
    }

    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;

    [unroll]
    for (int dy = -2; dy <= 2; ++dy)
    {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx)
        {
            const int2 samplePixel = pixel + int2(dx, dy);
            if (any(samplePixel < 0) || any(samplePixel >= dimensions))
            {
                continue;
            }

            const float4 sampleDepth = gHistoryDepth.Load(int3(samplePixel, 0));
            if (sampleDepth.z < 0.5f)
            {
                continue;
            }

            float normalWeight = 1.0f;
            if (centerNormalValid)
            {
                const uint sampleIndex = (uint)samplePixel.y * width + (uint)samplePixel.x;
                const AOGIFirstHitSurface sampleHit = gFirstHit[sampleIndex];
                const float sampleNormalLengthSq = dot(sampleHit.normalAndValid.xyz,
                    sampleHit.normalAndValid.xyz);
                if (sampleHit.normalAndValid.w > 0.5f && sampleNormalLengthSq > 1e-8f)
                {
                    const float3 sampleNormal = sampleHit.normalAndValid.xyz *
                        rsqrt(sampleNormalLengthSq);
                    normalWeight = pow(saturate(dot(centerNormal, sampleNormal)), 16.0f);
                }
            }

            const float2 offset = float2(dx, dy);
            const float spatialWeight = exp(-dot(offset, offset) / spatialDenominator);
            const float depthWeight = exp(-abs(sampleDepth.y - centerDepth.y) / sigma);
            const float weight = (dx == 0 && dy == 0)
                ? 1.0f
                : spatialWeight * depthWeight * normalWeight;
            const float4 sampleColor = gHistoryColor.Load(int3(samplePixel, 0));
            sum += sampleColor * weight;
            weightSum += weight;
        }
    }

    return sum / max(weightSum, 1e-5f);
}
