#pragma once

#include "RaytracingShadow.h"
#include "SpotLightConfig.h"

#include <DirectXMath.h>
#include <d3d12.h>
#include <string>
#include <vector>

// Fixed capacity of the ByteAddressBuffer SRV table bound to gGeometryBuffers[].
constexpr UINT kAOGIGeometryBufferTableCount = 64;

// GPU-visible record per BLAS geometry (one per model subset). The vertex/index buffers
// themselves are the existing DirectXTK buffers; this record only tells a ray hit how to
// read them. All indices/offsets are in shader terms:
//   vertex element address = (vertexOffset + index) * vertexStride
//   index byte address     = indexOffset + index * (indexFormat == 1 ? 4 : 2)
struct AOGIGeometryData
{
	uint32_t vertexBufferIndex = 0; // descriptor slot in the geometry SRV table
	uint32_t indexBufferIndex = 0;
	uint32_t vertexOffset = 0;      // in vertices
	uint32_t indexOffset = 0;       // in bytes
	uint32_t vertexStride = 0;
	uint32_t indexFormat = 0;       // 0 = 16-bit, 1 = 32-bit
	uint32_t materialIndex = 0;
	uint32_t flags = 0;             // bit 0: alpha-tested subset
};

// Stage 6 MVP material record. The current model's diffuse colour is mostly white and its
// albedo lives in textures; `albedo` here is a per-subset constant approximation (diffuse
// colour * toon ambient) until texture-sampled bounce albedo is added.
struct AOGIMaterialData
{
	DirectX::XMFLOAT4 albedo;
	DirectX::XMFLOAT4 ambient;
	DirectX::XMFLOAT4 specular;
	DirectX::XMFLOAT4 emissive;
};

// Per-TLAS-instance data, indexed by InstanceID().
struct AOGIInstanceData
{
	uint32_t geometryBase = 0; // added to GeometryIndex()
	uint32_t flags = 0;        // bit 0: water/ground (no geometry/material table entry)
	uint32_t pad0 = 0;
	uint32_t pad1 = 0;
};

// Stage 6 shared main-view first hit. Written by the AO/GI primary-ray pass for every
// pixel, then consumed by the main-view shadow raygen instead of tracing its own primary
// ray. Water pixels are included so the first-hit visibility matches the shadow primary
// mask; AO/GI itself still outputs neutral values for them.
struct AOGIFirstHitSurface
{
	DirectX::XMFLOAT4 normalAndValid; // xyz: world normal, w: 1 = valid hit, 0 = miss
	DirectX::XMFLOAT4 depthParams;    // x: primary hit distance, y: NDC z, z: eye distance
	DirectX::XMUINT4 ids;             // x: material index, y: instance, z: geometry, w: flags
};

struct AOGICameraConstants
{
	DirectX::XMFLOAT4 position;                 // xyz: eye position
	DirectX::XMFLOAT4X4 invViewProj;
	DirectX::XMFLOAT4X4 viewProj;
	DirectX::XMFLOAT4 params;                   // x: tan(fovX/2), y: tan(fovY/2)
};

struct AOGILightConstants
{
	DirectX::XMFLOAT4 position;   // xyz: light position
	DirectX::XMFLOAT4 target;     // xyz: spotlight target
	DirectX::XMFLOAT4 color;      // rgb: light colour
	DirectX::XMFLOAT4 params;     // x: intensity, y: range, z/w: inner/outer cone in degrees
	DirectX::XMFLOAT4 shadow;     // x: area radius, y: shadow strength (unused by AO/GI)
};

struct AOGIConstants
{
	AOGICameraConstants camera;
	AOGILightConstants light;
	// x: AO radius, y: AO strength, z: frame index (drives sample rotation), w: unused
	DirectX::XMFLOAT4 aoParams;
	// x: GI strength, y: GI max distance, z/w: unused
	DirectX::XMFLOAT4 giParams;
	// x: primary ray mask (model + water), y: AO ray mask, z: GI ray mask (model + water)
	DirectX::XMUINT4 instanceMasks;
};

static_assert(sizeof(AOGIGeometryData) == 32, "AOGIGeometryData layout must match HLSL");
static_assert(sizeof(AOGIMaterialData) == 64, "AOGIMaterialData layout must match HLSL");
static_assert(sizeof(AOGIInstanceData) == 16, "AOGIInstanceData layout must match HLSL");
static_assert(sizeof(AOGIFirstHitSurface) == 48, "AOGIFirstHitSurface layout must match HLSL");
static_assert(sizeof(AOGIConstants) <= 512, "AO/GI constants must fit the 512-byte cbuffer");

class SdkMeshModel;
class ToonMaterialSet;

// Stage 6: ray-traced ambient occlusion + one-bounce diffuse GI for the main camera.
// It owns its own DXR state object, GPU tables, geometry SRVs, ray outputs, temporal
// history and spatial resolve. The resolved texture is an RGBA16F target, while rawDepth
// is RGBA32F so NDC z survives reprojection; the targets are:
// RGB = GI radiance, A = AO.
class RaytracingAOGIPass
{
public:
	RaytracingAOGIPass() = default;
	~RaytracingAOGIPass() { Release(); }

	RaytracingAOGIPass(const RaytracingAOGIPass&) = delete;
	RaytracingAOGIPass& operator=(const RaytracingAOGIPass&) = delete;
	RaytracingAOGIPass(RaytracingAOGIPass&&) noexcept = default;
	RaytracingAOGIPass& operator=(RaytracingAOGIPass&&) noexcept = default;

	bool Initialize(ID3D12Device5* device5, ID3D12Device* device,
		UINT width, UINT height, const std::string& contentRoot);
	void Release();

	bool IsReady() const { return mReady; }
	UINT GetWidth() const { return mWidth; }
	UINT GetHeight() const { return mHeight; }

	// Scene-owned AO/GI tables now live inside the pass. The Renderer feeds the model and
	// material data once; the pass uploads and owns the geometry/material/instance buffers
	// and creates the raw vertex/index SRVs in its own descriptor heap.
	bool CreateAOGITables(ID3D12Device* device, const SdkMeshModel& model,
		const ToonMaterialSet& toonMaterials, UINT tlasInstanceCount, UINT modelInstanceId);
	bool CreateAOGIGeometrySrvs(ID3D12Device* device, const SdkMeshModel& model);
	bool HasSceneData() const
	{
		return mGeometryDataBuffer && mMaterialDataBuffer && mInstanceDataBuffer &&
			mGeometrySrvsReady;
	}

	// The same view * projection the rasterizer uses for the main camera.
	void SetCamera(const DirectX::XMFLOAT3& eye, const DirectX::XMFLOAT4X4& viewProjection,
		float tanHalfFovX, float tanHalfFovY);
	void SetLight(const SpotLightConfig::Output& light);
	void ResetHistory()
	{
		mHistoryValid = false;
		mHasPreviousFrame = false;
	}

	// alphaMaskAddress comes from the main shadow pass because that buffer is owned by the
	// shadow pass and recreated by resize. The AO/GI tables are pass-owned now.
	void Dispatch(ID3D12GraphicsCommandList4* commandList,
		D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, D3D12_GPU_VIRTUAL_ADDRESS alphaMaskAddress);

	// Scene-root binding: the main model shader reads the linearized resolved AO/GI target
	// through a root SRV (StructuredBuffer) at t4.
	D3D12_GPU_VIRTUAL_ADDRESS GetResolvedBufferAddress() const
	{
		return mResolvedBuffer ? mResolvedBuffer->GetGPUVirtualAddress() : 0;
	}

	// Main-view first hit produced by the AO/GI primary raygen. The main shadow pass reads
	// it as a root SRV; it is valid after Dispatch() has transitioned it to shader-read.
	D3D12_GPU_VIRTUAL_ADDRESS GetFirstHitBufferAddress() const
	{
		return mFirstHit ? mFirstHit->GetGPUVirtualAddress() : 0;
	}

private:
	enum class DescriptorSlot : UINT
	{
		RawColorUav = 0,
		RawDepthUav = 1,
		FirstHitUav = 2,
		RawColorSrv = 3,
		RawDepthSrv = 4,
		HistoryColorSrv0 = 5,
		HistoryColorSrv1 = 6,
		HistoryDepthSrv0 = 7,
		HistoryDepthSrv1 = 8,
		ResolvedSrv = 9,
		FirstHitSrv = 10,
		HistoryNormalSrv0 = 11,
		HistoryNormalSrv1 = 12,
		Count
	};

	enum class RenderTargetSlot : UINT
	{
		HistoryColor0 = 0,
		HistoryColor1 = 1,
		HistoryDepth0 = 2,
		HistoryDepth1 = 3,
		Resolved = 4,
		HistoryNormal0 = 5,
		HistoryNormal1 = 6,
		Count
	};

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(DescriptorSlot slot) const;
	D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(DescriptorSlot slot) const;
	D3D12_CPU_DESCRIPTOR_HANDLE RenderTarget(RenderTargetSlot slot) const;
	D3D12_CPU_DESCRIPTOR_HANDLE GetGeometrySrvCpuHandle(UINT index) const;
	D3D12_GPU_DESCRIPTOR_HANDLE GetGeometrySrvGpuTable() const;

	bool CreateTargets(ID3D12Device* device, UINT width, UINT height);
	bool CreatePipelines(ID3D12Device5* device5, ID3D12Device* device,
		const std::string& contentRoot);
	bool CreateDenoisePipelines(ID3D12Device* device, const std::string& contentRoot);

	void Transition(ID3D12GraphicsCommandList* commandList, ID3D12Resource* resource,
		D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES after);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> mRootSignature;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mDenoiseRootSignature;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mCopyRootSignature;
	Microsoft::WRL::ComPtr<ID3D12StateObject> mStateObject;
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> mStateObjectProps;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mTemporalPipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mSpatialPipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mCopyPipelineState;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mRtvHeap;

	D3D12ResourcePtr mSbtBuffer;
	D3D12ResourcePtr mConstants;
	D3D12ResourcePtr mDenoiseConstants;
	D3D12ResourcePtr mRawColor;
	D3D12ResourcePtr mRawDepth;
	D3D12ResourcePtr mHistoryColor[2];
	D3D12ResourcePtr mHistoryDepth[2];
	D3D12ResourcePtr mHistoryNormal[2];
	D3D12ResourcePtr mResolvedColor;
	D3D12ResourcePtr mResolvedBuffer;
	D3D12ResourcePtr mFirstHit;
	D3D12ResourcePtr mGeometryDataBuffer;
	D3D12ResourcePtr mMaterialDataBuffer;
	D3D12ResourcePtr mInstanceDataBuffer;

	D3D12_RESOURCE_STATES mRawColorState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mRawDepthState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mHistoryColorState[2] = {
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
	D3D12_RESOURCE_STATES mHistoryDepthState[2] = {
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
	D3D12_RESOURCE_STATES mHistoryNormalState[2] = {
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
	D3D12_RESOURCE_STATES mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mResolvedBufferState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mFirstHitState = D3D12_RESOURCE_STATE_COMMON;

	AOGIConstants mPendingConstants = {};
	DenoiseConstants mPendingDenoise = {};

	D3D12_GPU_VIRTUAL_ADDRESS mRayGenAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mMissAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mHitGroupAddress = 0;

	DirectX::XMFLOAT4X4 mPrevViewProj = {};
	DirectX::XMFLOAT3 mPrevCameraPosition = {0.0f, 0.0f, 0.0f};
	AOGILightConstants mPrevLight = {};
	bool mHasPreviousFrame = false;
	UINT mHistoryIndex = 0;
	bool mHistoryValid = false;
	UINT mFrameIndex = 0;
	bool mReady = false;
	UINT mWidth = 0;
	UINT mHeight = 0;
	UINT mDescriptorSize = 0;
	UINT mRtvDescriptorSize = 0;
	bool mGeometrySrvsReady = false;
};
