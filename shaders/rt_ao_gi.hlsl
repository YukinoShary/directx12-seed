// Stage 6: ray traced ambient occlusion + one-bounce diffuse GI.
//
// One primary ray per pixel finds the main-camera surface. From that hit:
//   * kAOSamples short cosine-weighted hemisphere rays estimate AO (short TMax).
//   * kGISamples long cosine-weighted rays estimate one-bounce diffuse GI. A bounce hit
//     takes the hit material's constant albedo and the spotlight's direct contribution.
//     Misses contribute zero so the existing flat ambient term is not double counted.
//
// Raw output:
//   gRawColor = (GI.r, GI.g, GI.b, AO)
//   gRawDepth = (NDC z, eye distance, hit flag, unused)
//
// Primary, AO and GI rays all include the water plane. Water has no model material entry:
// it occludes AO rays and acts as a diffuse GI bounce surface using the water body colour.
// Its own shading (Fresnel reflection, ripples, moon glint) stays in water.frag.hlsl, and
// AO/GI raw output for water primary pixels remains neutral.

struct GeometryData
{
    uint vertexBufferIndex;
    uint indexBufferIndex;
    uint vertexOffset;      // in vertices, relative to the vertex-buffer start
    uint indexOffset;       // in bytes, relative to the index-buffer start
    uint vertexStride;
    uint indexFormat;       // 0 = 16-bit, 1 = 32-bit
    uint materialIndex;
    uint flags;
};

struct MaterialData
{
    float4 albedo;
    float4 ambient;
    float4 specular;
    float4 emissive;
};

struct InstanceData
{
    uint geometryBase;
    uint flags;
    uint pad0;
    uint pad1;
};

struct FirstHitSurface
{
    float4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
    float4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
    uint4 ids;             // x: material, y: instance, z: geometry, w: flags
};

struct AOGICamera
{
    float4 position;
    row_major float4x4 invViewProj;
    row_major float4x4 viewProj;
    float4 params;
};

struct AOGILight
{
    float4 position;
    float4 target;
    float4 color;
    float4 params;      // x: intensity, y: range, z/w: inner/outer cone (degrees)
    float4 shadow;
};

cbuffer AOGICB : register(b0)
{
    AOGICamera gCamera;
    AOGILight gLight;
    float4 gAOParams;   // x: radius, y: strength, z: frame index, w: unused
    float4 gGIParams;   // x: strength, y: max distance, z/w: unused
    uint4 gInstanceMasks; // x: primary (model + water), y: AO, z: GI (model only)
};

RaytracingAccelerationStructure gScene : register(t0);
StructuredBuffer<uint> gInstanceAlphaMasks : register(t1);
StructuredBuffer<GeometryData> gGeometryData : register(t2);
StructuredBuffer<MaterialData> gMaterialData : register(t3);
StructuredBuffer<InstanceData> gInstanceData : register(t4);
ByteAddressBuffer gGeometryBuffers[64] : register(t5, space0);

RWTexture2D<float4> gRawColor : register(u0);
RWTexture2D<float4> gRawDepth : register(u1);
RWStructuredBuffer<FirstHitSurface> gFirstHit : register(u2);

static const uint kAOSamples = 4u;
static const uint kGISamples = 2u;
static const float kPi = 3.14159265359f;
// Keep in sync with deepColor in water.frag.hlsl. This is the water body's diffuse
// bounce albedo; the water's Fresnel reflection is not part of the diffuse GI bounce.
static const float3 kWaterBounceAlbedo = float3(0.006f, 0.014f, 0.028f);

// Degenerate triangles can carry a zero interpolated normal. Normalising that produces
// NaNs, which must never be used as TraceRay directions. Prefer the interpolation and
// fall back to the triangle's geometric normal, then to world up.
float3 SafeNormalize(float3 value, float3 fallback)
{
    const float lengthSquared = dot(value, value);
    if (!isfinite(lengthSquared) || lengthSquared < 1e-12f)
    {
        return fallback;
    }
    return value * rsqrt(lengthSquared);
}

struct AOGIPayload
{
    float3 hitPosition;
    float3 worldNormal;
    float3 bounceRadiance;
    float hitDistance;
    uint instanceId;
    uint geometryId;
    uint materialIndex;
    uint kind;          // 0 = primary, 1 = AO ray, 2 = GI ray
    uint occluded;
    uint pad0;
};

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

float3 CosineHemisphere(float2 u, float3 n)
{
    n = SafeNormalize(n, float3(0.0f, 1.0f, 0.0f));
    const float2 disk = SampleDiskConcentric(u);
    const float z = sqrt(max(0.0f, 1.0f - dot(disk, disk)));
    const float3 up = (abs(n.y) < 0.999f) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 tangent = normalize(cross(up, n));
    const float3 bitangent = cross(n, tangent);
    return normalize(tangent * disk.x + bitangent * disk.y + n * z);
}

uint PcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float2 Random2(uint2 pixel, uint frame, uint sampleIndex)
{
    // Nested hashing avoids the additive packing alias. With the old
    // pixel.x + pixel.y * 8192 + frame * 65537 layout, (x, y, frame) and
    // (x + 1, y + 8, frame - 1) produced identical samples, creating a noise
    // field that slid diagonally every frame.
    uint h1 = PcgHash(pixel.x + PcgHash(pixel.y + PcgHash(frame + PcgHash(sampleIndex))));
    uint h2 = PcgHash(h1 ^ 0x85EBCA6Bu);
    return float2(h1, h2) * (1.0f / 4294967295.0f);
}

void InitPayload(out AOGIPayload payload, uint kind)
{
    payload.hitPosition = float3(0.0f, 0.0f, 0.0f);
    payload.worldNormal = float3(0.0f, 0.0f, 0.0f);
    payload.bounceRadiance = float3(0.0f, 0.0f, 0.0f);
    payload.hitDistance = -1.0f;
    payload.instanceId = 0u;
    payload.geometryId = 0u;
    payload.materialIndex = 0u;
    payload.kind = kind;
    payload.occluded = 0u;
    payload.pad0 = 0u;
}

uint LoadIndex(GeometryData gd, uint triangleIndex, uint corner)
{
    const uint indexSize = (gd.indexFormat == 1u) ? 4u : 2u;
    const uint byteAddress = gd.indexOffset + (triangleIndex * 3u + corner) * indexSize;
    const uint aligned = byteAddress & ~3u;
    const uint word = gGeometryBuffers[gd.indexBufferIndex].Load(aligned);
    if (gd.indexFormat == 1u)
    {
        return word;
    }
    return (byteAddress & 2u) ? (word >> 16u) : (word & 0xFFFFu);
}

void LoadVertex(GeometryData gd, uint index, out float3 position, out float3 normal)
{
    const uint byteAddress = (gd.vertexOffset + index) * gd.vertexStride;
    position = asfloat(gGeometryBuffers[gd.vertexBufferIndex].Load3(byteAddress));
    normal = asfloat(gGeometryBuffers[gd.vertexBufferIndex].Load3(byteAddress + 12u));
}

// Called from the closest-hit shader: fetch the interpolated geometric normal and the
// material chosen by (InstanceID, GeometryIndex). World position comes from the ray.
void FetchHitSurface(in BuiltInTriangleIntersectionAttributes attributes,
    out float3 worldPosition, out float3 worldNormal, out uint materialIndex)
{
    const uint instance = InstanceID();
    const uint geometry = GeometryIndex();
    const InstanceData instanceData = gInstanceData[instance];
    const GeometryData gd = gGeometryData[instanceData.geometryBase + geometry];

    const uint triangleIndex = PrimitiveIndex();
    const uint i0 = LoadIndex(gd, triangleIndex, 0u);
    const uint i1 = LoadIndex(gd, triangleIndex, 1u);
    const uint i2 = LoadIndex(gd, triangleIndex, 2u);

    float3 p0, p1, p2;
    float3 n0, n1, n2;
    LoadVertex(gd, i0, p0, n0);
    LoadVertex(gd, i1, p1, n1);
    LoadVertex(gd, i2, p2, n2);

    // BuiltInTriangleIntersectionAttributes::barycentrics are the weights of v1 and v2.
    const float3 bary = float3(1.0f - attributes.barycentrics.x - attributes.barycentrics.y,
                               attributes.barycentrics.x, attributes.barycentrics.y);
    const float3 interpolatedNormal = n0 * bary.x + n1 * bary.y + n2 * bary.z;
    const float3 triangleNormal = cross(p1 - p0, p2 - p0);
    const float3 localNormal = SafeNormalize(triangleNormal,
        SafeNormalize(interpolatedNormal, float3(0.0f, 1.0f, 0.0f)));

    // The instance transform is an orthogonal Z-mirror + translation, so transforming the
    // normal with the same 3x3 matrix is valid (inverse-transpose == matrix for this case).
    const float3 geometricNormal = SafeNormalize(
        mul((float3x3)ObjectToWorld3x4(), localNormal),
        float3(0.0f, 1.0f, 0.0f));
    worldPosition = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
    // Geometry is rendered with culling off, so a cloth/hair back face can be hit with a
    // normal pointing into the mesh. Face the geometric normal toward the ray origin so
    // primary shading and the AO/GI ray origins use the visible side of the surface.
    worldNormal = (dot(geometricNormal, WorldRayOrigin() - worldPosition) < 0.0f)
        ? -geometricNormal
        : geometricNormal;
    materialIndex = gd.materialIndex;
}

float3 ComputeBounceRadianceFromAlbedo(float3 worldPosition, float3 worldNormal,
    float3 albedoIn)
{
    worldNormal = SafeNormalize(worldNormal, float3(0.0f, 1.0f, 0.0f));
    const float3 albedo = max(albedoIn, 0.0f);

    const float3 lightPosition = gLight.position.xyz;
    const float3 toLight = lightPosition - worldPosition;
    const float distanceToLight = length(toLight);
    const float3 l = SafeNormalize(toLight, float3(0.0f, 1.0f, 0.0f));

    const float3 axisDelta = gLight.target.xyz - lightPosition;
    const float axisLength = length(axisDelta);
    const float3 spotAxis = (axisLength > 1e-5f)
        ? (axisDelta / axisLength)
        : float3(0.0f, -1.0f, 0.0f);

    const float innerCos = cos(radians(max(gLight.params.z, 0.01f)));
    const float outerCos = cos(radians(clamp(gLight.params.w, 0.01f, 89.9f)));
    const float cosAngle = dot(-l, spotAxis);
    float cone = saturate((cosAngle - outerCos) / max(innerCos - outerCos, 1e-4f));
    cone *= cone;

    float rangeAttenuation = saturate(1.0f - distanceToLight / max(gLight.params.y, 0.001f));
    rangeAttenuation *= rangeAttenuation;

    const float3 lightColor = gLight.color.rgb * gLight.params.x * cone * rangeAttenuation;
    const float ndotl = saturate(dot(worldNormal, l));

    // Match the direct diffuse scale used by model_lit.frag.hlsl. No shadow ray is traced
    // at the bounce hit in this first version, so a nominal shadow is not represented here.
    const float3 direct = lightColor * 0.40f * ndotl;
    return min(albedo * direct * gGIParams.x, 4.0f);
}

float3 ComputeBounceRadiance(float3 worldPosition, float3 worldNormal, uint materialIndex)
{
    const MaterialData material = gMaterialData[materialIndex];
    return ComputeBounceRadianceFromAlbedo(worldPosition, worldNormal, material.albedo.rgb);
}

[shader("raygeneration")]
void RayGenAOGI()
{
    const uint2 pixel = DispatchRaysIndex().xy;
    const uint2 dimensions = DispatchRaysDimensions().xy;
    const float2 ndc = float2(
        ((pixel.x + 0.5f) / dimensions.x) * 2.0f - 1.0f,
        1.0f - ((pixel.y + 0.5f) / dimensions.y) * 2.0f);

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

    AOGIPayload primaryPayload;
    InitPayload(primaryPayload, 0u);
    TraceRay(gScene, 0, gInstanceMasks.x, 0, 0, 0, primary, primaryPayload);

    const uint pixelIndex = pixel.y * dimensions.x + pixel.x;
    FirstHitSurface firstHit;
    firstHit.normalAndValid = float4(0.0f, 0.0f, 0.0f, 0.0f);
    firstHit.depthParams = float4(-1.0f, 0.0f, 0.0f, 0.0f);
    firstHit.ids = uint4(0u, 0u, 0u, 0u);

    if (primaryPayload.hitDistance <= 0.0f)
    {
        // Background: publish the miss so the main shadow pass can reuse the primary ray.
        gFirstHit[pixelIndex] = firstHit;
        gRawColor[pixel] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        gRawDepth[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const bool primaryIsWater = (gInstanceData[primaryPayload.instanceId].flags & 1u) != 0u;
    const float3 surfacePosition = primaryPayload.hitPosition;
    float3 surfaceNormal = SafeNormalize(primaryPayload.worldNormal,
        float3(0.0f, 1.0f, 0.0f));
    // FirstHitSurface is consumed by the AO/GI and shadow spatial filters, so ensure its
    // world normal always points toward the main camera even on back-facing geometry.
    if (dot(surfaceNormal, gCamera.position.xyz - surfacePosition) < 0.0f)
    {
        surfaceNormal = -surfaceNormal;
    }
    const float4 clip = mul(float4(surfacePosition, 1.0f), gCamera.viewProj);
    const float ndcZ = clip.z / max(clip.w, 1e-5f);
    const float eyeDistance = length(surfacePosition - gCamera.position.xyz);

    firstHit.normalAndValid = float4(surfaceNormal, 1.0f);
    firstHit.depthParams = float4(primaryPayload.hitDistance, ndcZ, eyeDistance, 0.0f);
    firstHit.ids = uint4(primaryPayload.materialIndex, primaryPayload.instanceId,
                         primaryPayload.geometryId, primaryIsWater ? 2u : 1u);
    gFirstHit[pixelIndex] = firstHit;

    if (primaryIsWater)
    {
        // Water stays neutral for AO/GI itself, but its hit is recorded for shadow rays.
        gRawColor[pixel] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        gRawDepth[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    if (!all(isfinite(surfacePosition)) || !all(isfinite(surfaceNormal)))
    {
        gRawColor[pixel] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        gRawDepth[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
    const uint frame = (uint)gAOParams.z;
    const float originBias = 0.003f;

    // ---- AO: short cosine-weighted hemisphere visibility ----
    float occludedSamples = 0.0f;
    [unroll]
    for (uint aoSample = 0u; aoSample < kAOSamples; ++aoSample)
    {
        const float2 r = Random2(pixel, frame, 11u + aoSample);
        const float3 sampleDirection = CosineHemisphere(r, surfaceNormal);
        if (dot(sampleDirection, surfaceNormal) <= 0.0f)
        {
            continue;   // never trace a sample below the visible-side normal
        }

        RayDesc aoRay;
        aoRay.Origin = surfacePosition + surfaceNormal * originBias;
        aoRay.Direction = sampleDirection;
        aoRay.TMin = 0.0f;
        aoRay.TMax = gAOParams.x;

        AOGIPayload aoPayload;
        InitPayload(aoPayload, 1u);
        // First accepted hit is enough for occlusion. The any-hit shader still skips
        // alpha-tested geometry before the hit is accepted.
        TraceRay(gScene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, gInstanceMasks.y,
                 0, 0, 0, aoRay, aoPayload);
        if (aoPayload.occluded != 0u)
        {
            occludedSamples += 1.0f;
        }
    }
    const float ao = 1.0f - occludedSamples / float(kAOSamples);

    // ---- GI: one diffuse bounce, miss contributes zero ----
    float3 gi = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint giSample = 0u; giSample < kGISamples; ++giSample)
    {
        const float2 r = Random2(pixel, frame, 101u + giSample);
        const float3 sampleDirection = CosineHemisphere(r, surfaceNormal);
        if (dot(sampleDirection, surfaceNormal) <= 0.0f)
        {
            continue;   // never trace a sample below the visible-side normal
        }

        RayDesc giRay;
        giRay.Origin = surfacePosition + surfaceNormal * originBias;
        giRay.Direction = sampleDirection;
        giRay.TMin = 0.0f;
        giRay.TMax = gGIParams.y;

        AOGIPayload giPayload;
        InitPayload(giPayload, 2u);
        TraceRay(gScene, 0, gInstanceMasks.z, 0, 0, 0, giRay, giPayload);
        gi += giPayload.bounceRadiance;
    }
    gi /= float(kGISamples);

    // Store the main-camera depth for the temporal/spatial resolve. The water pixel is not
    // shaded with this texture; model_lit.frag.hlsl only samples it for model draws.
    gRawColor[pixel] = float4(gi, saturate(ao));
    gRawDepth[pixel] = float4(ndcZ, eyeDistance, 1.0f, 0.0f);
}

[shader("miss")]
void MissAOGI(inout AOGIPayload payload)
{
    payload.hitDistance = -1.0f;
    payload.occluded = 0u;
    payload.bounceRadiance = float3(0.0f, 0.0f, 0.0f);
}

[shader("anyhit")]
void AnyHitAOGI(inout AOGIPayload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
    if (payload.kind == 0u)
    {
        return;    // the primary ray still stops on the skirt, keeping its mask correct
    }

    const uint geometry = GeometryIndex();
    const uint alphaMask = gInstanceAlphaMasks[InstanceID()];
    if ((alphaMask & (1u << geometry)) != 0u)
    {
        IgnoreHit();   // alpha-tested geometry does not cast a solid AO/GI occluder
    }
}

[shader("closesthit")]
void ClosestHitAOGI(inout AOGIPayload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
    payload.hitDistance = RayTCurrent();
    payload.instanceId = InstanceID();
    payload.geometryId = GeometryIndex();

    if (payload.kind == 1u)
    {
        payload.occluded = 1u;
        return;    // AO only needs the fact that something was hit
    }

    if ((gInstanceData[payload.instanceId].flags & 1u) != 0u)
    {
        // The water plane has no geometry/material table entry. Record its plane hit for
        // the primary ray (shared first-hit) and let GI rays bounce off the water body.
        // AO rays already returned above with occluded = 1.
        payload.hitPosition = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
        payload.worldNormal = float3(0.0f, 1.0f, 0.0f);
        payload.materialIndex = 0xFFFFFFFFu;
        if (payload.kind == 2u)
        {
            payload.bounceRadiance = ComputeBounceRadianceFromAlbedo(
                payload.hitPosition, payload.worldNormal, kWaterBounceAlbedo);
        }
        return;
    }

    float3 worldPosition;
    float3 worldNormal;
    uint materialIndex;
    FetchHitSurface(attributes, worldPosition, worldNormal, materialIndex);
    payload.hitPosition = worldPosition;
    payload.worldNormal = worldNormal;
    payload.materialIndex = materialIndex;

    if (payload.kind == 2u)
    {
        payload.bounceRadiance = ComputeBounceRadiance(worldPosition, worldNormal, materialIndex);
    }
}
