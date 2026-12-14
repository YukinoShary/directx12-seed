// Stage 5.2: temporal accumulation of the ray traced shadow visibility.
//
// Reads this frame's raw visibility + depth (t0) and last frame's accumulated result (t1),
// reprojects the current pixel into last frame's screen space and blends:
//
//     result = lerp(current, history, historyWeight)
//
// The reprojection uses the *hit point stored by the raygen* (NDC z in G), not the depth
// buffer: the shadow pass never touches the raster depth target, so it also works for
// pixels the rasteriser did not write.
//
// History is discarded (blend = current) when:
//   * the pass just (re)initialised or the camera/light jumped  -> params2.x == 0
//   * the reprojected UV falls outside the screen
//   * the reprojected depth differs by more than the tolerance (occlusion change)

Texture2D<float4> gRaw : register(t0);       // (visibility, ndcZ, eyeDistance, hit)
Texture2D<float4> gHistory : register(t1);   // last frame's accumulated result
SamplerState gSampler : register(s0);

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
    const float4 raw = gRaw.Load(int3(pixel, 0));

    if (raw.a < 0.5f)
    {
        // Background: fully lit, and no depth to reproject.
        return float4(1.0f, 0.0f, 0.0f, 0.0f);
    }

    // Pixel -> NDC -> world position (same convention as the raygen).
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 world = mul(float4(ndc, raw.g, 1.0f), gInvViewProj);
    world /= world.w;

    // World -> previous frame NDC -> previous frame UV.
    const float4 previousClip = mul(world, gPrevViewProj);
    float2 previousUv = previousClip.xy / max(previousClip.w, 1e-5f);
    previousUv = float2(previousUv.x * 0.5f + 0.5f, 0.5f - previousUv.y * 0.5f);

    float history = raw.r;
    const bool inBounds = all(previousUv >= 0.0f) && all(previousUv <= 1.0f);

    if (gParams2.x > 0.5f && inBounds && previousClip.w > 0.0f)
    {
        const float4 previous = gHistory.SampleLevel(gSampler, previousUv, 0);
        const float depthDifference = abs(previous.b - raw.b);
        const float tolerance = gParams.y * raw.b + 0.02f;

        // prev.a also rejects pixels that were background last frame.
        if (previous.a > 0.5f && depthDifference < tolerance)
        {
            history = previous.r;
        }
    }

    const float result = lerp(raw.r, history, gParams.x);

    // G/B carry the *current* frame's depth so the spatial pass can weight by depth.
    return float4(result, raw.g, raw.b, 1.0f);
}
