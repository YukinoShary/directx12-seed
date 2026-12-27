// Stage 5.1: ray traced *soft* shadows from a spherical area light.
//
// The main-view pass consumes the shared first-hit surface published by the AO/GI primary
// raygen; the reflected-camera pass still traces its own primary ray. N shadow rays are
// traced towards random points on the light sphere. The result is a continuous visibility value
// (1 = fully lit, 0 = fully occluded) plus the surface depth, which the temporal pass
// needs for reprojection:
//
//   R = visibility (0..1)
//   G = NDC z of the hit point
//   B = distance from the eye to the hit point (for edge-aware filtering)
//   A = 1 when the primary ray hit geometry, 0 for background
//
// The per-pixel sample set is rotated with interleaved gradient noise + the frame index,
// so successive frames accumulate different directions (stage 5.2). No projection jitter:
// this pass does not run a TAA resolve, so jittering the projection would shake the whole
// image instead of just the shadow noise.

struct ShadowCamera
{
    float4 position;                 // xyz: eye position
    row_major float4x4 invViewProj;  // inverse of view*projection
    row_major float4x4 viewProj;     // view*projection (for the NDC z of the hit)
    float4 params;                   // x: tan(fovX/2), y: tan(fovY/2)
};

struct ShadowLight
{
    float4 position;   // xyz: light position, w: shadow strength
    float4 color;      // rgb: light colour
};

struct FirstHitSurface
{
    float4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
    float4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
    uint4 ids;             // x: material, y: instance, z: geometry, w: flags
};

cbuffer ShadowCB : register(b0)
{
    ShadowCamera gCamera;
    ShadowLight gLight;
    // x: area light radius in world units (0 = hard shadow), y: frame index (drives the
    // per-frame noise rotation), z/w: unused.
    float4 gSoftShadow;
    // x: TraceRay instance inclusion mask. y: 1 when the shared first-hit buffer is valid.
    uint4 gInstanceMaskParams;
};

RaytracingAccelerationStructure gScene : register(t0);
// Per-instance alpha geometry masks, indexed by InstanceID. Bit i set = geometry i is
// alpha tested (skirt, hair), so shadow rays ignore hits on it.
StructuredBuffer<uint> gInstanceAlphaMasks : register(t1);
// Written by the main-view AO/GI primary raygen and consumed only when y of
// gInstanceMaskParams is 1. The reflected-camera shadow pass does not use it.
StructuredBuffer<FirstHitSurface> gFirstHit : register(t2);
RWTexture2D<float4> gRawOutput : register(u0);

// 5 samples: the noise this produces is what 5.2 (temporal) and 5.3 (spatial) remove.
// Raising this to 8 did not fix the reported shadow flicker, so keep the original
// Stage 6 sample budget; the flicker needs a separate diagnosis.
// This constant is the single source of truth for the sample count: the loop below is
// [unroll]ed over it, so C++ never uploads a sample count.
static const uint kShadowSamples = 5;
static const float kPi = 3.14159265359f;

struct ShadowPayload
{
    float hitDistance;   // -1 when the primary ray missed
    float visibility;    // 1 = lit, 0 = occluded
    uint  kind;          // 0 = primary ray, 1 = shadow ray
};

// Interleaved gradient noise: cheap, no texture, decorrelated across pixels and frames.
float InterleavedGradientNoise(uint2 pixel, uint frame)
{
    // Golden-ratio offset per frame keeps successive frames on a different 2D lattice.
    const float2 p = pixel + float(frame % 64) * float2(5.588238f, 5.588238f);
    const float3 magic = float3(0.06711056f, 0.00583715f, 52.9829189f);
    return frac(magic.z * frac(dot(p, magic.xy)));
}

// Uniform square -> unit disk, concentric mapping (Shirley). Distributes samples evenly.
float2 SampleDiskConcentric(float2 u)
{
    float2 a = 2.0f * u - 1.0f;
    if (a.x == 0.0f && a.y == 0.0f)
    {
        return float2(0.0f, 0.0f);
    }

    float r;
    float theta;
    if (abs(a.x) > abs(a.y))
    {
        r = a.x;
        theta = (kPi / 4.0f) * (a.y / a.x);
    }
    else
    {
        r = a.y;
        theta = (kPi / 2.0f) - (kPi / 4.0f) * (a.x / a.y);
    }
    return r * float2(cos(theta), sin(theta));
}

[shader("raygeneration")]
void RayGenShadow()
{
    const uint2 pixel = DispatchRaysIndex().xy;
    const uint2 dimensions = DispatchRaysDimensions().xy;

    // Pixel -> NDC (-1..1), y flipped because screen y grows downwards.
    const float2 ndc = float2(
        ((pixel.x + 0.5f) / dimensions.x) * 2.0f - 1.0f,
        1.0f - ((pixel.y + 0.5f) / dimensions.y) * 2.0f);

    // Unproject the near and far NDC points through the inverse view-projection. This
    // matches the rasteriser no matter how the view matrix is stored.
    float4 nearPoint = mul(float4(ndc, 0.0f, 1.0f), gCamera.invViewProj);
    nearPoint /= nearPoint.w;
    float4 farPoint = mul(float4(ndc, 1.0f, 1.0f), gCamera.invViewProj);
    farPoint /= farPoint.w;

    const float3 direction = normalize(farPoint.xyz - nearPoint.xyz);

    RayDesc primary;
    primary.Origin = nearPoint.xyz;
    primary.Direction = direction;
    primary.TMin = 0.0f;
    primary.TMax = 1000.0f;

    ShadowPayload payload;
    payload.hitDistance = -1.0f;
    payload.visibility = 1.0f;
    payload.kind = 0u;

    if (gInstanceMaskParams.y != 0u)
    {
        // AO/GI's primary pass already traced this pixel with the same main camera and
        // model+water mask. A valid hit supplies its ray distance; a miss stays -1.
        const uint pixelIndex = pixel.y * dimensions.x + pixel.x;
        const FirstHitSurface firstHit = gFirstHit[pixelIndex];
        if (firstHit.normalAndValid.w > 0.5f)
        {
            payload.hitDistance = firstHit.depthParams.x;
        }
    }
    else
    {
        TraceRay(gScene, 0, gInstanceMaskParams.x, 0, 0, 0, primary, payload);
    }

    if (payload.hitDistance <= 0.0f)
    {
        // Background: nothing to shadow, but keep the pixel lit.
        gRawOutput[pixel] = float4(1.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 surface = primary.Origin + direction * payload.hitDistance;
    const float3 toLight = gLight.position.xyz - surface;
    const float lightDistance = length(toLight);
    const float3 lightAxis = toLight / max(lightDistance, 1e-4f);

    // Orthonormal basis around the surface->light axis, used to sample the light disk.
    const float3 up = (abs(lightAxis.y) < 0.99f) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 tangent = normalize(cross(up, lightAxis));
    const float3 bitangent = cross(lightAxis, tangent);

    const float noise = InterleavedGradientNoise(pixel, (uint)gSoftShadow.y);

    float lit = 0.0f;
    [unroll]
    for (uint i = 0u; i < kShadowSamples; ++i)
    {
        // Two decorrelated rotations per sample; the golden ratio spreads them evenly.
        const float2 r = float2(
            frac(noise + i * 0.6180339887f),
            frac(noise * 1.6180339887f + i * 0.7548776662f));
        const float2 disk = SampleDiskConcentric(r);

        const float3 sampleLight = gLight.position.xyz
            + (tangent * disk.x + bitangent * disk.y) * gSoftShadow.x;

        const float3 toSample = sampleLight - surface;
        const float sampleDistance = length(toSample);
        const float3 lightDirection = toSample / max(sampleDistance, 1e-4f);

        // Nudge the origin towards the light so the surface cannot shadow itself.
        const float bias = 0.002f * max(1.0f, sampleDistance);

        RayDesc shadowRay;
        shadowRay.Origin = surface + lightDirection * bias;
        shadowRay.Direction = lightDirection;
        shadowRay.TMin = 0.0f;
        shadowRay.TMax = max(sampleDistance - bias, 0.0f);

        ShadowPayload shadowPayload;
        shadowPayload.hitDistance = 0.0f;
        shadowPayload.visibility = 1.0f;
        shadowPayload.kind = 1u;

        // Only the visibility flag matters, so stop at the first occluder.
    TraceRay(gScene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, gInstanceMaskParams.x, 0, 0, 0,
            shadowRay, shadowPayload);

        lit += shadowPayload.visibility;
    }

    const float visibility = lit / float(kShadowSamples);

    // The temporal pass rebuilds the world position from (NDC, ndcZ); storing it here keeps
    // the depth buffer out of the denoiser entirely.
    const float4 clip = mul(float4(surface, 1.0f), gCamera.viewProj);
    const float ndcZ = clip.z / clip.w;
    const float eyeDistance = length(surface - gCamera.position.xyz);

    gRawOutput[pixel] = float4(visibility, ndcZ, eyeDistance, 1.0f);
}

[shader("miss")]
void MissShadow(inout ShadowPayload payload)
{
    // A miss on the primary ray means "background"; a miss on the shadow ray means
    // "nothing in between". Both leave the pixel lit.
    payload.visibility = 1.0f;
}

[shader("closesthit")]
void ClosestHitShadow(inout ShadowPayload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
    payload.hitDistance = RayTCurrent();
    payload.visibility = 0.0f;   // blocks the light
}

[shader("anyhit")]
void AnyHitShadow(inout ShadowPayload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
    if (payload.kind == 0u)
    {
        return;   // the primary ray still stops on the skirt, so its mask stays correct
    }

    const uint geometry = GeometryIndex();
    const uint alphaMask = gInstanceAlphaMasks[InstanceID()];
    if ((alphaMask & (1u << geometry)) != 0u)
    {
        IgnoreHit();   // alpha tested surface: it does not cast a solid shadow
    }
}
