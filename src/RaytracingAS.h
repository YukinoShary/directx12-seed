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

// Owns one bottom-level acceleration structure (BLAS) covering the whole model.
// The BLAS is derived data: it is built once from the vertex/index buffers that
// DirectXTK already uploaded, so the sdkmesh file is never modified or re-read.
class BottomLevelAS
{
public:
	BottomLevelAS() = default;

	// Exclusive ownership: the BLAS cannot be copied, only moved. Copying would mean two
	// objects releasing the same D3D12 resource, and a BVH cannot be duplicated anyway.
	BottomLevelAS(const BottomLevelAS&) = delete;
	BottomLevelAS& operator=(const BottomLevelAS&) = delete;
	BottomLevelAS(BottomLevelAS&&) noexcept = default;
	BottomLevelAS& operator=(BottomLevelAS&&) noexcept = default;

	// Records and submits a one-shot build on `queue`, then blocks until the GPU is done.
	// Returns false (leaving the object empty) when DXR is unavailable, the driver refuses
	// the build, or any subset geometry is malformed.
	bool Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
		const std::vector<SdkMeshModel::SubsetGeometry>& subsets);

	void Destroy();

	bool IsValid() const { return m_asBuffer != nullptr; }
	ID3D12Resource* GetResource() const { return m_asBuffer.get(); }
	D3D12_GPU_VIRTUAL_ADDRESS GetGpuAddress() const { return m_gpuAddress; }
	uint64_t GetSizeBytes() const { return m_sizeBytes; }
	uint64_t GetScratchBytes() const { return m_scratchBytes; }
	uint32_t GetGeometryCount() const { return m_geometryCount; }

private:
	D3D12ResourcePtr m_asBuffer;
	D3D12_GPU_VIRTUAL_ADDRESS m_gpuAddress = 0;
	uint64_t m_sizeBytes = 0;
	uint64_t m_scratchBytes = 0;
	uint32_t m_geometryCount = 0;
};

// Owns the top-level acceleration structure: a single instance that references the BLAS
// with the same world transform the rasterizer uses.
class TopLevelAS
{
public:
	TopLevelAS() = default;

	TopLevelAS(const TopLevelAS&) = delete;
	TopLevelAS& operator=(const TopLevelAS&) = delete;
	TopLevelAS(TopLevelAS&&) noexcept = default;
	TopLevelAS& operator=(TopLevelAS&&) noexcept = default;

	// `worldTransform` must match the matrix used for rasterization (including the Z
	// mirror the model was exported with), otherwise rays hit a different placement.
	bool Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
		D3D12_GPU_VIRTUAL_ADDRESS blasAddress, const DirectX::XMFLOAT4X4& worldTransform);

	void Destroy();

	bool IsValid() const { return m_asBuffer != nullptr; }
	D3D12_GPU_VIRTUAL_ADDRESS GetGpuAddress() const { return m_gpuAddress; }
	uint64_t GetSizeBytes() const { return m_sizeBytes; }

private:
	D3D12ResourcePtr m_asBuffer;
	D3D12ResourcePtr m_instanceBuffer;
	D3D12_GPU_VIRTUAL_ADDRESS m_gpuAddress = 0;
	uint64_t m_sizeBytes = 0;
};
