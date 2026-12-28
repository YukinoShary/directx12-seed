// Stage 6.3: temporal accumulation of ray traced AO + one-bounce GI.
//
// t0 rawColor = (GI.rgb, AO)
// t1 rawDepth = (ndcZ, eyeDistance, hit, 0)
// t2 previous accumulated color
// t3 previous depth (AO frame count, eyeDistance, hit, GI frame count)
// t4 previous primary normals
// t5 current primary hit (for normal validation)
//
// A separate depth history is required because the color history has no spare channel for
// the history-distance/count data. AO and GI keep independent running averages: a light
// edit resets only GI, because AO does not depend on the light. Invalid history
// (disocclusion, background) falls back to this frame's raw samples. Counts saturate at
// gParams.x. The previous-history fetch uses four bilinear taps; each tap is validated by
// depth and normal before contributing.

struct AOGIFirstHitSurface
{
    float4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
    float4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
    uint4 ids;             // x: material, y: instance, z: geometry, w: flags
};

Texture2D<float4> gRawColor : register(t0);
Texture2D<float4> gRawDepth : register(t1);
Texture2D<float4> gHistoryColor : register(t2);
Texture2D<float4> gHistoryDepth : register(t3);
Texture2D<float4> gHistoryNormal : register(t4);
StructuredBuffer<AOGIFirstHitSurface> gCurrentHit : register(t5);

cbuffer DenoiseCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvViewProj;
    float4 gParams;    // x: maximum accumulated frames, y: relative depth tolerance
    float4 gParams2;   // x: history valid, y: spatial sigma, z: GI history valid
    float4 gPrevEye;   // xyz: previous camera position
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
    float ao = raw.a;
    float3 gi = raw.rgb;
    float aoCount = 1.0f;
    float giCount = 1.0f;
    const bool inBounds = all(previousUv >= 0.0f) && all(previousUv <= 1.0f);

    uint width = 0;
    uint height = 0;
    gHistoryColor.GetDimensions(width, height);
    const uint centerIndex = (uint)pixel.y * width + (uint)pixel.x;
    const AOGIFirstHitSurface currentHit = gCurrentHit[centerIndex];
    const float currentNormalLengthSq = dot(currentHit.normalAndValid.xyz,
        currentHit.normalAndValid.xyz);
    float3 currentNormal = float3(0.0f, 1.0f, 0.0f);
    bool currentNormalValid = false;
    if (currentHit.normalAndValid.w > 0.5f && currentNormalLengthSq > 1e-8f)
    {
        currentNormal = currentHit.normalAndValid.xyz * rsqrt(currentNormalLengthSq);
        currentNormalValid = true;
    }

    if (gParams2.x > 0.5f && inBounds && previousClip.w > 0.0f)
    {
        // Compare the stored previous distance against the distance from the *previous*
        // camera to this pixel's current world position. Comparing it with the current
        // eye distance would reject most of the valid history during a zoom.
        const float expectedDistance = length(world.xyz - gPrevEye.xyz);
        const float tolerance = gParams.y * depth.y + 0.02f;
        const float2 texelPosition = previousUv * float2(width, height) - 0.5f;
        const int2 baseTexel = int2(floor(texelPosition));
        const float2 fraction = texelPosition - floor(texelPosition);

        float totalWeight = 0.0f;
        float aoColorSum = 0.0f;
        float aoCountSum = 0.0f;
        float giWeight = 0.0f;
        float3 giColorSum = float3(0.0f, 0.0f, 0.0f);
        float giCountSum = 0.0f;

        [unroll]
        for (uint tap = 0u; tap < 4u; ++tap)
        {
            const int2 offset = int2(tap & 1u, tap >> 1u);
            const int2 coord = baseTexel + offset;
            if (any(coord < 0) || any(coord >= int2(width, height)))
            {
                continue;
            }

            const float wx = (offset.x == 0) ? (1.0f - fraction.x) : fraction.x;
            const float wy = (offset.y == 0) ? (1.0f - fraction.y) : fraction.y;
            const float tapWeight = wx * wy;
            if (tapWeight <= 0.0f)
            {
                continue;
            }

            const float4 previousColor = gHistoryColor.Load(int3(coord, 0));
            const float4 previousDepth = gHistoryDepth.Load(int3(coord, 0));
            const float4 previousNormal = gHistoryNormal.Load(int3(coord, 0));
            const float depthDifference = abs(previousDepth.y - expectedDistance);

            bool valid = previousDepth.z > 0.5f && depthDifference < tolerance;
            if (valid && currentNormalValid)
            {
                const float previousNormalLengthSq = dot(previousNormal.xyz,
                    previousNormal.xyz);
                valid = previousNormal.w > 0.5f && previousNormalLengthSq > 1e-8f;
                if (valid)
                {
                    const float3 previousNormalUnit = previousNormal.xyz *
                        rsqrt(previousNormalLengthSq);
                    valid = dot(previousNormalUnit, currentNormal) > 0.9f;
                }
            }
            if (!valid)
            {
                continue;
            }

            totalWeight += tapWeight;
            aoColorSum += previousColor.a * tapWeight;
            aoCountSum += previousDepth.x * tapWeight;

            if (gParams2.z > 0.5f)
            {
                giWeight += tapWeight;
                giColorSum += previousColor.rgb * tapWeight;
                giCountSum += previousDepth.w * tapWeight;
            }
        }

        if (totalWeight > 1e-5f)
        {
            const float previousAOCount = min(aoCountSum / totalWeight, maxHistoryFrames);
            if (previousAOCount > 0.0f)
            {
                const float alpha = 1.0f / (previousAOCount + 1.0f);
                ao = lerp(raw.a, aoColorSum / totalWeight, 1.0f - alpha);
                aoCount = min(previousAOCount + 1.0f, maxHistoryFrames);
            }
        }

        if (gParams2.z > 0.5f && giWeight > 1e-5f)
        {
            const float previousGICount = min(giCountSum / giWeight, maxHistoryFrames);
            if (previousGICount > 0.0f)
            {
                const float alpha = 1.0f / (previousGICount + 1.0f);
                gi = lerp(raw.rgb, giColorSum / giWeight, 1.0f - alpha);
                giCount = min(previousGICount + 1.0f, maxHistoryFrames);
            }
        }
    }

    result.color = float4(gi, ao);
    result.depth = float4(aoCount, depth.y, depth.z, giCount);
    return result;
}
