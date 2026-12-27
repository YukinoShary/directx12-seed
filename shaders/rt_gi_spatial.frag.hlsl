// Stage 6.4: edge-aware 3x3 spatial resolve for AO / GI.
//
// t0 accumulated color = (GI.rgb, AO)
// t1 accumulated depth = (ndcZ, eyeDistance, hit, 0)
//
// Neighbours are weighted by relative eye-distance difference. With only 2 AO samples and
// 1 GI ray per pixel, the temporal pass leaves high-frequency noise that this filter
// removes without bleeding across the large depth discontinuities at silhouettes.

Texture2D<float4> gHistoryColor : register(t0);
Texture2D<float4> gHistoryDepth : register(t1);

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: history weight, y: relative depth tolerance
    float4 gParams2;   // x: history valid, y: spatial sigma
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

    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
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

            const float weight = (dx == 0 && dy == 0)
                ? 1.0f
                : exp(-abs(sampleDepth.y - centerDepth.y) / sigma);
            const float4 sampleColor = gHistoryColor.Load(int3(samplePixel, 0));
            sum += sampleColor * weight;
            weightSum += weight;
        }
    }

    return sum / max(weightSum, 1e-5f);
}
