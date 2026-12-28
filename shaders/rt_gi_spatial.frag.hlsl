// Stage 6.4: iterative 5x5 edge-aware a-trous resolve for AO / GI.
//
// t0 input color = (GI.rgb, AO), either the temporal result or the previous pass
// t1 history data = (AO frame count, eyeDistance, hit, GI frame count)
// t2 shared primary hit = world normal + validity
// t3 current raw depth = (NDC z, eyeDistance, hit, 0), 32-bit float
//
// Pass 0 is the original 5x5 resolve at step 1. Later passes use larger steps (1, 2, 4,
// 8) and are applied only while the AO/GI history is still young. This widens the spatial
// support for newly exposed pixels and for GI after a light edit, without over-blurring a
// converged static image. Weights use screen distance, distance to the center surface
// plane (instead of eye distance, which rejects grazing-angle neighbours), and normal
// agreement.

struct AOGIFirstHitSurface
{
    float4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
    float4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
    uint4 ids;             // x: material, y: instance, z: geometry, w: flags
};

Texture2D<float4> gHistoryColor : register(t0);
Texture2D<float4> gHistoryDepth : register(t1);
StructuredBuffer<AOGIFirstHitSurface> gFirstHit : register(t2);
Texture2D<float4> gRawDepth : register(t3);

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: max history frames, y: relative depth tolerance
    float4 gParams2;   // x: history valid, y: depth sigma, z: GI history valid, w: spatial sigma
    float4 gPrevEye;   // xyz: previous eye (unused here)
};

cbuffer SpatialCB : register(b1)
{
    float gStep;
};

struct PSOutput
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;   // current primary geometric normal, for next frame's history check
};

PSOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    const int2 pixel = int2(position.xy);
    const float4 centerDepth = gHistoryDepth.Load(int3(pixel, 0));

    if (centerDepth.z < 0.5f)
    {
        PSOutput background;
        background.color = float4(0.0f, 0.0f, 0.0f, 1.0f);
        background.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return background;
    }

    const float4 inputColor = gHistoryColor.Load(int3(pixel, 0));
    const float centerCount = min(centerDepth.x, centerDepth.w);
    const int stepInt = max(1, (int)gStep);
    // Once the AO/GI history has fully matured, later wide passes copy the pass-0 result.
    // A light edit resets GI's count but keeps AO's, so min() correctly keeps the wide
    // passes active for the newly noisy GI component.
    if (stepInt > 1 && centerCount >= gParams.x - 0.5f)
    {
        uint earlyWidth = 0;
        uint earlyHeight = 0;
        gHistoryColor.GetDimensions(earlyWidth, earlyHeight);
        const uint earlyIndex = (uint)pixel.y * earlyWidth + (uint)pixel.x;
        PSOutput early;
        early.color = inputColor;
        early.normal = gFirstHit[earlyIndex].normalAndValid;
        return early;
    }

    uint width = 0;
    uint height = 0;
    gHistoryColor.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const float4 centerRawDepth = gRawDepth.Load(int3(pixel, 0));
    const float2 centerUv = (float2(pixel) + 0.5f) / float2(width, height);
    const float2 centerNdc = float2(centerUv.x * 2.0f - 1.0f, 1.0f - centerUv.y * 2.0f);
    float4 centerWorldH = mul(float4(centerNdc, centerRawDepth.x, 1.0f), gInvViewProj);
    centerWorldH /= centerWorldH.w;
    const float3 centerWorld = centerWorldH.xyz;

    const float sigma = gParams2.y * centerRawDepth.y + 0.01f;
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
            const int2 samplePixel = pixel + int2(dx * stepInt, dy * stepInt);
            if (any(samplePixel < 0) || any(samplePixel >= dimensions))
            {
                continue;
            }

            const float4 sampleDepth = gHistoryDepth.Load(int3(samplePixel, 0));
            if (sampleDepth.z < 0.5f)
            {
                continue;
            }

            const float4 sampleRawDepth = gRawDepth.Load(int3(samplePixel, 0));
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
            float depthWeight = 1.0f;
            if (centerNormalValid)
            {
                const float2 sampleUv = (float2(samplePixel) + 0.5f) /
                    float2(width, height);
                const float2 sampleNdc = float2(sampleUv.x * 2.0f - 1.0f,
                    1.0f - sampleUv.y * 2.0f);
                float4 sampleWorldH = mul(float4(sampleNdc, sampleRawDepth.x, 1.0f),
                    gInvViewProj);
                sampleWorldH /= sampleWorldH.w;
                const float planeDistance = abs(dot(sampleWorldH.xyz - centerWorld,
                    centerNormal));
                depthWeight = exp(-planeDistance / sigma);
            }
            else
            {
                depthWeight = exp(-abs(sampleRawDepth.y - centerRawDepth.y) / sigma);
            }

            const float weight = (dx == 0 && dy == 0)
                ? 1.0f
                : spatialWeight * depthWeight * normalWeight;
            const float4 sampleColor = gHistoryColor.Load(int3(samplePixel, 0));
            sum += sampleColor * weight;
            weightSum += weight;
        }
    }

    PSOutput output;
    output.color = sum / max(weightSum, 1e-5f);
    output.normal = centerHit.normalAndValid;
    return output;
}
