// Stage 6: linearize the resolved AO/GI texture so the forward model shader can read it
// through a root SRV (StructuredBuffer) at t4. D3D12 only allows one CBV/SRV/UAV heap at a
// time, so putting the AO/GI texture in the model's texture heap would require rebuilding
// that heap; a small copy to a StructuredBuffer avoids that.

Texture2D<float4> gResolved : register(t0);
RWStructuredBuffer<float4> gResolvedLinear : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint width = 0;
    uint height = 0;
    gResolved.GetDimensions(width, height);
    if (dispatchThreadId.x >= width || dispatchThreadId.y >= height)
    {
        return;
    }
    gResolvedLinear[dispatchThreadId.y * width + dispatchThreadId.x] =
        gResolved.Load(int3(dispatchThreadId.xy, 0));
}
