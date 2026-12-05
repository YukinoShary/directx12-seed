#pragma once

#include <d3d12.h>
#include <cstdint>
#include <memory>
#include <string>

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
	// Bit i set = BLAS geometry i is alpha tested (skirt, hair); shadow rays skip it.
	DirectX::XMUINT4 alphaGeometryMask;
};

// Owns every GPU object the ray traced shadow pass needs: the ray tracing root signature,
// the DXIL state object, the shader binding table, the camera/light constants, the
// visibility render target, its descriptor heap and the composite pipeline.
//
// Everything is released by the destructor, so a caller only has to own the object: no
// manual Release(), no separate teardown order to remember.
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
	// Re-initialising with a different size rebuilds the off-screen target.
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

	// Bit i set = BLAS geometry i is alpha tested; shadow rays ignore those geometries.
	void SetAlphaGeometryMask(UINT mask);

	// How much of the scene a fully occluded pixel loses: 0 = no shadow, 1 = black.
	// Goes to the composite pass as a root 32-bit constant, so it needs no rebuild.
	void SetShadowStrength(float strength);

	// Records the ray dispatch and the darkening composite into `commandList`.
	void Dispatch(ID3D12GraphicsCommandList4* commandList,
		D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, const D3D12_CPU_DESCRIPTOR_HANDLE& targetRtv);

private:
	// Descriptor heap slot layout. This enum is the single source of truth for the slots:
	// views are created and bound by slot name, never by adding to a handle at the call site.
	enum class DescriptorSlot : UINT
	{
		VisibilityUav = 0,   // RWTexture2D gVisibility : register(u0) -- written by the raygen
		VisibilitySrv = 1,   // Texture2D gVisibility : register(t0)   -- sampled by the composite
		Count
	};

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptor(DescriptorSlot slot) const;
	D3D12_GPU_DESCRIPTOR_HANDLE GpuDescriptor(DescriptorSlot slot) const;

	bool CreateTargets(ID3D12Device* device, UINT width, UINT height);
	bool CreatePipelines(ID3D12Device5* device5, ID3D12Device* device, const std::string& contentRoot);
	bool CreateCompositePipeline(ID3D12Device* device, const std::string& contentRoot);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> mRootSignature;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> mCompositeRootSignature;
	Microsoft::WRL::ComPtr<ID3D12StateObject> mStateObject;
	Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> mStateObjectProps;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mCompositePipelineState;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mHeap;

	D3D12ResourcePtr mSbtBuffer;
	D3D12ResourcePtr mConstants;
	D3D12ResourcePtr mVisibilityTarget;
	D3D12_RESOURCE_STATES mVisibilityState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	ShadowConstants* mMappedConstants = nullptr;
	ShadowConstants mPendingConstants = {};

	D3D12_GPU_VIRTUAL_ADDRESS mRayGenAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mMissAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS mHitGroupAddress = 0;

	float mShadowStrength = 0.65f;
	UINT mWidth = 0;
	UINT mHeight = 0;
	UINT mDescriptorSize = 0;
	bool mReady = false;
};
