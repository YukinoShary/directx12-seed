// Stage 5.3: edge-aware spatial denoise of the accumulated shadow visibility.
//
// A 3x3 bilateral filter: neighbours are weighted by how close their surface depth is to
// the centre's, so the filter does not bleed shadow across a silhouette (a penumbra on the
// floor must not leak onto the skirt standing in front of it).
//
// The weight is a Gaussian in relative depth:
//
//     w = exp(-|d_neighbour - d_centre| / (sigma * d_centre + eps))
//
// 3x3 is enough here: after 5.2 the residual noise is high frequency, and soft shadows
// have no detail that a wider kernel would preserve.

Texture2D<float4> gAccum : register(t0);   // (visibility, ndcZ, eyeDistance, hit)

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: history weight, y: relative depth tolerance, z/w: unused
    float4 gParams2;   // x: history valid, y: spatial sigma, z/w: unused
};

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const float4 center = gAccum.Load(int3(pixel, 0));

    if (center.a < 0.5f)
    {
        // Background: keep it lit.
        return float4(1.0f, 0.0f, 0.0f, 0.0f);
    }

    uint width = 0;
    uint height = 0;
    gAccum.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);

    // Scale with distance so the tolerance matches the perspective depth distribution.
    const float sigma = gParams2.y * center.b + 0.01f;

    float sum = 0.0f;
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

            const float4 sampleValue = gAccum.Load(int3(samplePixel, 0));
            if (sampleValue.a < 0.5f)
            {
                continue;   // background neighbours never contribute
            }

            const float weight = (dx == 0 && dy == 0)
                ? 1.0f
                : exp(-abs(sampleValue.b - center.b) / sigma);

            sum += sampleValue.r * weight;
            weightSum += weight;
        }
    }

    const float visibility = sum / max(weightSum, 1e-5f);

    // A = 1 so the composite keeps treating this as a shadowed surface pixel.
    return float4(visibility, center.g, center.b, 1.0f);
}
