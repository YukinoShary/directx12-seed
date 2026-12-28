// Copies the resolved shadow visibility to a linear float buffer. The forward model shader
// samples this after the shadow resolve so only its direct spotlight term is shadowed; the
// ambient, GI and emissive terms remain untouched.

Texture2D<float4> gVisibility : register(t0);
RWStructuredBuffer<float> gVisibilityLinear : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint width = 0;
    uint height = 0;
    gVisibility.GetDimensions(width, height);
    if (any(dispatchThreadId.xy >= uint2(width, height)))
    {
        return;
    }

    gVisibilityLinear[dispatchThreadId.y * width + dispatchThreadId.x] =
        gVisibility.Load(int3(dispatchThreadId.xy, 0)).r;
}
