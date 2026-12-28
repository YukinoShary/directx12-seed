#include "RaytracingAOGI.h"
#include "SdkMeshModel.h"
#include "ToonMaterials.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include <d3dcompiler.h>

using Microsoft::WRL::ComPtr;

namespace
{
	const wchar_t* kRayGenName = L"RayGenAOGI";
	const wchar_t* kMissName = L"MissAOGI";
	const wchar_t* kClosestHitName = L"ClosestHitAOGI";
	const wchar_t* kAnyHitName = L"AnyHitAOGI";
	const wchar_t* kHitGroupName = L"HitGroupAOGI";

	const UINT kRecordStride = 64;
	const UINT kRecordCount = 3;
	const UINT kConstantBufferBytes = 512;
	const UINT kDenoiseConstantBufferBytes = 256;
	const UINT kMaxPayloadBytes = 128;
	const UINT kMaxAttributeBytes = 8;
	const UINT kGeometryBufferTableSize = kAOGIGeometryBufferTableCount;

	const DXGI_FORMAT kTargetFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
	// NDC z is very close to 1 for the scene's 0.01/1024 projection, where half floats
	// cannot represent the reprojection position accurately. Only the current raw depth
	// needs full precision; the history targets can remain 16-bit.
	const DXGI_FORMAT kRawDepthFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;

	// 4 short AO rays + 2 diffuse GI rays per frame, accumulated in a running average and
	// then spatially resolved. The accumulation count saturates instead of using a fixed
	// exponential weight, so a static view keeps converging to the Monte Carlo mean.
	// At the monitor's 240 Hz Present rate this is about one second of accumulation.
	const float kMaxHistoryFrames = 256.0f;
	const float kDepthTolerance = 0.02f;
	const float kSpatialSigma = 0.02f;
	const float kSpatialRadiusScale = 1.5f;
	const float kATrousSteps[] = {1.0f, 2.0f, 4.0f, 8.0f};
	const float kAORadius = 0.25f;
	const float kAOStrength = 1.0f;
	const float kGIStrength = 1.0f;
	const float kGIMaxDistance = 16.0f;

	bool ReadFileBytes(const std::wstring& path, std::vector<char>& bytes)
	{
		std::FILE* file = nullptr;
		if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || file == nullptr)
		{
			return false;
		}
		std::fseek(file, 0, SEEK_END);
		const long length = std::ftell(file);
		std::fseek(file, 0, SEEK_SET);
		bool ok = false;
		if (length > 0)
		{
			bytes.resize(static_cast<size_t>(length));
			ok = std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size();
		}
		std::fclose(file);
		return ok;
	}

	bool LightChanged(const AOGILightConstants& a, const AOGILightConstants& b)
	{
		const auto diff = [](const DirectX::XMFLOAT4& x, const DirectX::XMFLOAT4& y)
		{
			return std::fabs(x.x - y.x) + std::fabs(x.y - y.y) +
				std::fabs(x.z - y.z) + std::fabs(x.w - y.w);
		};
		// The spotlight drives the GI bounce term, so any meaningful edit invalidates the
		// accumulated GI. AO also re-accumulates, which is harmless for a few frames.
		return diff(a.position, b.position) > 1e-4f ||
			diff(a.target, b.target) > 1e-4f ||
			diff(a.color, b.color) > 1e-4f ||
			diff(a.params, b.params) > 1e-4f;
	}
}

// ---- lifetime ------------------------------------------------------------------------

void RaytracingAOGIPass::Release()
{
	mReady = false;

	mConstants.reset();
	mSbtBuffer.reset();
	mDenoiseConstants.reset();
	mRawColor.reset();
	mRawDepth.reset();
	mHistoryColor[0].reset();
	mHistoryColor[1].reset();
	mHistoryDepth[0].reset();
	mHistoryDepth[1].reset();
	mHistoryNormal[0].reset();
	mHistoryNormal[1].reset();
	mResolvedColor.reset();
	mResolvedBuffer.reset();
	mFirstHit.reset();
	mGeometryDataBuffer.reset();
	mMaterialDataBuffer.reset();
	mInstanceDataBuffer.reset();

	mRawColorState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mRawDepthState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryColorState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryColorState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryDepthState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryDepthState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryNormalState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryNormalState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedBufferState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mFirstHitState = D3D12_RESOURCE_STATE_COMMON;

	mHasPreviousFrame = false;
	mHistoryValid = false;
	mHistoryIndex = 0;
	mFrameIndex = 0;

	mHeap.Reset();
	mRtvHeap.Reset();
	mSpatialPipelineState.Reset();
	mTemporalPipelineState.Reset();
	mCopyPipelineState.Reset();
	mStateObjectProps.Reset();
	mStateObject.Reset();
	mDenoiseRootSignature.Reset();
	mCopyRootSignature.Reset();
	mRootSignature.Reset();

	mRayGenAddress = 0;
	mMissAddress = 0;
	mHitGroupAddress = 0;
	mGeometrySrvsReady = false;
	mWidth = 0;
	mHeight = 0;
}

bool RaytracingAOGIPass::Initialize(ID3D12Device5* device5, ID3D12Device* device,
	UINT width, UINT height, const std::string& contentRoot)
{
	if (!device5 || !device || width == 0 || height == 0)
	{
		return false;
	}

	if (mReady && width == mWidth && height == mHeight)
	{
		return true;
	}

	Release();

	if (!CreateTargets(device, width, height))
	{
		printf("[RT] AO/GI pass: could not create the ray targets\n");
		Release();
		return false;
	}
	if (!CreatePipelines(device5, device, contentRoot))
	{
		printf("[RT] AO/GI pass: could not create the ray tracing pipeline\n");
		Release();
		return false;
	}
	if (!CreateDenoisePipelines(device, contentRoot))
	{
		printf("[RT] AO/GI pass: could not create the denoise pipelines\n");
		Release();
		return false;
	}

	mWidth = width;
	mHeight = height;
	mReady = true;
	printf("[RT] AO/GI pass ready (%ux%u)\n", width, height);
	return true;
}

// ---- descriptors ----------------------------------------------------------------------

D3D12_CPU_DESCRIPTOR_HANDLE RaytracingAOGIPass::CpuDescriptor(DescriptorSlot slot) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle = mHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mDescriptorSize;
	return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE RaytracingAOGIPass::GpuDescriptor(DescriptorSlot slot) const
{
	D3D12_GPU_DESCRIPTOR_HANDLE handle = mHeap->GetGPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mDescriptorSize;
	return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE RaytracingAOGIPass::RenderTarget(RenderTargetSlot slot) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle = mRtvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mRtvDescriptorSize;
	return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE RaytracingAOGIPass::GetGeometrySrvCpuHandle(UINT index) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle = mHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(static_cast<UINT>(DescriptorSlot::Count) + index) *
		mDescriptorSize;
	return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE RaytracingAOGIPass::GetGeometrySrvGpuTable() const
{
	D3D12_GPU_DESCRIPTOR_HANDLE handle = mHeap->GetGPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(DescriptorSlot::Count) * mDescriptorSize;
	return handle;
}

void RaytracingAOGIPass::Transition(ID3D12GraphicsCommandList* commandList,
	ID3D12Resource* resource, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES after)
{
	if (resource == nullptr || state == after)
	{
		return;
	}

	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
	barrier.Transition.pResource = resource;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = state;
	barrier.Transition.StateAfter = after;
	commandList->ResourceBarrier(1, &barrier);
	state = after;
}

// ---- targets --------------------------------------------------------------------------

bool RaytracingAOGIPass::CreateTargets(ID3D12Device* device, UINT width, UINT height)
{
	D3D12_HEAP_PROPERTIES heapProperties = {};
	heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	const auto createTarget = [&](const wchar_t* name, DXGI_FORMAT format, bool allowUav,
		bool allowRenderTarget, D3D12ResourcePtr& out) -> bool
	{
		D3D12_RESOURCE_DESC description = {};
		description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		description.Width = width;
		description.Height = height;
		description.DepthOrArraySize = 1;
		description.MipLevels = 1;
		description.Format = format;
		description.SampleDesc.Count = 1;
		description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		description.Flags = D3D12_RESOURCE_FLAG_NONE;
		if (allowUav)
		{
			description.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		}
		if (allowRenderTarget)
		{
			description.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		}

		ID3D12Resource* resource = nullptr;
		if (FAILED(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
				&description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
				IID_PPV_ARGS(&resource))))
		{
			return false;
		}
		resource->SetName(name);
		out.reset(resource);
		return true;
	};

	if (!createTarget(L"RT AO/GI raw color", kTargetFormat, true, false, mRawColor) ||
		!createTarget(L"RT AO/GI raw depth", kRawDepthFormat, true, false, mRawDepth) ||
		!createTarget(L"RT AO/GI history color 0", kTargetFormat, false, true, mHistoryColor[0]) ||
		!createTarget(L"RT AO/GI history color 1", kTargetFormat, false, true, mHistoryColor[1]) ||
		!createTarget(L"RT AO/GI history depth 0", kTargetFormat, false, true, mHistoryDepth[0]) ||
		!createTarget(L"RT AO/GI history depth 1", kTargetFormat, false, true, mHistoryDepth[1]) ||
		!createTarget(L"RT AO/GI history normal 0", kTargetFormat, false, true, mHistoryNormal[0]) ||
		!createTarget(L"RT AO/GI history normal 1", kTargetFormat, false, true, mHistoryNormal[1]) ||
		!createTarget(L"RT AO/GI resolved color", kTargetFormat, false, true, mResolvedColor))
	{
		return false;
	}
	mResolvedBuffer = AccelerationStructure::CreateGpuBuffer(device,
		static_cast<UINT64>(width) * height * sizeof(DirectX::XMFLOAT4),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_COMMON, L"RT AO/GI resolved linear buffer");
	if (!mResolvedBuffer)
	{
		return false;
	}
	mFirstHit = AccelerationStructure::CreateGpuBuffer(device,
		static_cast<UINT64>(width) * height * sizeof(AOGIFirstHitSurface),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_COMMON, L"RT AO/GI shared main first hit");
	if (!mFirstHit)
	{
		return false;
	}

	mRawColorState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mRawDepthState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryColorState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryColorState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryDepthState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryDepthState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryNormalState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryNormalState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedBufferState = D3D12_RESOURCE_STATE_COMMON;
	mFirstHitState = D3D12_RESOURCE_STATE_COMMON;

	D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
	heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	// Own UAV/SRV slots first, then kAOGIGeometryBufferTableCount raw-buffer SRV slots.
	heapDesc.NumDescriptors = static_cast<UINT>(DescriptorSlot::Count) +
		kAOGIGeometryBufferTableCount;
	heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mHeap))))
	{
		return false;
	}

	D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
	rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	rtvHeapDesc.NumDescriptors = static_cast<UINT>(RenderTargetSlot::Count);
	rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
	if (FAILED(device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&mRtvHeap))))
	{
		return false;
	}

	mDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	mRtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

	D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
	uavDesc.Format = kTargetFormat;
	uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	device->CreateUnorderedAccessView(mRawColor.get(), nullptr, &uavDesc,
		CpuDescriptor(DescriptorSlot::RawColorUav));
	uavDesc.Format = kRawDepthFormat;
	device->CreateUnorderedAccessView(mRawDepth.get(), nullptr, &uavDesc,
		CpuDescriptor(DescriptorSlot::RawDepthUav));
	D3D12_UNORDERED_ACCESS_VIEW_DESC firstHitUavDesc = {};
	firstHitUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	firstHitUavDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	firstHitUavDesc.Buffer.NumElements = width * height;
	firstHitUavDesc.Buffer.StructureByteStride = sizeof(AOGIFirstHitSurface);
	device->CreateUnorderedAccessView(mFirstHit.get(), nullptr, &firstHitUavDesc,
		CpuDescriptor(DescriptorSlot::FirstHitUav));

	D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	srvDesc.Format = kTargetFormat;
	srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srvDesc.Texture2D.MipLevels = 1;

	device->CreateShaderResourceView(mRawColor.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::RawColorSrv));
	srvDesc.Format = kRawDepthFormat;
	device->CreateShaderResourceView(mRawDepth.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::RawDepthSrv));
	srvDesc.Format = kTargetFormat;
	device->CreateShaderResourceView(mHistoryColor[0].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryColorSrv0));
	device->CreateShaderResourceView(mHistoryColor[1].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryColorSrv1));
	device->CreateShaderResourceView(mHistoryDepth[0].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryDepthSrv0));
	device->CreateShaderResourceView(mHistoryDepth[1].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryDepthSrv1));
	device->CreateShaderResourceView(mHistoryNormal[0].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryNormalSrv0));
	device->CreateShaderResourceView(mHistoryNormal[1].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistoryNormalSrv1));
	device->CreateShaderResourceView(mResolvedColor.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::ResolvedSrv));

	// The spatial pass reads the primary-ray world normal from the shared first-hit buffer
	// to keep AO/GI from bleeding across geometric creases.
	D3D12_SHADER_RESOURCE_VIEW_DESC firstHitSrvDesc = {};
	firstHitSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
	firstHitSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	firstHitSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	firstHitSrvDesc.Buffer.FirstElement = 0;
	firstHitSrvDesc.Buffer.NumElements = width * height;
	firstHitSrvDesc.Buffer.StructureByteStride = sizeof(AOGIFirstHitSurface);
	firstHitSrvDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
	device->CreateShaderResourceView(mFirstHit.get(), &firstHitSrvDesc,
		CpuDescriptor(DescriptorSlot::FirstHitSrv));

	device->CreateRenderTargetView(mHistoryColor[0].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryColor0));
	device->CreateRenderTargetView(mHistoryColor[1].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryColor1));
	device->CreateRenderTargetView(mHistoryDepth[0].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryDepth0));
	device->CreateRenderTargetView(mHistoryDepth[1].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryDepth1));
	device->CreateRenderTargetView(mHistoryNormal[0].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryNormal0));
	device->CreateRenderTargetView(mHistoryNormal[1].get(), nullptr,
		RenderTarget(RenderTargetSlot::HistoryNormal1));
	device->CreateRenderTargetView(mResolvedColor.get(), nullptr,
		RenderTarget(RenderTargetSlot::Resolved));

	return true;
}

// ---- AO/GI scene tables ----------------------------------------------------------------

bool RaytracingAOGIPass::CreateAOGITables(ID3D12Device* device, const SdkMeshModel& model,
	const ToonMaterialSet& toonMaterials, UINT tlasInstanceCount, UINT modelInstanceId)
{
	mGeometrySrvsReady = false;
	mGeometryDataBuffer.reset();
	mMaterialDataBuffer.reset();
	mInstanceDataBuffer.reset();

	if (!mReady || !device || model.Get() == nullptr)
	{
		return false;
	}

	const DirectX::Model* dxModel = model.Get();
	const std::vector<SdkMeshModel::SubsetGeometry>& subsets = model.GetSubsetGeometries();
	if (subsets.empty() || subsets.size() * 2 > kAOGIGeometryBufferTableCount)
	{
		printf("[RT] AO/GI: model has %zu subsets; the geometry SRV table holds at most %u buffers\n",
			subsets.size(), kAOGIGeometryBufferTableCount);
		return false;
	}

	std::vector<AOGIGeometryData> geometryData(subsets.size());
	std::vector<AOGIMaterialData> materialData(subsets.size());
	for (size_t i = 0; i < subsets.size(); ++i)
	{
		const SdkMeshModel::SubsetGeometry& subset = subsets[i];
		if (subset.vertexStride != 32 ||
			(subset.indexFormat != DXGI_FORMAT_R16_UINT &&
			 subset.indexFormat != DXGI_FORMAT_R32_UINT))
		{
			printf("[RT] AO/GI: unsupported vertex/index layout at subset %zu (stride=%u, indexFormat=%d)\n",
				i, subset.vertexStride, static_cast<int>(subset.indexFormat));
			return false;
		}

		// The raw-buffer SRVs are created later, after the AO/GI pass has allocated the
		// single descriptor heap that also contains its own UAV/SRV slots.
		const UINT vertexSrvSlot = static_cast<UINT>(i * 2);
		const UINT indexSrvSlot = vertexSrvSlot + 1;

		const UINT indexSizeBytes =
			(subset.indexFormat == DXGI_FORMAT_R32_UINT) ? 4u : 2u;
		AOGIGeometryData& gd = geometryData[i];
		gd.vertexBufferIndex = vertexSrvSlot;
		gd.indexBufferIndex = indexSrvSlot;
		gd.vertexOffset = subset.vertexOffset;
		gd.indexOffset = subset.startIndex * indexSizeBytes;
		gd.vertexStride = subset.vertexStride;
		gd.indexFormat = (subset.indexFormat == DXGI_FORMAT_R32_UINT) ? 1u : 0u;
		gd.materialIndex = static_cast<UINT>(i);
		gd.flags = subset.isAlpha ? 1u : 0u;

		// Reuse the material values exactly as the forward model shader resolves them.
		DirectX::XMFLOAT4 color(1.0f, 1.0f, 1.0f, 1.0f);
		DirectX::XMFLOAT4 specular(0.0f, 0.0f, 0.0f, 0.0f);
		DirectX::XMFLOAT4 ambient(0.0f, 0.0f, 0.0f, 0.0f);
		DirectX::XMFLOAT4 emissive(0.0f, 0.0f, 0.0f, 0.0f);
		if (subset.materialId < dxModel->materials.size())
		{
			const auto& mat = dxModel->materials[subset.materialId];
			color = {mat.diffuseColor.x, mat.diffuseColor.y, mat.diffuseColor.z,
				mat.alphaValue};
			specular = {mat.specularColor.x, mat.specularColor.y, mat.specularColor.z,
				mat.specularPower};
			ambient = {mat.ambientColor.x, mat.ambientColor.y, mat.ambientColor.z,
				mat.alphaValue};
			emissive = {mat.emissiveColor.x, mat.emissiveColor.y, mat.emissiveColor.z,
				mat.alphaValue};
		}
		if (const ToonMaterial* toon = toonMaterials.FindBySubset(i))
		{
			ambient = {toon->ambient[0], toon->ambient[1], toon->ambient[2], ambient.w};
		}

		AOGIMaterialData& md = materialData[i];
		md.albedo = {color.x * ambient.x, color.y * ambient.y, color.z * ambient.z,
			color.w};
		md.ambient = ambient;
		md.specular = specular;
		md.emissive = emissive;
	}

	const auto createUploadBuffer = [&](const wchar_t* name, const void* data,
		UINT64 bytes, D3D12ResourcePtr& out) -> bool
	{
		out = AccelerationStructure::CreateGpuBuffer(device, bytes,
			D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, name,
			D3D12_HEAP_TYPE_UPLOAD);
		if (!out)
		{
			return false;
		}
		void* mapped = nullptr;
		const D3D12_RANGE readRange = {0, 0};
		if (FAILED(out->Map(0, &readRange, &mapped)) || !mapped)
		{
			return false;
		}
		std::memcpy(mapped, data, static_cast<size_t>(bytes));
		out->Unmap(0, nullptr);
		return true;
	};

	if (!createUploadBuffer(L"AO/GI geometry table", geometryData.data(),
			geometryData.size() * sizeof(AOGIGeometryData), mGeometryDataBuffer) ||
		!createUploadBuffer(L"AO/GI material table", materialData.data(),
			materialData.size() * sizeof(AOGIMaterialData), mMaterialDataBuffer))
	{
		printf("[RT] AO/GI: could not upload the geometry/material tables\n");
		return false;
	}

	const UINT instanceCount = (std::max)(1u, tlasInstanceCount);
	std::vector<AOGIInstanceData> instanceData(instanceCount);
	for (UINT id = 0; id < instanceCount; ++id)
	{
		if (id == modelInstanceId)
		{
			instanceData[id].geometryBase = 0;
			instanceData[id].flags = 0;
		}
		else
		{
			instanceData[id].geometryBase = 0xFFFFFFFFu;
			instanceData[id].flags = 1u;   // water / non-diffuse helper instance
		}
	}
	if (!createUploadBuffer(L"AO/GI instance table", instanceData.data(),
			instanceData.size() * sizeof(AOGIInstanceData), mInstanceDataBuffer))
	{
		printf("[RT] AO/GI: could not upload the instance table\n");
		return false;
	}

	printf("[RT] AO/GI tables ready: %zu geometries/materials, %u instance(s)\n",
		subsets.size(), tlasInstanceCount);
	return true;
}

bool RaytracingAOGIPass::CreateAOGIGeometrySrvs(ID3D12Device* device, const SdkMeshModel& model)
{
	mGeometrySrvsReady = false;
	if (!mReady || !device || !mHeap || !mGeometryDataBuffer)
	{
		return false;
	}

	const std::vector<SdkMeshModel::SubsetGeometry>& subsets = model.GetSubsetGeometries();
	if (subsets.empty() || subsets.size() * 2 > kAOGIGeometryBufferTableCount)
	{
		return false;
	}

	const auto createRawBufferSrv = [&](ID3D12Resource* resource, UINT slot) -> bool
	{
		if (resource == nullptr)
		{
			return false;
		}
		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = static_cast<UINT>(resource->GetDesc().Width / 4u);
		srvDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
		device->CreateShaderResourceView(resource, &srvDesc, GetGeometrySrvCpuHandle(slot));
		return true;
	};

	for (size_t i = 0; i < subsets.size(); ++i)
	{
		const SdkMeshModel::SubsetGeometry& subset = subsets[i];
		if (!createRawBufferSrv(subset.vertexBuffer, static_cast<UINT>(i * 2)) ||
			!createRawBufferSrv(subset.indexBuffer, static_cast<UINT>(i * 2 + 1)))
		{
			printf("[RT] AO/GI: subset %zu has no usable vertex/index buffer\n", i);
			return false;
		}
	}

	// The root table covers all 64 slots. Point every unused slot at the first vertex
	// buffer so no uninitialized descriptor sits inside the bound range.
	ID3D12Resource* filler = subsets[0].vertexBuffer;
	for (UINT slot = static_cast<UINT>(subsets.size() * 2);
		 slot < kAOGIGeometryBufferTableCount; ++slot)
	{
		if (!createRawBufferSrv(filler, slot))
		{
			return false;
		}
	}
	mGeometrySrvsReady = true;
	return true;
}

// ---- ray tracing pipeline -------------------------------------------------------------

bool RaytracingAOGIPass::CreatePipelines(ID3D12Device5* device5, ID3D12Device* device,
	const std::string& contentRoot)
{
	const std::wstring dxilPath = std::wstring(contentRoot.begin(), contentRoot.end())
		+ L"\\shaders\\rt_ao_gi.dxil";
	std::vector<char> dxilBytes;
	if (!ReadFileBytes(dxilPath, dxilBytes))
	{
		printf("[RT] AO/GI pass: could not read shaders\\rt_ao_gi.dxil\n");
		return false;
	}

	// global root signature: CBV b0, root SRVs t0..t4, geometry SRV table t5 (64),
	// raw output UAV table u0 (rawColor, rawDepth, shared first-hit).
	{
		D3D12_ROOT_PARAMETER1 parameters[8] = {};

		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[0].Descriptor.ShaderRegister = 0;

		for (UINT i = 1; i <= 5; ++i)
		{
			parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
			parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			parameters[i].Descriptor.ShaderRegister = i - 1;
			parameters[i].Descriptor.RegisterSpace = 0;
			parameters[i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
		}

		D3D12_DESCRIPTOR_RANGE1 geometryRange = {};
		geometryRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		geometryRange.NumDescriptors = kGeometryBufferTableSize;
		geometryRange.BaseShaderRegister = 5;
		geometryRange.RegisterSpace = 0;
		geometryRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
		geometryRange.OffsetInDescriptorsFromTableStart = 0;

		parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[6].DescriptorTable.NumDescriptorRanges = 1;
		parameters[6].DescriptorTable.pDescriptorRanges = &geometryRange;

		D3D12_DESCRIPTOR_RANGE1 uavRange = {};
		uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		uavRange.NumDescriptors = 3;
		uavRange.BaseShaderRegister = 0;
		uavRange.RegisterSpace = 0;
		uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
		uavRange.OffsetInDescriptorsFromTableStart = 0;

		parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[7].DescriptorTable.NumDescriptorRanges = 1;
		parameters[7].DescriptorTable.pDescriptorRanges = &uavRange;

		D3D12_ROOT_SIGNATURE_DESC1 signatureDesc = {};
		signatureDesc.NumParameters = _countof(parameters);
		signatureDesc.pParameters = parameters;
		signatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

		D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned = {};
		versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		versioned.Desc_1_1 = signatureDesc;

		ComPtr<ID3DBlob> blob;
		ComPtr<ID3DBlob> error;
		if (FAILED(D3D12SerializeVersionedRootSignature(&versioned, blob.GetAddressOf(),
				error.ReleaseAndGetAddressOf())))
		{
			printf("[RT] AO/GI pass: root signature serialisation failed\n");
			return false;
		}
		if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
				IID_PPV_ARGS(&mRootSignature))))
		{
			printf("[RT] AO/GI pass: could not create the ray root signature\n");
			return false;
		}
	}

	D3D12_EXPORT_DESC exports[4] = {};
	exports[0].Name = kRayGenName;
	exports[1].Name = kMissName;
	exports[2].Name = kClosestHitName;
	exports[3].Name = kAnyHitName;

	D3D12_DXIL_LIBRARY_DESC libraryDesc = {};
	libraryDesc.DXILLibrary.pShaderBytecode = dxilBytes.data();
	libraryDesc.DXILLibrary.BytecodeLength = dxilBytes.size();
	libraryDesc.NumExports = 4;
	libraryDesc.pExports = exports;

	D3D12_HIT_GROUP_DESC hitGroupDesc = {};
	hitGroupDesc.HitGroupExport = kHitGroupName;
	hitGroupDesc.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
	hitGroupDesc.ClosestHitShaderImport = kClosestHitName;
	hitGroupDesc.AnyHitShaderImport = kAnyHitName;

	D3D12_RAYTRACING_SHADER_CONFIG shaderConfig = {};
	shaderConfig.MaxPayloadSizeInBytes = kMaxPayloadBytes;
	shaderConfig.MaxAttributeSizeInBytes = kMaxAttributeBytes;

	D3D12_RAYTRACING_PIPELINE_CONFIG pipelineConfig = {};
	pipelineConfig.MaxTraceRecursionDepth = 1;

	D3D12_GLOBAL_ROOT_SIGNATURE globalRootSignature = {};
	globalRootSignature.pGlobalRootSignature = mRootSignature.Get();

	const wchar_t* shaderConfigExports[] = { kRayGenName, kMissName, kHitGroupName };

	D3D12_STATE_SUBOBJECT subobjects[6] = {};
	subobjects[0].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
	subobjects[0].pDesc = &libraryDesc;
	subobjects[1].Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
	subobjects[1].pDesc = &hitGroupDesc;
	subobjects[2].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
	subobjects[2].pDesc = &shaderConfig;
	subobjects[3].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
	subobjects[3].pDesc = &pipelineConfig;
	subobjects[4].Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
	subobjects[4].pDesc = &globalRootSignature;

	D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION association = {};
	association.pSubobjectToAssociate = &subobjects[2];
	association.NumExports = 3;
	association.pExports = shaderConfigExports;

	subobjects[5].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
	subobjects[5].pDesc = &association;

	D3D12_STATE_OBJECT_DESC stateObjectDesc = {};
	stateObjectDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
	stateObjectDesc.NumSubobjects = _countof(subobjects);
	stateObjectDesc.pSubobjects = subobjects;

	if (FAILED(device5->CreateStateObject(&stateObjectDesc, IID_PPV_ARGS(&mStateObject))))
	{
		printf("[RT] AO/GI pass: could not create the state object\n");
		return false;
	}
	if (FAILED(mStateObject->QueryInterface(IID_PPV_ARGS(&mStateObjectProps))))
	{
		return false;
	}

	mSbtBuffer = AccelerationStructure::CreateGpuBuffer(device,
		(kRecordStride * kRecordCount) + kRecordStride, D3D12_RESOURCE_FLAG_NONE,
		D3D12_RESOURCE_STATE_GENERIC_READ, L"RT AO/GI SBT", D3D12_HEAP_TYPE_UPLOAD);
	if (!mSbtBuffer)
	{
		return false;
	}

	const void* identifiers[kRecordCount] = {
		mStateObjectProps->GetShaderIdentifier(kRayGenName),
		mStateObjectProps->GetShaderIdentifier(kMissName),
		mStateObjectProps->GetShaderIdentifier(kHitGroupName)};

	UINT8* mapped = nullptr;
	if (FAILED(mSbtBuffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
	{
		return false;
	}
	for (UINT i = 0; i < kRecordCount; ++i)
	{
		if (!identifiers[i])
		{
			printf("[RT] AO/GI pass: missing shader identifier %u\n", i);
			mSbtBuffer->Unmap(0, nullptr);
			return false;
		}
		std::memcpy(mapped + i * kRecordStride, identifiers[i],
			D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
	}
	mSbtBuffer->Unmap(0, nullptr);

	const D3D12_GPU_VIRTUAL_ADDRESS base = mSbtBuffer->GetGPUVirtualAddress();
	mRayGenAddress = base;
	mMissAddress = base + kRecordStride;
	mHitGroupAddress = base + 2 * kRecordStride;

	mConstants = AccelerationStructure::CreateGpuBuffer(device, kConstantBufferBytes,
		D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
		L"RT AO/GI constants", D3D12_HEAP_TYPE_UPLOAD);
	mDenoiseConstants = AccelerationStructure::CreateGpuBuffer(device,
		kDenoiseConstantBufferBytes, D3D12_RESOURCE_FLAG_NONE,
		D3D12_RESOURCE_STATE_GENERIC_READ, L"RT AO/GI denoise constants",
		D3D12_HEAP_TYPE_UPLOAD);
	if (!mConstants || !mDenoiseConstants)
	{
		return false;
	}

	return true;
}

// ---- denoise pipelines ----------------------------------------------------------------

bool RaytracingAOGIPass::CreateDenoisePipelines(ID3D12Device* device, const std::string& contentRoot)
{
	{
		// Root signature: six one-descriptor SRV tables (t0..t5), a root CBV b0, one
		// per-pass root constant (b1, the AO/GI spatial step size), and one static point
		// sampler (temporal reprojection uses Load).
		D3D12_DESCRIPTOR_RANGE1 ranges[6] = {};
		for (UINT i = 0; i < 6; ++i)
		{
			ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			ranges[i].NumDescriptors = 1;
			ranges[i].BaseShaderRegister = i;
			ranges[i].RegisterSpace = 0;
			ranges[i].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
			ranges[i].OffsetInDescriptorsFromTableStart = 0;
		}

		D3D12_ROOT_PARAMETER1 parameters[8] = {};

		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		parameters[0].Descriptor.ShaderRegister = 0;
		parameters[0].Descriptor.RegisterSpace = 0;
		parameters[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		for (UINT i = 0; i < 6; ++i)
		{
			parameters[i + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			parameters[i + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
			parameters[i + 1].DescriptorTable.NumDescriptorRanges = 1;
			parameters[i + 1].DescriptorTable.pDescriptorRanges = &ranges[i];
		}

		parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		parameters[7].Constants.ShaderRegister = 1;
		parameters[7].Constants.RegisterSpace = 0;
		parameters[7].Constants.Num32BitValues = 1;

		D3D12_STATIC_SAMPLER_DESC sampler = {};
		sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
		sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
		sampler.MinLOD = 0.0f;
		sampler.MaxLOD = D3D12_FLOAT32_MAX;
		sampler.ShaderRegister = 0;
		sampler.RegisterSpace = 0;
		sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

		D3D12_ROOT_SIGNATURE_DESC1 signatureDesc = {};
		signatureDesc.NumParameters = _countof(parameters);
		signatureDesc.pParameters = parameters;
		signatureDesc.NumStaticSamplers = 1;
		signatureDesc.pStaticSamplers = &sampler;
		signatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

		D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned = {};
		versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		versioned.Desc_1_1 = signatureDesc;

		ComPtr<ID3DBlob> blob;
		ComPtr<ID3DBlob> error;
		if (FAILED(D3D12SerializeVersionedRootSignature(&versioned, blob.GetAddressOf(),
				error.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
				IID_PPV_ARGS(&mDenoiseRootSignature))))
		{
			printf("[RT] AO/GI pass: could not create the denoise root signature\n");
			return false;
		}
	}

	const std::wstring root(contentRoot.begin(), contentRoot.end());
	const std::wstring vertexPath = root + L"\\shaders\\fullscreen.vert.hlsl";
	const std::wstring temporalPath = root + L"\\shaders\\rt_gi_temporal.frag.hlsl";
	const std::wstring spatialPath = root + L"\\shaders\\rt_gi_spatial.frag.hlsl";
	const std::wstring copyPath = root + L"\\shaders\\rt_gi_copy.comp.hlsl";

#if defined(_DEBUG)
	const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	const UINT compileFlags = 0;
#endif

	ComPtr<ID3DBlob> vertexBlob;
	ComPtr<ID3DBlob> temporalBlob;
	ComPtr<ID3DBlob> spatialBlob;
	ComPtr<ID3DBlob> copyBlob;
	ComPtr<ID3DBlob> ignored;
	if (FAILED(D3DCompileFromFile(vertexPath.c_str(), nullptr, nullptr, "main", "vs_5_0",
			compileFlags, 0, vertexBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(temporalPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
			compileFlags, 0, temporalBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(spatialPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
			compileFlags, 0, spatialBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(copyPath.c_str(), nullptr, nullptr, "main", "cs_5_0",
			compileFlags, 0, copyBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())))
	{
		printf("[RT] AO/GI pass: could not compile the denoise shaders\n");
		return false;
	}

	const auto createPipeline = [&](ID3DBlob* pixelBlob, bool twoTargets,
		ID3D12PipelineState** out) -> bool
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
		description.pRootSignature = mDenoiseRootSignature.Get();
		description.VS = { vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize() };
		description.PS = { pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize() };
		description.BlendState = {};
		description.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

		description.RasterizerState = {};
		description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		description.RasterizerState.DepthClipEnable = TRUE;

		description.DepthStencilState.DepthEnable = FALSE;
		description.DepthStencilState.StencilEnable = FALSE;

		description.SampleMask = UINT_MAX;
		description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		description.NumRenderTargets = twoTargets ? 2 : 1;
		description.RTVFormats[0] = kTargetFormat;
		if (twoTargets)
		{
			description.BlendState.RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
			description.RTVFormats[1] = kTargetFormat;
		}
		description.SampleDesc.Count = 1;

		return SUCCEEDED(device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(out)));
	};

	if (!createPipeline(temporalBlob.Get(), true, mTemporalPipelineState.GetAddressOf()) ||
		!createPipeline(spatialBlob.Get(), true, mSpatialPipelineState.GetAddressOf()))
	{
		printf("[RT] AO/GI pass: could not create the denoise pipeline states\n");
		return false;
	}

	// Linearization copy pass: resolved color texture -> StructuredBuffer for the model
	// shader's root SRV at t4.
	{
		D3D12_DESCRIPTOR_RANGE1 srvRange = {};
		srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		srvRange.NumDescriptors = 1;
		srvRange.BaseShaderRegister = 0;
		srvRange.RegisterSpace = 0;
		srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
		srvRange.OffsetInDescriptorsFromTableStart = 0;

		D3D12_ROOT_PARAMETER1 parameters[2] = {};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[0].DescriptorTable.NumDescriptorRanges = 1;
		parameters[0].DescriptorTable.pDescriptorRanges = &srvRange;

		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[1].Descriptor.ShaderRegister = 0;
		parameters[1].Descriptor.RegisterSpace = 0;
		parameters[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		D3D12_ROOT_SIGNATURE_DESC1 signatureDesc = {};
		signatureDesc.NumParameters = _countof(parameters);
		signatureDesc.pParameters = parameters;
		signatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

		D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned = {};
		versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		versioned.Desc_1_1 = signatureDesc;

		ComPtr<ID3DBlob> signatureBlob;
		ComPtr<ID3DBlob> errorBlob;
		if (FAILED(D3D12SerializeVersionedRootSignature(&versioned,
				signatureBlob.GetAddressOf(), errorBlob.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateRootSignature(0, signatureBlob->GetBufferPointer(),
				signatureBlob->GetBufferSize(), IID_PPV_ARGS(&mCopyRootSignature))))
		{
			printf("[RT] AO/GI pass: could not create the copy root signature\n");
			return false;
		}

		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc = {};
		psoDesc.pRootSignature = mCopyRootSignature.Get();
		psoDesc.CS = {copyBlob->GetBufferPointer(), copyBlob->GetBufferSize()};
		if (FAILED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mCopyPipelineState))))
		{
			printf("[RT] AO/GI pass: could not create the copy compute pipeline\n");
			return false;
		}
	}

	return true;
}

// ---- per frame ------------------------------------------------------------------------

void RaytracingAOGIPass::SetCamera(const DirectX::XMFLOAT3& eye,
	const DirectX::XMFLOAT4X4& viewProjection, float tanHalfFovX, float tanHalfFovY)
{
	mPendingConstants.camera.position = { eye.x, eye.y, eye.z, 1.0f };

	const DirectX::XMMATRIX vp = DirectX::XMLoadFloat4x4(&viewProjection);
	DirectX::XMFLOAT4X4 inverse;
	DirectX::XMStoreFloat4x4(&inverse, DirectX::XMMatrixInverse(nullptr, vp));
	mPendingConstants.camera.invViewProj = inverse;
	mPendingConstants.camera.viewProj = viewProjection;
	mPendingConstants.camera.params = { tanHalfFovX, tanHalfFovY, 0.0f, 0.0f };
}

void RaytracingAOGIPass::SetLight(const SpotLightConfig::Output& light)
{
	mPendingConstants.light.position = light.position;
	mPendingConstants.light.target = light.target;
	mPendingConstants.light.color = light.color;
	mPendingConstants.light.params = light.params;
	mPendingConstants.light.shadow = light.shadow;
}

void RaytracingAOGIPass::Dispatch(ID3D12GraphicsCommandList4* commandList,
	D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, D3D12_GPU_VIRTUAL_ADDRESS alphaMaskAddress)
{
	if (!mReady || !commandList || tlasAddress == 0 ||
		alphaMaskAddress == 0 || !HasSceneData())
	{
		return;
	}

	const bool lightChanged = LightChanged(mPendingConstants.light, mPrevLight);
	// Camera motion is validated per pixel by the temporal reprojection. AO is independent
	// of the light, so a light edit only invalidates GI history and keeps accumulating AO.
	const bool historyUsable = mHistoryValid && mHasPreviousFrame;
	const bool giHistoryUsable = historyUsable && !lightChanged;

	mPendingConstants.aoParams = { kAORadius, kAOStrength,
		static_cast<float>(mFrameIndex & 0xFFFFFu), 0.0f };
	mPendingConstants.giParams = { kGIStrength, kGIMaxDistance, 0.0f, 0.0f };
	// Primary, AO and GI rays all include the model (bit 0) and the water plane (bit 1),
	// matching the main shadow primary mask so the shared first-hit buffer is also valid
	// for water pixels. Water has no material table entry; its GI bounce uses the water
	// body colour constant in rt_ao_gi.hlsl.
	mPendingConstants.instanceMasks = { 0x3u, 0x3u, 0x3u, 0x0u };

	mPendingDenoise.prevViewProj = mPrevViewProj;
	mPendingDenoise.invViewProj = mPendingConstants.camera.invViewProj;
	mPendingDenoise.prevEye = { mPrevCameraPosition.x, mPrevCameraPosition.y,
		mPrevCameraPosition.z, 1.0f };
	mPendingDenoise.params = { kMaxHistoryFrames, kDepthTolerance, 0.0f, 0.0f };
	mPendingDenoise.params2 = { historyUsable ? 1.0f : 0.0f, kSpatialSigma,
		giHistoryUsable ? 1.0f : 0.0f,
		kSpatialRadiusScale };

	// 1) Upload constants.
	const D3D12_RANGE writtenConstants = { 0, sizeof(AOGIConstants) };
	if (mConstants)
	{
		void* mapped = nullptr;
		if (SUCCEEDED(mConstants->Map(0, &writtenConstants, &mapped)) && mapped)
		{
			std::memcpy(mapped, &mPendingConstants, sizeof(AOGIConstants));
			const D3D12_RANGE none = { 0, 0 };
			mConstants->Unmap(0, &none);
		}
	}
	if (mDenoiseConstants)
	{
		const D3D12_RANGE writtenDenoise = { 0, sizeof(DenoiseConstants) };
		void* mapped = nullptr;
		if (SUCCEEDED(mDenoiseConstants->Map(0, &writtenDenoise, &mapped)) && mapped)
		{
			std::memcpy(mapped, &mPendingDenoise, sizeof(DenoiseConstants));
			const D3D12_RANGE none = { 0, 0 };
			mDenoiseConstants->Unmap(0, &none);
		}
	}

	// 2) Ray dispatch: primary + AO/GI rays -> rawColor / rawDepth.
	Transition(commandList, mRawColor.get(), mRawColorState,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	Transition(commandList, mRawDepth.get(), mRawDepthState,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	Transition(commandList, mFirstHit.get(), mFirstHitState,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	{
		ID3D12DescriptorHeap* heaps[] = { mHeap.Get() };
		commandList->SetDescriptorHeaps(_countof(heaps), heaps);
	}
	commandList->SetComputeRootSignature(mRootSignature.Get());
	commandList->SetComputeRootConstantBufferView(0, mConstants->GetGPUVirtualAddress());
	commandList->SetComputeRootShaderResourceView(1, tlasAddress);
	commandList->SetComputeRootShaderResourceView(2, alphaMaskAddress);
	commandList->SetComputeRootShaderResourceView(3,
		mGeometryDataBuffer->GetGPUVirtualAddress());
	commandList->SetComputeRootShaderResourceView(4,
		mMaterialDataBuffer->GetGPUVirtualAddress());
	commandList->SetComputeRootShaderResourceView(5,
		mInstanceDataBuffer->GetGPUVirtualAddress());
	commandList->SetComputeRootDescriptorTable(6, GetGeometrySrvGpuTable());
	commandList->SetComputeRootDescriptorTable(7, GpuDescriptor(DescriptorSlot::RawColorUav));

	commandList->SetPipelineState1(mStateObject.Get());

	D3D12_DISPATCH_RAYS_DESC dispatch = {};
	dispatch.RayGenerationShaderRecord.StartAddress = mRayGenAddress;
	dispatch.RayGenerationShaderRecord.SizeInBytes = kRecordStride;

	dispatch.MissShaderTable.StartAddress = mMissAddress;
	dispatch.MissShaderTable.SizeInBytes = kRecordStride;
	dispatch.MissShaderTable.StrideInBytes = kRecordStride;

	dispatch.HitGroupTable.StartAddress = mHitGroupAddress;
	dispatch.HitGroupTable.SizeInBytes = kRecordStride;
	dispatch.HitGroupTable.StrideInBytes = kRecordStride;

	dispatch.Width = mWidth;
	dispatch.Height = mHeight;
	dispatch.Depth = 1;
	commandList->DispatchRays(&dispatch);

	// 3) Temporal accumulation: rawColor/rawDepth + previous history -> new history.
	Transition(commandList, mRawColor.get(), mRawColorState,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	Transition(commandList, mRawDepth.get(), mRawDepthState,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	// The spatial pass consumes the first-hit normals in the pixel shader, then the main
	// shadow pass consumes the same buffer as a root SRV in its ray-generation shader.
	Transition(commandList, mFirstHit.get(), mFirstHitState,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	const UINT readIndex = mHistoryIndex;
	const UINT writeIndex = mHistoryIndex ^ 1u;

	Transition(commandList, mHistoryColor[writeIndex].get(),
		mHistoryColorState[writeIndex], D3D12_RESOURCE_STATE_RENDER_TARGET);
	Transition(commandList, mHistoryDepth[writeIndex].get(),
		mHistoryDepthState[writeIndex], D3D12_RESOURCE_STATE_RENDER_TARGET);

	D3D12_VIEWPORT viewport = {};
	viewport.Width = static_cast<float>(mWidth);
	viewport.Height = static_cast<float>(mHeight);
	viewport.MaxDepth = 1.0f;

	D3D12_RECT scissor = {};
	scissor.right = static_cast<LONG>(mWidth);
	scissor.bottom = static_cast<LONG>(mHeight);

	commandList->RSSetViewports(1, &viewport);
	commandList->RSSetScissorRects(1, &scissor);
	commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	{
		ID3D12DescriptorHeap* heaps[] = { mHeap.Get() };
		commandList->SetDescriptorHeaps(_countof(heaps), heaps);
	}
	commandList->SetGraphicsRootSignature(mDenoiseRootSignature.Get());
	commandList->SetGraphicsRootConstantBufferView(0, mDenoiseConstants->GetGPUVirtualAddress());
	commandList->SetGraphicsRootDescriptorTable(1, GpuDescriptor(DescriptorSlot::RawColorSrv));
	commandList->SetGraphicsRootDescriptorTable(2, GpuDescriptor(DescriptorSlot::RawDepthSrv));
	commandList->SetGraphicsRootDescriptorTable(3,
		GpuDescriptor(readIndex == 0u ? DescriptorSlot::HistoryColorSrv0 : DescriptorSlot::HistoryColorSrv1));
	commandList->SetGraphicsRootDescriptorTable(4,
		GpuDescriptor(readIndex == 0u ? DescriptorSlot::HistoryDepthSrv0 : DescriptorSlot::HistoryDepthSrv1));
	commandList->SetGraphicsRootDescriptorTable(5,
		GpuDescriptor(readIndex == 0u ? DescriptorSlot::HistoryNormalSrv0 : DescriptorSlot::HistoryNormalSrv1));
	commandList->SetGraphicsRootDescriptorTable(6,
		GpuDescriptor(DescriptorSlot::FirstHitSrv));

	{
		D3D12_CPU_DESCRIPTOR_HANDLE targets[2] = {
			RenderTarget(writeIndex == 0u ? RenderTargetSlot::HistoryColor0 : RenderTargetSlot::HistoryColor1),
			RenderTarget(writeIndex == 0u ? RenderTargetSlot::HistoryDepth0 : RenderTargetSlot::HistoryDepth1)};
		commandList->OMSetRenderTargets(2, targets, FALSE, nullptr);
	}
	commandList->SetPipelineState(mTemporalPipelineState.Get());
	commandList->DrawInstanced(3, 1, 0, 0);

	// 4) Spatial resolve: temporal history -> resolved color through four a-trous passes.
	//    Pass 0 uses the original 5x5 footprint; later passes widen the step only for
	//    pixels whose AO/GI history has not matured yet. The old history buffer is free
	//    after the temporal resolve and serves as the ping-pong scratch target, so no
	//    additional full-resolution texture is required.
	Transition(commandList, mHistoryColor[writeIndex].get(),
		mHistoryColorState[writeIndex], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	Transition(commandList, mHistoryDepth[writeIndex].get(),
		mHistoryDepthState[writeIndex], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	commandList->SetGraphicsRootSignature(mDenoiseRootSignature.Get());
	commandList->SetGraphicsRootConstantBufferView(0, mDenoiseConstants->GetGPUVirtualAddress());
	commandList->SetGraphicsRootDescriptorTable(2,
		GpuDescriptor(writeIndex == 0u ? DescriptorSlot::HistoryDepthSrv0 : DescriptorSlot::HistoryDepthSrv1));
	// t2 supplies the primary-ray normals. t3 supplies the 32-bit current raw depth used to
	// reconstruct world positions for the plane-distance weight.
	commandList->SetGraphicsRootDescriptorTable(3,
		GpuDescriptor(DescriptorSlot::FirstHitSrv));
	commandList->SetGraphicsRootDescriptorTable(4, GpuDescriptor(DescriptorSlot::RawDepthSrv));
	commandList->SetGraphicsRootDescriptorTable(5,
		GpuDescriptor(readIndex == 0u ? DescriptorSlot::HistoryNormalSrv0 : DescriptorSlot::HistoryNormalSrv1));
	commandList->SetGraphicsRootDescriptorTable(6, GpuDescriptor(DescriptorSlot::FirstHitSrv));
	commandList->SetPipelineState(mSpatialPipelineState.Get());

	Transition(commandList, mHistoryNormal[writeIndex].get(),
		mHistoryNormalState[writeIndex], D3D12_RESOURCE_STATE_RENDER_TARGET);

	const DescriptorSlot colorSlots[] = {
		writeIndex == 0u ? DescriptorSlot::HistoryColorSrv0 : DescriptorSlot::HistoryColorSrv1,
		readIndex == 0u ? DescriptorSlot::HistoryColorSrv0 : DescriptorSlot::HistoryColorSrv1,
		DescriptorSlot::ResolvedSrv,
		readIndex == 0u ? DescriptorSlot::HistoryColorSrv0 : DescriptorSlot::HistoryColorSrv1,
	};
	constexpr UINT kATrousPassCount = _countof(kATrousSteps);
	for (UINT pass = 0u; pass < kATrousPassCount; ++pass)
	{
		const bool outputToScratch = (pass & 1u) == 0u;
		if (outputToScratch)
		{
			Transition(commandList, mHistoryColor[readIndex].get(),
				mHistoryColorState[readIndex], D3D12_RESOURCE_STATE_RENDER_TARGET);
			D3D12_CPU_DESCRIPTOR_HANDLE scratchRtv = RenderTarget(
				readIndex == 0u ? RenderTargetSlot::HistoryColor0 : RenderTargetSlot::HistoryColor1);
			D3D12_CPU_DESCRIPTOR_HANDLE targets[2] = {scratchRtv,
				RenderTarget(writeIndex == 0u ? RenderTargetSlot::HistoryNormal0 :
					RenderTargetSlot::HistoryNormal1)};
			commandList->OMSetRenderTargets(2, targets, FALSE, nullptr);
		}
		else
		{
			Transition(commandList, mResolvedColor.get(), mResolvedState,
				D3D12_RESOURCE_STATE_RENDER_TARGET);
			D3D12_CPU_DESCRIPTOR_HANDLE resolvedRtv = RenderTarget(RenderTargetSlot::Resolved);
			D3D12_CPU_DESCRIPTOR_HANDLE targets[2] = {resolvedRtv,
				RenderTarget(writeIndex == 0u ? RenderTargetSlot::HistoryNormal0 :
					RenderTargetSlot::HistoryNormal1)};
			commandList->OMSetRenderTargets(2, targets, FALSE, nullptr);
		}

		commandList->SetGraphicsRootDescriptorTable(1, GpuDescriptor(colorSlots[pass]));
		UINT stepBits = 0u;
		std::memcpy(&stepBits, &kATrousSteps[pass], sizeof(stepBits));
		commandList->SetGraphicsRoot32BitConstant(7, stepBits, 0);
		commandList->DrawInstanced(3, 1, 0, 0);

		if (outputToScratch)
		{
			Transition(commandList, mHistoryColor[readIndex].get(),
				mHistoryColorState[readIndex], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		}
		else if (pass + 1u < kATrousPassCount)
		{
			Transition(commandList, mResolvedColor.get(), mResolvedState,
				D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		}
	}

	Transition(commandList, mHistoryNormal[writeIndex].get(),
		mHistoryNormalState[writeIndex], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	// The main-view shadow raygen reads first-hit as a root SRV after this pass.
	Transition(commandList, mFirstHit.get(), mFirstHitState,
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	Transition(commandList, mResolvedColor.get(), mResolvedState,
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	// 5) Copy the resolved texture to a linear StructuredBuffer. The forward model shader
	// reads this buffer via a root SRV; D3D12 permits only one CBV/SRV/UAV heap at a time,
	// so inserting the AO/GI texture into the model's texture heap is not an option.
	Transition(commandList, mResolvedBuffer.get(), mResolvedBufferState,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	commandList->SetComputeRootSignature(mCopyRootSignature.Get());
	commandList->SetComputeRootDescriptorTable(0, GpuDescriptor(DescriptorSlot::ResolvedSrv));
	commandList->SetComputeRootUnorderedAccessView(1, mResolvedBuffer->GetGPUVirtualAddress());
	commandList->SetPipelineState(mCopyPipelineState.Get());
	commandList->Dispatch((mWidth + 7u) / 8u, (mHeight + 7u) / 8u, 1);
	Transition(commandList, mResolvedBuffer.get(), mResolvedBufferState,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	// 6) Book-keeping for next frame's temporal reprojection.
	mHistoryIndex = writeIndex;
	mHistoryValid = true;
	mHasPreviousFrame = true;
	mPrevViewProj = mPendingConstants.camera.viewProj;
	mPrevCameraPosition = { mPendingConstants.camera.position.x,
		mPendingConstants.camera.position.y, mPendingConstants.camera.position.z };
	mPrevLight = mPendingConstants.light;
	mFrameIndex += 1u;
}
