// Stage 4: ray traced hard shadows from a single point light.
//
// One primary ray per pixel finds the visible surface, then one shadow ray tests it
// against the light. The result is a visibility mask (1 = lit, 0 = occluded) that the
// composite pass multiplies into the rasterised image.

struct ShadowCamera
{
    float4 position;      // xyz: eye position
    row_major float4x4 invViewProj; // inverse of view*projection; row_major so the C++ XMFLOAT4X4 bytes are read as written
    float4 params;        // x: tan(fovX/2), y: tan(fovY/2)
};

struct ShadowLight
{
    float4 position;   // xyz: light position, w: shadow strength
    float4 color;      // rgb: light colour, a: unused (reserved for soft shadows)
};

cbuffer ShadowCB : register(b0)
{
    ShadowCamera gCamera;
    ShadowLight gLight;
    // Bit i set = BLAS geometry i is alpha tested (skirt, hair). Shadow rays skip those so
    // they do not cast a solid black block.
    uint4 gAlphaGeometryMask;
};

RaytracingAccelerationStructure gScene : register(t0);
RWTexture2D<float4> gVisibility : register(u0);

struct ShadowPayload
{
    float hitDistance;   // -1 when the primary ray missed
    float visibility;    // 1 = lit, 0 = occluded
    uint  kind;          // 0 = primary ray, 1 = shadow ray
};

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
    // matches the rasteriser no matter how the view matrix is stored, which a hand-rolled
    // right/up/forward basis did not (it matched only at yaw = 0, where the rotation is
    // the identity, and drifted away as soon as the camera orbited).
    float4 nearPoint = mul(float4(ndc, 0.0f, 1.0f), gCamera.invViewProj);
    nearPoint /= nearPoint.w;
    float4 farPoint = mul(float4(ndc, 1.0f, 1.0f), gCamera.invViewProj);
    farPoint /= farPoint.w;

    const float3 direction = normalize(farPoint.xyz - nearPoint.xyz);

    // TraceRay(AS, RayFlags, InstanceInclusionMask, RayContributionToHitGroupIndex,
    //          MultiplierForGeometryContributionToHitGroupIndex, MissShaderIndex, Ray, Payload).
    RayDesc primary;
    primary.Origin = nearPoint.xyz;
    primary.Direction = direction;
    primary.TMin = 0.0f;
    primary.TMax = 1000.0f;

    ShadowPayload payload;
    payload.hitDistance = -1.0f;
    payload.visibility = 1.0f;
    payload.kind = 0u;

    TraceRay(gScene, 0, 0xFF, 0, 0, 0, primary, payload);

    float visibility = 1.0f;
    if (payload.hitDistance > 0.0f)
    {
        const float3 surface = primary.Origin + direction * payload.hitDistance;
        const float3 toLight = gLight.position.xyz - surface;
        const float distance = length(toLight);
        const float3 lightDirection = toLight / max(distance, 1e-4f);

        // Nudge the origin towards the light so the surface cannot shadow itself.
        const float bias = 0.002f * max(1.0f, distance);

        RayDesc shadowRay;
        shadowRay.Origin = surface + lightDirection * bias;
        shadowRay.Direction = lightDirection;
        shadowRay.TMin = 0.0f;
        shadowRay.TMax = max(distance - bias, 0.0f);

        ShadowPayload shadowPayload;
        shadowPayload.hitDistance = 0.0f;
        shadowPayload.visibility = 1.0f;
        shadowPayload.kind = 1u;

        // Only the visibility flag matters, so stop at the first occluder.
        TraceRay(gScene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xFF, 0, 0, 0,
            shadowRay, shadowPayload);

        visibility = shadowPayload.visibility;
    }

    // TEMP: sign probes that survive tonemapping.
    //   red   = forward.x > 0
    //   blue  = forward.x <= 0   (expected at yaw = +0.7)
    gVisibility[pixel] = float4(visibility, 0.0f, 0.0f, 1.0f);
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
    if ((gAlphaGeometryMask.x & (1u << geometry)) != 0u)
    {
        IgnoreHit();   // alpha tested surface: it does not cast a solid shadow
    }
}
