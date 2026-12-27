#include "RaytracingAS.h"

#include <cstdio>
#include <d3d12.h>

#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
	// HANDLE is a plain void*, so it needs its own RAII wrapper (CloseHandle).
	struct HandleDeleter
	{
		void operator()(void* handle) const
		{
			if (handle)
			{
				CloseHandle(handle);
			}
		}
	};

	using UniqueHandle = std::unique_ptr<void, HandleDeleter>;
}

// ---- AccelerationStructure ------------------------------------------------------------

D3D12ResourcePtr AccelerationStructure::CreateGpuBuffer(ID3D12Device* device, UINT64 size,
	D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initialState, const wchar_t* name,
	D3D12_HEAP_TYPE heapType)
{
	if (!device || size == 0)
	{
		return nullptr;
	}

	D3D12_HEAP_PROPERTIES heapProperties = {};
	heapProperties.Type = heapType;

	D3D12_RESOURCE_DESC description = {};
	description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	description.Width = size;
	description.Height = 1;
	description.DepthOrArraySize = 1;
	description.MipLevels = 1;
	description.Format = DXGI_FORMAT_UNKNOWN;
	description.SampleDesc.Count = 1;
	description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	description.Flags = flags;

	ID3D12Resource* raw = nullptr;
	const HRESULT hr = device->CreateCommittedResource(
		&heapProperties, D3D12_HEAP_FLAG_NONE, &description, initialState,
		nullptr, IID_PPV_ARGS(&raw));
	if (FAILED(hr))
	{
		return D3D12ResourcePtr();
	}

	raw->SetName(name);
	return D3D12ResourcePtr(raw);
}

bool AccelerationStructure::SubmitBuild(ID3D12Device5* device5, ID3D12CommandQueue* queue,
	const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC& buildDesc,
	const std::vector<D3D12_RESOURCE_BARRIER>* preBuildBarriers,
	const std::vector<D3D12_RESOURCE_BARRIER>* postBuildBarriers)
{
	if (!device5 || !queue || !m_asBuffer)
	{
		return false;
	}

	ComPtr<ID3D12CommandAllocator> allocator;
	ComPtr<ID3D12GraphicsCommandList4> commandList;
	if (FAILED(device5->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
			IID_PPV_ARGS(allocator.GetAddressOf()))) ||
		FAILED(device5->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
			nullptr, IID_PPV_ARGS(commandList.GetAddressOf()))))
	{
		return false;
	}

	if (preBuildBarriers && !preBuildBarriers->empty())
	{
		commandList->ResourceBarrier(static_cast<UINT>(preBuildBarriers->size()),
			preBuildBarriers->data());
	}

	commandList->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

	D3D12_RESOURCE_BARRIER uavBarrier = {};
	uavBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	uavBarrier.UAV.pResource = m_asBuffer.get();
	commandList->ResourceBarrier(1, &uavBarrier);

	if (postBuildBarriers && !postBuildBarriers->empty())
	{
		commandList->ResourceBarrier(static_cast<UINT>(postBuildBarriers->size()),
			postBuildBarriers->data());
	}

	if (FAILED(commandList->Close()))
	{
		return false;
	}

	ID3D12CommandList* commandLists[] = { commandList.Get() };
	queue->ExecuteCommandLists(1, commandLists);

	ComPtr<ID3D12Fence> fence;
	UniqueHandle fenceEvent(CreateEventEx(nullptr, nullptr, 0, EVENT_ALL_ACCESS));
	if (FAILED(device5->CreateFence(0, D3D12_FENCE_FLAG_NONE,
			IID_PPV_ARGS(fence.GetAddressOf()))) ||
		!fenceEvent)
	{
		return false;
	}

	const UINT64 fenceValue = 1;
	if (FAILED(queue->Signal(fence.Get(), fenceValue)))
	{
		return false;
	}
	if (fence->GetCompletedValue() < fenceValue)
	{
		if (FAILED(fence->SetEventOnCompletion(fenceValue, fenceEvent.get())))
		{
			return false;
		}
		WaitForSingleObject(fenceEvent.get(), INFINITE);
	}
	return true;
}

// ---- BottomLevelAS -------------------------------------------------------------------

void BottomLevelAS::AddTransition(std::vector<D3D12_RESOURCE_BARRIER>& barriers,
	std::vector<ID3D12Resource*>& uniqueResources, ID3D12Resource* resource,
	D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	if (!resource)
	{
		return;
	}

	for (size_t i = 0; i < uniqueResources.size(); ++i)
	{
		if (uniqueResources[i] == resource)
		{
			return;
		}
	}
	uniqueResources.push_back(resource);

	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
	barrier.Transition.pResource = resource;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = before;
	barrier.Transition.StateAfter = after;
	barriers.push_back(barrier);
}

void BottomLevelAS::Destroy()
{
	m_asBuffer.reset();
	m_gpuAddress = 0;
	m_sizeBytes = 0;
	m_scratchBytes = 0;
	m_geometryCount = 0;
}

bool BottomLevelAS::Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
	const std::vector<SdkMeshModel::SubsetGeometry>& subsets)
{
	Destroy();

	if (!device5 || !queue || subsets.empty())
	{
		return false;
	}

	// ---- 1) one geometry description per material subset ----
	std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries(subsets.size());
	for (size_t i = 0; i < subsets.size(); ++i)
	{
		const SdkMeshModel::SubsetGeometry& subset = subsets[i];
		if (!subset.vertexBuffer || !subset.indexBuffer || subset.indexCount == 0)
		{
			printf("[RT] BLAS: subset %zu has no usable geometry\n", i);
			return false;
		}

		const UINT indexSizeBytes = (subset.indexFormat == DXGI_FORMAT_R32_UINT) ? 4u : 2u;

		D3D12_RAYTRACING_GEOMETRY_DESC& geometry = geometries[i];
		geometry = {};
		geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
		// The skirt layer is alpha tested when it is drawn; leaving it non-opaque keeps
		// the door open for an any-hit shader. Everything else is fully opaque.
		geometry.Flags = subset.isAlpha
			? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE
			: D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
		geometry.Triangles.VertexBuffer.StartAddress =
			subset.vertexAddress + static_cast<UINT64>(subset.vertexOffset) * subset.vertexStride;
		geometry.Triangles.VertexBuffer.StrideInBytes = subset.vertexStride;
		geometry.Triangles.VertexCount = subset.vertexCount;
		geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
		geometry.Triangles.IndexBuffer =
			subset.indexAddress + static_cast<UINT64>(subset.startIndex) * indexSizeBytes;
		geometry.Triangles.IndexCount = subset.indexCount;
		geometry.Triangles.IndexFormat = subset.indexFormat;
		geometry.Triangles.Transform3x4 = 0;
	}

	// ---- 2) ask the driver how much memory the build needs ----
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.pGeometryDescs = geometries.data();
	inputs.NumDescs = static_cast<UINT>(geometries.size());
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuildInfo = {};
	device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuildInfo);
	if (prebuildInfo.ResultDataMaxSizeInBytes == 0)
	{
		printf("[RT] BLAS: prebuild info reported 0 bytes\n");
		return false;
	}

	m_scratchBytes = prebuildInfo.ScratchDataSizeInBytes;

	D3D12ResourcePtr scratch = CreateGpuBuffer(device5, prebuildInfo.ScratchDataSizeInBytes,
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"BLAS scratch");

	m_asBuffer = CreateGpuBuffer(device5, prebuildInfo.ResultDataMaxSizeInBytes,
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"BLAS");

	if (!scratch || !m_asBuffer)
	{
		printf("[RT] BLAS: failed to allocate the acceleration structure buffers\n");
		Destroy();
		return false;
	}

	m_gpuAddress = m_asBuffer->GetGPUVirtualAddress();
	m_sizeBytes = prebuildInfo.ResultDataMaxSizeInBytes;
	m_geometryCount = static_cast<UINT>(geometries.size());

	// ---- 3) submit the build, moving the geometry into and out of the readable state ----
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDescription = {};
	buildDescription.DestAccelerationStructureData = m_gpuAddress;
	buildDescription.Inputs = inputs;
	buildDescription.SourceAccelerationStructureData = 0;   // full build, not an update
	buildDescription.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();

	std::vector<D3D12_RESOURCE_BARRIER> toReadable;
	std::vector<ID3D12Resource*> uniqueResources;
	for (size_t i = 0; i < subsets.size(); ++i)
	{
		AddTransition(toReadable, uniqueResources, subsets[i].vertexBuffer,
			D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		AddTransition(toReadable, uniqueResources, subsets[i].indexBuffer,
			D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	}

	std::vector<D3D12_RESOURCE_BARRIER> backToCommon;
	std::vector<ID3D12Resource*> uniqueBack;
	for (size_t i = 0; i < subsets.size(); ++i)
	{
		AddTransition(backToCommon, uniqueBack, subsets[i].vertexBuffer,
			D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
		AddTransition(backToCommon, uniqueBack, subsets[i].indexBuffer,
			D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
	}

	if (!SubmitBuild(device5, queue, buildDescription, &toReadable, &backToCommon))
	{
		Destroy();
		return false;
	}
	return true;
}

// ---- TopLevelAS ----------------------------------------------------------------------

bool TopLevelAS::Build(ID3D12Device5* device5, ID3D12CommandQueue* queue,
	const std::vector<TopLevelASInstance>& instances)
{
	Destroy();

	if (!device5 || !queue || instances.empty())
	{
		return false;
	}

	// ---- 1) instance descriptors, in an upload heap the GPU can read during the build ----
	// A D3D12_RAYTRACING_INSTANCE_DESC is 64 bytes.
	constexpr UINT64 kInstanceDescBytes = sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
	const UINT64 instanceTableBytes =
		(static_cast<UINT64>(instances.size()) * kInstanceDescBytes + 255u) & ~255u;
	m_instanceBuffer = CreateGpuBuffer(device5, instanceTableBytes,
		D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
		L"TLAS instances", D3D12_HEAP_TYPE_UPLOAD);
	if (!m_instanceBuffer)
	{
		return false;
	}

	D3D12_RAYTRACING_INSTANCE_DESC* mapped = nullptr;
	if (FAILED(m_instanceBuffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
	{
		return false;
	}

	ZeroMemory(mapped, static_cast<size_t>(instanceTableBytes));
	for (size_t i = 0; i < instances.size(); ++i)
	{
		const TopLevelASInstance& instance = instances[i];
		if (instance.blasAddress == 0)
		{
			continue;
		}

		D3D12_RAYTRACING_INSTANCE_DESC& desc = mapped[i];
		// D3D12 wants a 3x4 row-major matrix with the translation in the last column.
		// DirectXMath keeps it in the last row (row-vector convention), so transpose first.
		const DirectX::XMMATRIX world = DirectX::XMLoadFloat4x4(&instance.worldTransform);
		DirectX::XMFLOAT4X4 transposed;
		DirectX::XMStoreFloat4x4(&transposed, DirectX::XMMatrixTranspose(world));
		memcpy(desc.Transform, &transposed, sizeof(float) * 12);

		desc.InstanceID = instance.instanceID;
		desc.InstanceMask = instance.instanceMask;
		desc.InstanceContributionToHitGroupIndex = 0;
		desc.Flags = instance.flags;
		desc.AccelerationStructure = instance.blasAddress;
	}
	m_instanceBuffer->Unmap(0, nullptr);

	// ---- 2) prebuild info ----
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.NumDescs = static_cast<UINT>(instances.size());
	inputs.pGeometryDescs = nullptr;
	inputs.InstanceDescs = m_instanceBuffer->GetGPUVirtualAddress();
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuildInfo = {};
	device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuildInfo);
	if (prebuildInfo.ResultDataMaxSizeInBytes == 0)
	{
		printf("[RT] TLAS: prebuild info reported 0 bytes\n");
		return false;
	}

	// ---- 3) the acceleration structure itself plus its scratch space ----
	const D3D12_RESOURCE_FLAGS asFlags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

	D3D12ResourcePtr scratch = CreateGpuBuffer(device5,
		prebuildInfo.ScratchDataSizeInBytes, asFlags,
		D3D12_RESOURCE_STATE_COMMON, L"TLAS scratch");
	if (prebuildInfo.ScratchDataSizeInBytes > 0 && !scratch)
	{
		return false;
	}

	m_asBuffer = CreateGpuBuffer(device5, prebuildInfo.ResultDataMaxSizeInBytes, asFlags,
		D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"TLAS");
	if (!m_asBuffer)
	{
		return false;
	}

	m_gpuAddress = m_asBuffer->GetGPUVirtualAddress();
	m_sizeBytes = prebuildInfo.ResultDataMaxSizeInBytes;

	// ---- 4) submit the build ----
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDescription = {};
	buildDescription.DestAccelerationStructureData = m_gpuAddress;
	buildDescription.Inputs = inputs;
	buildDescription.SourceAccelerationStructureData = 0;
	buildDescription.ScratchAccelerationStructureData =
		scratch ? scratch->GetGPUVirtualAddress() : 0;

	if (!SubmitBuild(device5, queue, buildDescription))
	{
		Destroy();
		return false;
	}
	return true;
}

void TopLevelAS::Destroy()
{
	m_asBuffer.reset();
	m_instanceBuffer.reset();
	m_gpuAddress = 0;
	m_sizeBytes = 0;
}
