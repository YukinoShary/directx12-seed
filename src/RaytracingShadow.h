#pragma once

#include <d3d12.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <DirectXMath.h>
#include <wrl/client.h>

#include "RaytracingAS.h"   // D3D12ResourcePtr and AccelerationStructure::CreateGpuBuffer

// Matches cbuffer ShadowCB in shaders/rt_shadow.hlsl.
struct ShadowCameraConstants
{
	DirectX::XMFLOAT4 position;      // xyz: eye position
	// Inverse of view * projection. Unprojecting NDC with it keeps the ray generation
	// independent of how the view matrix is stored, which is what the rasteriser uses.
	DirectX::XMFLOAT4X4 invViewProj;
	// Forward view * projection. The raygen stores the NDC z of the hit point so the
	// temporal pass can rebuild the world position without touching the depth buffer.
	DirectX::XMFLOAT4X4 viewProj;
	DirectX::XMFLOAT4 params;        // x: tan(fovX/2), y: tan(fovY/2)
};

struct ShadowLightConstants
{
	DirectX::XMFLOAT4 position;   // xyz: light position, w: shadow strength
	DirectX::XMFLOAT4 color;      // rgb: light colour
};

struct ShadowConstants
{
	ShadowCameraConstants camera;
	ShadowLightConstants light;
	// x: area-light radius in world units (0 = hard shadow), y: frame index that drives the
	// per-frame noise rotation, z/w: unused.
	DirectX::XMFLOAT4 softShadowParams;
	// x: TraceRay instance inclusion mask. y: 1 when the shared main-view first-hit buffer
	// is valid for this dispatch. z/w: unused.
	DirectX::XMUINT4 instanceMaskParams;
};

static_assert(sizeof(ShadowConstants) <= 256, "shadow constants must fit one 256-byte cbuffer");

// Matches cbuffer DenoiseCB in shaders/rt_shadow_temporal.frag.hlsl and
// shaders/rt_shadow_spatial.frag.hlsl. Shared by both passes.
struct DenoiseConstants
{
	DirectX::XMFLOAT4X4 prevViewProj;   // previous frame view * projection (reprojection)
	DirectX::XMFLOAT4X4 invViewProj;    // current inverse view * projection (unprojection)
	// x: temporal history weight (shadow) or maximum accumulated frame count (AO/GI), y:
	// relative depth tolerance for the reprojection test, z/w: unused (both passes index
	// integer pixels, not UVs).
	DirectX::XMFLOAT4 params;
	// x: 1 when the history is usable this frame (0 discards it), y: spatial sigma for the
	// depth-bilateral weights, z: 1 when AO/GI may reuse GI history (light unchanged;
	// shadow ignores it), w: Gaussian sigma (in pixels) for the AO/GI spatial kernel
	// (shadow spatial does not use it).
	DirectX::XMFLOAT4 params2;
	// xyz: previous camera position, used by AO/GI to compare the reprojected history's
	// stored eye distance against the distance from the previous camera. w: unused.
	DirectX::XMFLOAT4 prevEye = {0.0f, 0.0f, 0.0f, 1.0f};
};

static_assert(sizeof(DenoiseConstants) <= 256, "denoise constants must fit one 256-byte cbuffer");

// Owns every GPU object the ray traced shadow pass needs (RGBA32F raw target for
// reprojection precision, RGBA16F history/resolved targets):
//
//   raw        <- raygen            (visibility, ndcZ, eye distance, hit flag)
//   history[i] <- temporal pass     (accumulated visibility)
//   resolved   <- spatial pass      (bilateral filtered visibility)
//   HDR colour <- composite         (multiplies the scene by resolved.r)
//
// Everything is released by the destructor (or Release()), so a caller only owns the object.
class RaytracingShadowPass
{
public:
	RaytracingShadowPass() = default;
	~RaytracingShadowPass() { Release(); }

	// Exclusive ownership: the pass cannot be copied, only moved.
	RaytracingShadowPass(const RaytracingShadowPass&) = delete;
	RaytracingShadowPass& operator=(const RaytracingShadowPass&) = delete;
	RaytracingShadowPass(RaytracingShadowPass&&) noexcept = default;
	RaytracingShadowPass& operator=(RaytracingShadowPass&&) noexcept = default;

	// `contentRoot` is the directory that holds shaders\rt_shadow.dxil (usually the cwd).
	// Re-initialising with a different size rebuilds the off-screen targets and drops the
	// temporal history (the resolution changed, so the old history is meaningless).
	bool Initialize(ID3D12Device5* device5, ID3D12Device* device,
		UINT width, UINT height, const std::string& contentRoot);

	void Release();

	bool IsReady() const { return mReady; }
	UINT GetWidth() const { return mWidth; }
	UINT GetHeight() const { return mHeight; }

	// `viewProjection` is the same view * projection the rasteriser uses; its inverse is
	// what the ray generation shader unprojects NDC through.
	void SetCamera(const DirectX::XMFLOAT3& eye, const DirectX::XMFLOAT4X4& viewProjection,
		float tanHalfFovX, float tanHalfFovY);

	void SetLight(const DirectX::XMFLOAT3& position, float strength);

	// Radius of the spherical area light in world units. 0 restores the hard shadow.
	void SetLightRadius(float radius);

	// Per-instance alpha geometry masks, indexed by TLAS InstanceID. Bit i set means
	// BLAS geometry i is alpha tested and shadow rays ignore hits on it.
	void SetInstanceAlphaMasks(const std::vector<UINT>& masks);

	// TraceRay InstanceInclusionMask for this pass's primary and shadow rays.
	void SetInstanceMask(UINT mask);

	// GPU address of the per-instance alpha-mask table. The AO/GI pass reuses the main
	// shadow pass's table instead of uploading a second copy.
	D3D12_GPU_VIRTUAL_ADDRESS GetInstanceAlphaMasksAddress() const
	{
		return mInstanceAlphaMasks ? mInstanceAlphaMasks->GetGPUVirtualAddress() : 0;
	}

	// Linearized resolved visibility for the model shader's direct-light shadow factor.
	D3D12_GPU_VIRTUAL_ADDRESS GetVisibilityBufferAddress() const
	{
		return mVisibilityBuffer ? mVisibilityBuffer->GetGPUVirtualAddress() : 0;
	}

	// How much of the scene a fully occluded pixel loses: 0 = no shadow, 1 = black.
	// Goes to the composite pass as a root 32-bit constant, so it needs no rebuild.
	void SetShadowStrength(float strength);

	// Records the ray dispatch, the temporal/spatial resolve, the linear visibility copy and
	// (when applyComposite is true) the legacy whole-image composite into `commandList`.
	// When `useFirstHit` is true, the raygen consumes the shared main first-hit buffer at
	// `firstHitAddress` instead of tracing its own primary ray. The reflected-camera pass
	// passes false because it has a different view.
	void Dispatch(ID3D12GraphicsCommandList4* commandList,
		D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, const D3D12_CPU_DESCRIPTOR_HANDLE& targetRtv,
		D3D12_GPU_VIRTUAL_ADDRESS firstHitAddress = 0, bool useFirstHit = false,
		bool applyComposite = true);

private:
	// Descriptor heap slot layout. This enum is the single source of truth for the slots:
	// views are created and bound by slot name, never by adding to a handle at the call site.
	enum class DescriptorSlot : UINT
	{
		RawUav = 0,        // RWTexture2D gRawOutput : register(u0)  -- written by the raygen
		RawSrv = 1,        // Texture2D    gRaw       : register(t0)  -- read by temporal
		HistorySrv0 = 2,   // Texture2D    gHistory   : register(t1)  -- read by temporal
		HistorySrv1 = 3,
		ResolvedSrv = 4,   // Texture2D    gResolved  : register(t0)  -- read by composite
		Count
	};

	// Render target slots of mRtvHeap (history ping-pong + the spatial output).
	enum class RenderTargetSlot : UINT
	{
		History0 = 0,
		History1 = 1,
		Resolved = 2,
		Count
	};

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(DescriptorSlot slot) const;
	D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(DescriptorSlot slot) const;
	D3D12_CPU_DESCRIPTOR_HANDLE RenderTarget(RenderTargetSlot slot) const;

	bool CreateTargets(ID3D12Device* device, UINT width, UINT height);
	bool CreatePipelines(ID3D12Device5* device5, ID3D12Device* device, const std::string& contentRoot);
	bool CreateDenoisePipelines(ID3D12Device* device, const std::string& contentRoot);
	bool CreateCompositePipeline(ID3D12Device* device, const std::string& contentRoot);
	bool CreateVisibilityCopyPipeline(ID3D12Device* device, const std::string& contentRoot);

	// Transitions `resource` to `after`, updating `state`; does nothing when it already
	// matches. Keeps the resource-state bookkeeping in one place.
	void Transition(ID3D12GraphicsCommandList* commandList, ID3D12Resource* resource,
		D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES after);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> mRootSignature;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mDenoiseRootSignature;      // temporal (t0 + t1 + b0)
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mSpatialRootSignature;      // spatial  (t0 + b0)
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mCompositeRootSignature;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mCopyRootSignature;
	Microsoft::WRL::ComPtr<ID3D12StateObject> mStateObject;
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> mStateObjectProps;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mTemporalPipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mSpatialPipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mCompositePipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mCopyPipelineState;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mRtvHeap;

	D3D12ResourcePtr mSbtBuffer;
	D3D12ResourcePtr mConstants;
	D3D12ResourcePtr mDenoiseConstants;
	// StructuredBuffer<uint> gInstanceAlphaMasks : register(t1)
	D3D12ResourcePtr mInstanceAlphaMasks;
	D3D12ResourcePtr mRawTarget;
	D3D12ResourcePtr mHistory[2];
	D3D12ResourcePtr mResolvedTarget;
	D3D12ResourcePtr mVisibilityBuffer;

	D3D12_RESOURCE_STATES mRawState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mHistoryState[2] = {
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
	D3D12_RESOURCE_STATES mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES mVisibilityBufferState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	ShadowConstants mPendingConstants = {};
	DenoiseConstants mPendingDenoise = {};

	D3D12_GPU_VIRTUAL_ADDRESS mRayGenAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mMissAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mHitGroupAddress = 0;

	// Reprojection state.
	DirectX::XMFLOAT4X4 mPrevViewProj = {};
	DirectX::XMFLOAT3 mPrevCameraPosition = {0.0f, 0.0f, 0.0f};
	DirectX::XMFLOAT3 mPrevLightPosition = {0.0f, 0.0f, 0.0f};
	bool mHasPreviousFrame = false;
	UINT mHistoryIndex = 0;      // slot the temporal pass reads (last frame's result)
	bool mHistoryValid = false;
	UINT mFrameIndex = 0;

	float mShadowStrength = 0.65f;
	float mLightRadius = 0.15f;
	UINT mWidth = 0;
	UINT mHeight = 0;
	UINT mDescriptorSize = 0;
	UINT mRtvDescriptorSize = 0;
	bool mReady = false;
};
