// Stage 3 verification shader: one primary ray per pixel, hit distance visualised.
// Compiled as a DXIL library (lib_6_3) by the renderer at load time.

struct RTCamera
{
    float4 position;   // xyz: eye position
    float4 right;      // xyz: camera right (world space)
    float4 up;         // xyz: camera up (world space)
    float4 forward;    // xyz: camera forward (world space)
    float4 params;     // x: tan(fovX/2), y: tan(fovY/2)
};

cbuffer RTCameraCB : register(b0)
{
    RTCamera gCamera;
};

RaytracingAccelerationStructure gScene : register(t0);
RWTexture2D<float4> gOutput : register(u0);

struct DebugPayload
{
    float hitDistance;
};

[shader("raygeneration")]
void RayGenDebug()
{
    const uint2 pixel = DispatchRaysIndex().xy;
    const uint2 dimensions = DispatchRaysDimensions().xy;

    // Pixel -> NDC (-1..1), y flipped because screen y grows downwards.
    const float2 ndc = float2(
        ((pixel.x + 0.5f) / dimensions.x) * 2.0f - 1.0f,
        1.0f - ((pixel.y + 0.5f) / dimensions.y) * 2.0f);

    const float3 direction = normalize(
        gCamera.forward.xyz +
        gCamera.right.xyz * (ndc.x * gCamera.params.x) +
        gCamera.up.xyz * (ndc.y * gCamera.params.y));

    RayDesc ray;
    ray.Origin = gCamera.position.xyz;
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = 1000.0f;

    DebugPayload payload;
    payload.hitDistance = -1.0f;

    // TraceRay(AS, RayFlags, InstanceInclusionMask, RayContributionToHitGroupIndex,
    //          MultiplierForGeometryContributionToHitGroupIndex, MissShaderIndex, Ray, Payload).
    // RayFlags must be 0 (no culling) and the inclusion mask must match the instance mask
    // (0xFF); passing 0xFF as the flags and 0 as the mask culled every triangle and
    // skipped every instance, which is why every ray missed.
    TraceRay(gScene, 0, 0xFF, 0, 0, 0, ray, payload);

    if (payload.hitDistance > 0.0f)
    {
        // Near = red, far = green, so the silhouette is readable at a glance.
        const float t = saturate(payload.hitDistance / 6.0f);
        const float3 color = lerp(float3(1.0f, 0.25f, 0.10f), float3(0.25f, 1.0f, 0.45f), t);
        gOutput[pixel] = float4(color, 0.85f);
    }
    else
    {
        gOutput[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

[shader("miss")]
void MissDebug(inout DebugPayload payload)
{
    payload.hitDistance = -1.0f;
}

[shader("closesthit")]
void ClosestHitDebug(inout DebugPayload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
    payload.hitDistance = RayTCurrent();
}