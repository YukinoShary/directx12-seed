#pragma once

#include <d3d12.h>
#include <cstdint>
#include <memory>
#include <vector>

#include <DirectXMath.h>

#include "SdkMeshModel.h"

// D3D12 resources come back with a refcount of 1 and are released with Release(),
// so a unique_ptr deleter is all that is needed to express exclusive ownership.
struct D3D12ResourceDeleter
{
	void operator()(ID3D12Resource* resource) const
	{
		if (resource)
		{
			resource->Release();
		}
	}
};

using D3D12ResourcePtr = std::unique_ptr<ID3D12Resource, D3D12ResourceDeleter>;

// Common state and behaviour shared by the bottom- and top-level acceleration structures:
// the structure resource, its GPU address, and the one-shot build/barrier/fence plumbing.
// The concrete structures differ only in how they assemble the build inputs.
class AccelerationStructure
{
public:
	virtual ~AccelerationStructure() = default;

	// Exclusive ownership: an acceleration structure cannot be copied (two objects would
	// release the same D3D12 resource), but it can be moved.
	AccelerationStructure(const AccelerationStructure&) = delete;
	AccelerationStructure& operator=(const AccelerationStructure&) = delete;
	AccelerationStructure(AccelerationStructure&&) noexcept = default;
	AccelerationStructure& operator=(AccelerationStructure&&) noexcept = default;

	bool IsValid() const { return m_asBuffer != nullptr; }
	ID3D12Resource* GetResource() const { return m_asBuffer.get(); }
	D3D12_GPU_VIRTUAL_ADDRESS GetGpuAddress() const { return m_gpuAddress; }
	uint64_t GetSizeBytes() const { return m_sizeBytes; }

	// Committed-buffer factory, also used by the ray tracing pass for its SBT and camera
	// constant buffer.
	static D3D12ResourcePtr CreateGpuBuffer(ID3D12Device* device, UINT64 size,
		D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initialState, const wchar_t* name,
		D3D12_HEAP_TYPE heapType = D3D12_HEAP_TYPE_DEFAULT);

protected:
	AccelerationStructure() = default;

	// Records a one-shot build (optionally surrounding it with caller-supplied barriers),
	// submits it, and blocks until the GPU finishes.
	bool SubmitBuild(ID3D12Device5* device5, ID3D12CommandQueue* queue,
		const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC& buildDesc,
		const std::vector<D3D12_RESOURCE_BARRIER>* preBuildBarriers = nullptr,
		const std::vector<D3D12_RESOURCE_BARRIER>* postBuildBarriers = nullptr);

	D3D12ResourcePtr m_asBuffer;
	D3D12_GPU_VIRTUAL_ADDRESS m_gpuAddress = 0;
	uint64_t m_sizeBytes = 0;
};

// Owns one bottom-level acceleration structure (BLAS) covering the whole model.
// The BLAS is derived data: it is built once from the vertex/index buffers that
// DirectXTK already uploaded, so the sdkmesh file is never modified or re-read.
class BottomLevelAS : public AccelerationStructure
{
public:
	BottomLevelAS() = default;

	// Records and submits a one-shot build on `queue`, then blocks until the GPU is done.
	// Returns false (leaving the object empty) when DXR is unavailable, the driver refuses
	// the build, or any subset geometry is malformed.
	bool Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
		const std::vector<SdkMeshModel::SubsetGeometry>& subsets);

	void Destroy();

	uint64_t GetScratchBytes() const { return m_scratchBytes; }
	uint32_t GetGeometryCount() const { return m_geometryCount; }

private:
	// Adds one transition per distinct resource (the model shares a single vertex and a
	// single index buffer across all subsets, so duplicates must be filtered out).
	static void AddTransition(std::vector<D3D12_RESOURCE_BARRIER>& barriers,
		std::vector<ID3D12Resource*>& uniqueResources, ID3D12Resource* resource,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);

	uint64_t m_scratchBytes = 0;
	uint32_t m_geometryCount = 0;
};

// One TLAS instance. The transform must match the matrix used for rasterization (including
// the Z mirror the model was exported with), otherwise rays hit a different placement.
struct TopLevelASInstance
{
	D3D12_GPU_VIRTUAL_ADDRESS blasAddress = 0;
	DirectX::XMFLOAT4X4 worldTransform = {};
	UINT instanceID = 0;
	// Bit mask used by TraceRay's InstanceInclusionMask. Different ray passes can select
	// different instance sets (for example the reflection shadow pass ignores the water).
	UINT instanceMask = 0xFF;
	D3D12_RAYTRACING_INSTANCE_FLAGS flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
};

// Owns the top-level acceleration structure. Every instance references one of the BLASes
// with the same world transform the rasterizer uses.
class TopLevelAS : public AccelerationStructure
{
public:
	TopLevelAS() = default;

	bool Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
		const std::vector<TopLevelASInstance>& instances);

	void Destroy();

private:
	D3D12ResourcePtr m_instanceBuffer;
};
