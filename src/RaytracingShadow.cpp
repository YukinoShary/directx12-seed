#include "RaytracingShadow.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include <d3dcompiler.h>

using Microsoft::WRL::ComPtr;

namespace
{
	const wchar_t* kRayGenName = L"RayGenShadow";
	const wchar_t* kMissName = L"MissShadow";
	const wchar_t* kClosestHitName = L"ClosestHitShadow";
	const wchar_t* kAnyHitName = L"AnyHitShadow";
	const wchar_t* kHitGroupName = L"HitGroupShadow";

	// Shader records must be 32-byte aligned; 64 keeps every table start aligned too.
	const UINT kRecordStride = 64;
	const UINT kRecordCount = 3;

	// 256 bytes is the minimum granularity for a constant buffer.
	const UINT kConstantBufferBytes = 256;

	// Fixed capacity of the per-instance alpha-mask table (indexed by InstanceID).
	const UINT kMaxShadowInstances = 256;

	const DXGI_FORMAT kVisibilityFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
	// The ray-generated NDC z used for reprojection has the same half-float precision
	// problem as AO/GI; history and resolved visibility can stay 16-bit.
	const DXGI_FORMAT kRawVisibilityFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;

	// Payload of the shadow shaders: hit distance, visibility flag and the ray kind.
	const UINT kMaxPayloadBytes = 12;
	const UINT kMaxAttributeBytes = 8;   // two barycentrics

	// Stage 5 tuning. The sample count lives in the raygen (kShadowSamples) because the
	// sampling loop is [unroll]ed over a compile-time constant.
	const float kCameraJumpThreshold = 0.5f;   // world units; a bigger move drops the history
	const float kLightJumpThreshold = 0.05f;   // the penumbra changes as soon as the light moves
	const float kHistoryWeight = 0.9f;        // ~10 frame exponential window
	const float kDepthTolerance = 0.02f;      // relative disocclusion threshold
	const float kSpatialSigma = 0.02f;        // bilateral falloff, relative to eye distance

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
}

// ---- lifetime ------------------------------------------------------------------------

void RaytracingShadowPass::Release()
{
	mReady = false;

	mConstants.reset();
	mSbtBuffer.reset();
	mDenoiseConstants.reset();
	mInstanceAlphaMasks.reset();
	mRawTarget.reset();
	mHistory[0].reset();
	mHistory[1].reset();
	mResolvedTarget.reset();
	mVisibilityBuffer.reset();
	mRawState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mVisibilityBufferState = D3D12_RESOURCE_STATE_COMMON;
	mHistoryValid = false;
	mHistoryIndex = 0;
	mHasPreviousFrame = false;
	mFrameIndex = 0;

	mHeap.Reset();
	mRtvHeap.Reset();
	mCompositePipelineState.Reset();
	mCopyPipelineState.Reset();
	mSpatialPipelineState.Reset();
	mTemporalPipelineState.Reset();
	mStateObjectProps.Reset();
	mStateObject.Reset();
	mCompositeRootSignature.Reset();
	mCopyRootSignature.Reset();
	mDenoiseRootSignature.Reset();
	mSpatialRootSignature.Reset();
	mRootSignature.Reset();

	mRayGenAddress = 0;
	mMissAddress = 0;
	mHitGroupAddress = 0;
	mWidth = 0;
	mHeight = 0;
}

bool RaytracingShadowPass::Initialize(ID3D12Device5* device5, ID3D12Device* device,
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
		printf("[RT] shadow pass: could not create the visibility target\n");
		Release();
		return false;
	}

	if (!CreatePipelines(device5, device, contentRoot))
	{
		printf("[RT] shadow pass: could not create the ray tracing pipeline\n");
		Release();
		return false;
	}

	if (!CreateCompositePipeline(device, contentRoot))
	{
		printf("[RT] shadow pass: could not create the composite pipeline\n");
		Release();
		return false;
	}
	if (!CreateVisibilityCopyPipeline(device, contentRoot))
	{
		printf("[RT] shadow pass: could not create the visibility copy pipeline\n");
		Release();
		return false;
	}

	if (!CreateDenoisePipelines(device, contentRoot))
	{
		printf("[RT] shadow pass: could not create the denoise pipelines\n");
		Release();
		return false;
	}

	mWidth = width;
	mHeight = height;
	mReady = true;
	printf("[RT] shadow pass ready (%ux%u)\n", width, height);
	return true;
}

// ---- resources -----------------------------------------------------------------------

D3D12_CPU_DESCRIPTOR_HANDLE RaytracingShadowPass::CpuDescriptor(DescriptorSlot slot) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle = mHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mDescriptorSize;
	return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE RaytracingShadowPass::GpuDescriptor(DescriptorSlot slot) const
{
	D3D12_GPU_DESCRIPTOR_HANDLE handle = mHeap->GetGPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mDescriptorSize;
	return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE RaytracingShadowPass::RenderTarget(RenderTargetSlot slot) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle = mRtvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(slot) * mRtvDescriptorSize;
	return handle;
}

void RaytracingShadowPass::Transition(ID3D12GraphicsCommandList* commandList,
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

bool RaytracingShadowPass::CreateTargets(ID3D12Device* device, UINT width, UINT height)
{
	D3D12_HEAP_PROPERTIES heapProperties = {};
	heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	// Four full-resolution targets: a 128-bit raw target (raygen), two RGBA16F history
	// buffers (ping-pong) and an RGBA16F resolved output. Only the raw one is written as a
	// UAV; the other three are render targets of the resolve passes.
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
		// ALLOW_RENDER_TARGET is mandatory for the resolve passes: a resource created without
		// it cannot back an RTV, and the debug layer turns that into a device removal.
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

	if (!createTarget(L"RT shadow raw", kRawVisibilityFormat, true, false, mRawTarget) ||
		!createTarget(L"RT shadow history 0", kVisibilityFormat, false, true, mHistory[0]) ||
		!createTarget(L"RT shadow history 1", kVisibilityFormat, false, true, mHistory[1]) ||
		!createTarget(L"RT shadow resolved", kVisibilityFormat, false, true, mResolvedTarget))
	{
		return false;
	}
	mVisibilityBuffer = AccelerationStructure::CreateGpuBuffer(device,
		static_cast<UINT64>(width) * height * sizeof(float),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_COMMON, L"RT shadow linear visibility buffer");
	if (!mVisibilityBuffer)
	{
		return false;
	}

	mRawState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryState[0] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mHistoryState[1] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mResolvedState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mVisibilityBufferState = D3D12_RESOURCE_STATE_COMMON;

	// Descriptor heaps: the shader-visible one holds the UAV + four SRVs, the RTV heap the
	// three render targets. Keeping them separate means the RTV handles never end up in a
	// shader-visible heap, which D3D12 rejects.
	D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
	heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heapDesc.NumDescriptors = static_cast<UINT>(DescriptorSlot::Count);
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
	uavDesc.Format = kRawVisibilityFormat;
	uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	device->CreateUnorderedAccessView(mRawTarget.get(), nullptr, &uavDesc,
		CpuDescriptor(DescriptorSlot::RawUav));

	D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	srvDesc.Format = kRawVisibilityFormat;
	srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srvDesc.Texture2D.MipLevels = 1;

	device->CreateShaderResourceView(mRawTarget.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::RawSrv));
	srvDesc.Format = kVisibilityFormat;
	device->CreateShaderResourceView(mHistory[0].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistorySrv0));
	device->CreateShaderResourceView(mHistory[1].get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::HistorySrv1));
	device->CreateShaderResourceView(mResolvedTarget.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::ResolvedSrv));

	device->CreateRenderTargetView(mHistory[0].get(), nullptr, RenderTarget(RenderTargetSlot::History0));
	device->CreateRenderTargetView(mHistory[1].get(), nullptr, RenderTarget(RenderTargetSlot::History1));
	device->CreateRenderTargetView(mResolvedTarget.get(), nullptr, RenderTarget(RenderTargetSlot::Resolved));

	return true;
}

// ---- ray tracing pipeline ------------------------------------------------------------

bool RaytracingShadowPass::CreatePipelines(ID3D12Device5* device5, ID3D12Device* device,
	const std::string& contentRoot)
{
	const std::wstring dxilPath = std::wstring(contentRoot.begin(), contentRoot.end())
		+ L"\\shaders\\rt_shadow.dxil";

	std::vector<char> dxilBytes;
	if (!ReadFileBytes(dxilPath, dxilBytes))
	{
		printf("[RT] shadow pass: could not read shaders\\rt_shadow.dxil\n");
		return false;
	}

	// ---- global root signature: CBV b0 + root SRV t0 (TLAS) + UAV table u0
	//    + root SRV t1 (per-instance alpha masks) + root SRV t2 (shared first hit) ----
	{
		D3D12_DESCRIPTOR_RANGE1 uavRange = {};
		uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		uavRange.NumDescriptors = 1;
		uavRange.BaseShaderRegister = 0;
		uavRange.RegisterSpace = 0;
		uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
		uavRange.OffsetInDescriptorsFromTableStart = 0;

		D3D12_ROOT_PARAMETER1 parameters[5] = {};

		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[0].Descriptor.ShaderRegister = 0;
		parameters[0].Descriptor.RegisterSpace = 0;
		parameters[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		// The TLAS is bound as a root SRV: no descriptor heap involved.
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[1].Descriptor.ShaderRegister = 0;
		parameters[1].Descriptor.RegisterSpace = 0;
		parameters[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[2].DescriptorTable.NumDescriptorRanges = 1;
		parameters[2].DescriptorTable.pDescriptorRanges = &uavRange;

		// Per-instance alpha geometry masks. Indexed by InstanceID in the any-hit shader;
		// kept as a root SRV so the table needs no descriptor heap slot and can be bound
		// with the other ray-tracing root arguments.
		parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[3].Descriptor.ShaderRegister = 1;
		parameters[3].Descriptor.RegisterSpace = 0;
		parameters[3].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		// Shared main-view first-hit buffer. The main shadow pass consumes the AO/GI primary
		// hit; the reflected-camera pass keeps the flag off and traces its own primary.
		parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[4].Descriptor.ShaderRegister = 2;
		parameters[4].Descriptor.RegisterSpace = 0;
		parameters[4].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

		D3D12_ROOT_SIGNATURE_DESC1 signatureDesc = {};
		signatureDesc.NumParameters = 5;
		signatureDesc.pParameters = parameters;
		signatureDesc.NumStaticSamplers = 0;
		signatureDesc.pStaticSamplers = nullptr;
		signatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

		D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned = {};
		versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		versioned.Desc_1_1 = signatureDesc;

		ComPtr<ID3DBlob> blob;
		ComPtr<ID3DBlob> error;
		if (FAILED(D3D12SerializeVersionedRootSignature(&versioned, blob.GetAddressOf(),
				error.ReleaseAndGetAddressOf())))
		{
			printf("[RT] shadow pass: root signature serialisation failed\n");
			return false;
		}
		const HRESULT rootSignatureHr = device->CreateRootSignature(0, blob->GetBufferPointer(),
				blob->GetBufferSize(), IID_PPV_ARGS(&mRootSignature));
		if (FAILED(rootSignatureHr))
		{
			printf("[RT] shadow pass: could not create the root signature (hr=0x%08X)\n", static_cast<unsigned>(rootSignatureHr));
			return false;
		}
	}

	// ---- DXIL library, shader config, pipeline config, global root signature ----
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

	// The shader config has to be associated with every export, including the miss shader.
	D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION association = {};
	association.pSubobjectToAssociate = &subobjects[2];
	association.NumExports = 3;
	association.pExports = shaderConfigExports;

	subobjects[5].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
	subobjects[5].pDesc = &association;
	D3D12_STATE_OBJECT_DESC stateObjectDesc = {};
	stateObjectDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
	stateObjectDesc.NumSubobjects = 6;
	stateObjectDesc.pSubobjects = subobjects;

	if (FAILED(device5->CreateStateObject(&stateObjectDesc, IID_PPV_ARGS(&mStateObject))))
	{
		printf("[RT] shadow pass: could not create the state object\n");
		return false;
	}

	if (FAILED(mStateObject->QueryInterface(IID_PPV_ARGS(&mStateObjectProps))))
	{
		printf("[RT] shadow pass: could not query the state object properties\n");
		return false;
	}

	// ---- shader binding table ----
	mSbtBuffer = AccelerationStructure::CreateGpuBuffer(device,
		(kRecordStride * kRecordCount) + kRecordStride,
		D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
		L"RT shadow SBT", D3D12_HEAP_TYPE_UPLOAD);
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
			printf("[RT] shadow pass: missing shader identifier %u\n", i);
			mSbtBuffer->Unmap(0, nullptr);
			return false;
		}
		memcpy(mapped + i * kRecordStride, identifiers[i], D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
	}
	mSbtBuffer->Unmap(0, nullptr);

	const D3D12_GPU_VIRTUAL_ADDRESS base = mSbtBuffer->GetGPUVirtualAddress();
	mRayGenAddress = base;
	mMissAddress = base + kRecordStride;
	mHitGroupAddress = base + 2 * kRecordStride;

	// ---- camera and light constants ----
	mConstants = AccelerationStructure::CreateGpuBuffer(device, kConstantBufferBytes,
		D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
		L"RT shadow constants", D3D12_HEAP_TYPE_UPLOAD);
	if (!mConstants)
	{
		return false;
	}


	// The denoise passes read their constants through a root CBV, same as the raygen. It is
	// a separate buffer so the temporal/spatial data never races the ray dispatch upload.
	mDenoiseConstants = AccelerationStructure::CreateGpuBuffer(device, kConstantBufferBytes,
		D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
		L"RT shadow denoise constants", D3D12_HEAP_TYPE_UPLOAD);
	if (!mDenoiseConstants)
	{
		return false;
	}

	// One uint per TLAS instance: bit i set means geometry i uses the alpha-test shadow
	// rule. Filled by SetInstanceAlphaMasks() once the TLAS instances are known.
	mInstanceAlphaMasks = AccelerationStructure::CreateGpuBuffer(device,
		kMaxShadowInstances * sizeof(UINT), D3D12_RESOURCE_FLAG_NONE,
		D3D12_RESOURCE_STATE_GENERIC_READ, L"RT shadow instance alpha masks",
		D3D12_HEAP_TYPE_UPLOAD);
	if (!mInstanceAlphaMasks)
	{
		return false;
	}
	{
		UINT8* maskData = nullptr;
		if (FAILED(mInstanceAlphaMasks->Map(0, nullptr, reinterpret_cast<void**>(&maskData))) ||
			!maskData)
		{
			return false;
		}
		std::memset(maskData, 0, kMaxShadowInstances * sizeof(UINT));
		mInstanceAlphaMasks->Unmap(0, nullptr);
	}

	return true;
}

bool RaytracingShadowPass::CreateDenoisePipelines(ID3D12Device* device, const std::string& contentRoot)
{
	// ---- root signatures ----
	// The temporal pass reads two SRVs (t0 raw, t1 history) and one CBV (b0); the spatial pass
	// only reads one (t0). Building both from the same helper keeps the sampler and the CBV
	// layout identical, and stops the spatial pass from having to bind a descriptor it never
	// reads just to satisfy the temporal layout.
	const auto createDenoiseRootSignature = [&](UINT srvTableCount,
		ComPtr<ID3D12RootSignature>& out) -> bool
	{
		D3D12_DESCRIPTOR_RANGE1 ranges[2] = {};
		D3D12_ROOT_PARAMETER1 parameters[3] = {};

		for (UINT i = 0; i < srvTableCount; ++i)
		{
			ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			ranges[i].NumDescriptors = 1;
			ranges[i].BaseShaderRegister = i;
			ranges[i].RegisterSpace = 0;
			ranges[i].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
			ranges[i].OffsetInDescriptorsFromTableStart = 0;

			parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
			parameters[i].DescriptorTable.NumDescriptorRanges = 1;
			parameters[i].DescriptorTable.pDescriptorRanges = &ranges[i];
		}

		D3D12_ROOT_PARAMETER1& cbv = parameters[srvTableCount];
		cbv.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		cbv.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		cbv.Descriptor.ShaderRegister = 0;
		cbv.Descriptor.RegisterSpace = 0;
		cbv.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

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
		signatureDesc.NumParameters = srvTableCount + 1;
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
			error.ReleaseAndGetAddressOf())))
		{
			printf("[RT] shadow pass: denoise root signature serialisation failed\n");
			return false;
		}
		return SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(),
			blob->GetBufferSize(), IID_PPV_ARGS(out.GetAddressOf())));
	};

	if (!createDenoiseRootSignature(2, mDenoiseRootSignature) ||
	!createDenoiseRootSignature(1, mSpatialRootSignature))
	{
		printf("[RT] shadow pass: could not create the denoise root signatures\n");
		return false;
	}

	const std::wstring root(contentRoot.begin(), contentRoot.end());
	const std::wstring vertexPath = root + L"\\shaders\\fullscreen.vert.hlsl";
	const std::wstring temporalPath = root + L"\\shaders\\rt_shadow_temporal.frag.hlsl";
	const std::wstring spatialPath = root + L"\\shaders\\rt_shadow_spatial.frag.hlsl";

#if defined(_DEBUG)
	const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	const UINT compileFlags = 0;
#endif

	ComPtr<ID3DBlob> vertexBlob;
	ComPtr<ID3DBlob> temporalBlob;
	ComPtr<ID3DBlob> spatialBlob;
	ComPtr<ID3DBlob> ignored;
	if (FAILED(D3DCompileFromFile(vertexPath.c_str(), nullptr, nullptr, "main", "vs_5_0",
			compileFlags, 0, vertexBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(temporalPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
			compileFlags, 0, temporalBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(spatialPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
			compileFlags, 0, spatialBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())))
	{
		printf("[RT] shadow pass: could not compile the denoise shaders\n");
		return false;
	}

	const auto createPipeline = [&](ID3DBlob* pixelBlob, ID3D12RootSignature* rootSignature,
		ID3D12PipelineState** out) -> bool
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
		description.pRootSignature = rootSignature;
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
		description.NumRenderTargets = 1;
		description.RTVFormats[0] = kVisibilityFormat;
		description.SampleDesc.Count = 1;

		return SUCCEEDED(device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(out)));
	};

	if (!createPipeline(temporalBlob.Get(), mDenoiseRootSignature.Get(),
		mTemporalPipelineState.GetAddressOf()) ||
	!createPipeline(spatialBlob.Get(), mSpatialRootSignature.Get(),
		mSpatialPipelineState.GetAddressOf()))
	{
		printf("[RT] shadow pass: could not create the denoise pipeline states\n");
		return false;
	}

	return true;
}

bool RaytracingShadowPass::CreateCompositePipeline(ID3D12Device* device, const std::string& contentRoot)
{
	// ---- composite root signature: one SRV table and one static sampler ----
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
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		parameters[0].DescriptorTable.NumDescriptorRanges = 1;
		parameters[0].DescriptorTable.pDescriptorRanges = &srvRange;

		// Shadow strength: one root 32-bit constant, so it never needs a descriptor.
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		parameters[1].Constants.ShaderRegister = 0;
		parameters[1].Constants.RegisterSpace = 0;
		parameters[1].Constants.Num32BitValues = 1;

		D3D12_STATIC_SAMPLER_DESC sampler = {};
		sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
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
		signatureDesc.NumParameters = 2;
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
				error.ReleaseAndGetAddressOf())))
		{
			return false;
		}
		if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(),
				blob->GetBufferSize(), IID_PPV_ARGS(&mCompositeRootSignature))))
		{
			return false;
		}
	}

	const std::wstring root(contentRoot.begin(), contentRoot.end());
	const std::wstring vertexPath = root + L"\\shaders\\fullscreen.vert.hlsl";
	const std::wstring pixelPath = root + L"\\shaders\\rt_shadow_blit.frag.hlsl";

#if defined(_DEBUG)
	const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	const UINT compileFlags = 0;
#endif

	ComPtr<ID3DBlob> vertexBlob;
	ComPtr<ID3DBlob> pixelBlob;
	ComPtr<ID3DBlob> ignored;
	if (FAILED(D3DCompileFromFile(vertexPath.c_str(), nullptr, nullptr, "main", "vs_5_0",
			compileFlags, 0, vertexBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
		FAILED(D3DCompileFromFile(pixelPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
			compileFlags, 0, pixelBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())))
	{
		printf("[RT] shadow pass: could not compile the composite shaders\n");
		return false;
	}

	D3D12_GRAPHICS_PIPELINE_STATE_DESC description = {};
	description.pRootSignature = mCompositeRootSignature.Get();
	description.VS = { vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize() };
	description.PS = { pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize() };
	description.BlendState = {};
	description.BlendState.RenderTarget[0].BlendEnable = TRUE;
	description.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
	description.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
	description.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
	description.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
	description.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
	description.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
	description.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

	description.RasterizerState = {};
	description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	description.RasterizerState.DepthClipEnable = TRUE;

	description.DepthStencilState.DepthEnable = FALSE;
	description.DepthStencilState.StencilEnable = FALSE;

	description.SampleMask = UINT_MAX;
	description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	description.NumRenderTargets = 1;
	description.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
	description.SampleDesc.Count = 1;

	if (FAILED(device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&mCompositePipelineState))))
	{
		printf("[RT] shadow pass: could not create the composite pipeline state\n");
		return false;
	}

	return true;
}

bool RaytracingShadowPass::CreateVisibilityCopyPipeline(ID3D12Device* device,
	const std::string& contentRoot)
{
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

		ComPtr<ID3DBlob> signature;
		ComPtr<ID3DBlob> error;
		if (FAILED(D3D12SerializeVersionedRootSignature(&versioned,
				signature.GetAddressOf(), error.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(),
				signature->GetBufferSize(), IID_PPV_ARGS(&mCopyRootSignature))))
		{
			printf("[RT] shadow pass: could not create the visibility copy root signature\n");
			return false;
		}
	}

	const std::wstring path = std::wstring(contentRoot.begin(), contentRoot.end())
		+ L"\\shaders\\rt_shadow_copy.comp.hlsl";
#if defined(_DEBUG)
	const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	const UINT compileFlags = 0;
#endif
	ComPtr<ID3DBlob> shaderBlob;
	ComPtr<ID3DBlob> errors;
	if (FAILED(D3DCompileFromFile(path.c_str(), nullptr, nullptr, "main", "cs_5_0",
			compileFlags, 0, shaderBlob.GetAddressOf(), errors.ReleaseAndGetAddressOf())))
	{
		printf("[RT] shadow pass: could not compile the visibility copy shader\n");
		return false;
	}

	D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineDesc = {};
	pipelineDesc.pRootSignature = mCopyRootSignature.Get();
	pipelineDesc.CS = {shaderBlob->GetBufferPointer(), shaderBlob->GetBufferSize()};
	if (FAILED(device->CreateComputePipelineState(&pipelineDesc,
			IID_PPV_ARGS(&mCopyPipelineState))))
	{
		printf("[RT] shadow pass: could not create the visibility copy pipeline state\n");
		return false;
	}

	return true;
}

// ---- per frame -----------------------------------------------------------------------

void RaytracingShadowPass::SetCamera(const DirectX::XMFLOAT3& eye,
	const DirectX::XMFLOAT4X4& viewProjection, float tanHalfFovX, float tanHalfFovY)
{
	mPendingConstants.camera.position = { eye.x, eye.y, eye.z, 1.0f };

	const DirectX::XMMATRIX vp = DirectX::XMLoadFloat4x4(&viewProjection);
	DirectX::XMFLOAT4X4 inverse;
	DirectX::XMStoreFloat4x4(&inverse, DirectX::XMMatrixInverse(nullptr, vp));
	mPendingConstants.camera.invViewProj = inverse;

	// The temporal pass rebuilds the world position from the *stored* NDC z, so the raygen
	// needs the forward matrix too.
	mPendingConstants.camera.viewProj = viewProjection;

	mPendingConstants.camera.params = { tanHalfFovX, tanHalfFovY, 0.0f, 0.0f };
}

void RaytracingShadowPass::SetLightRadius(float radius)
{
	mLightRadius = (radius < 0.0f) ? 0.0f : radius;
}

void RaytracingShadowPass::SetLight(const DirectX::XMFLOAT3& position, float strength)
{
	mPendingConstants.light.position = { position.x, position.y, position.z, strength };
	mPendingConstants.light.color = { 1.0f, 1.0f, 1.0f, 1.0f };
}

void RaytracingShadowPass::SetInstanceAlphaMasks(const std::vector<UINT>& masks)
{
	if (!mInstanceAlphaMasks)
	{
		return;
	}

	if (masks.size() > kMaxShadowInstances)
	{
		printf("[RT] shadow: %zu instance alpha mask(s) exceed the %u-entry table; truncating\n",
			masks.size(), kMaxShadowInstances);
	}

	UINT8* maskData = nullptr;
	if (FAILED(mInstanceAlphaMasks->Map(0, nullptr, reinterpret_cast<void**>(&maskData))) ||
		!maskData)
	{
		return;
	}

	std::memset(maskData, 0, kMaxShadowInstances * sizeof(UINT));
	const size_t count = std::min<size_t>(masks.size(), kMaxShadowInstances);
	if (count > 0)
	{
		std::memcpy(maskData, masks.data(), count * sizeof(UINT));
	}
	mInstanceAlphaMasks->Unmap(0, nullptr);
}

void RaytracingShadowPass::SetInstanceMask(UINT mask)
{
	mPendingConstants.instanceMaskParams = DirectX::XMUINT4(mask, 0u, 0u, 0u);
}

void RaytracingShadowPass::SetShadowStrength(float strength)
{
	mShadowStrength = (strength < 0.0f) ? 0.0f : ((strength > 1.0f) ? 1.0f : strength);
}

void RaytracingShadowPass::Dispatch(ID3D12GraphicsCommandList4* commandList,
	D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, const D3D12_CPU_DESCRIPTOR_HANDLE& targetRtv,
	D3D12_GPU_VIRTUAL_ADDRESS firstHitAddress, bool useFirstHit, bool applyComposite)
{
	if (!mReady || !commandList || tlasAddress == 0)
	{
		return;
	}

	// 0) Decide whether last frame's history can still be reprojected. A camera or light
	//    jump means the old visibility belongs to another view, so it is dropped for one
	//    frame instead of smearing across the screen.
	const float cameraDx = mPendingConstants.camera.position.x - mPrevCameraPosition.x;
	const float cameraDy = mPendingConstants.camera.position.y - mPrevCameraPosition.y;
	const float cameraDz = mPendingConstants.camera.position.z - mPrevCameraPosition.z;
	const float lightDx = mPendingConstants.light.position.x - mPrevLightPosition.x;
	const float lightDy = mPendingConstants.light.position.y - mPrevLightPosition.y;
	const float lightDz = mPendingConstants.light.position.z - mPrevLightPosition.z;

	const bool cameraJump =
		(cameraDx * cameraDx + cameraDy * cameraDy + cameraDz * cameraDz) >
		(kCameraJumpThreshold * kCameraJumpThreshold);
	const bool lightJump =
		(lightDx * lightDx + lightDy * lightDy + lightDz * lightDz) >
		(kLightJumpThreshold * kLightJumpThreshold);
	const bool historyUsable = mHistoryValid && mHasPreviousFrame && !cameraJump && !lightJump;

	// The sample count is not uploaded: the raygen unrolls kShadowSamples instead, so this
	// is {radius, frame index, unused, unused}.
	mPendingConstants.softShadowParams = {
		mLightRadius, static_cast<float>(mFrameIndex % 64u), 0.0f, 0.0f};
	mPendingConstants.instanceMaskParams.y = useFirstHit ? 1u : 0u;

	mPendingDenoise.prevViewProj = mPrevViewProj;
	mPendingDenoise.invViewProj = mPendingConstants.camera.invViewProj;
	mPendingDenoise.params = {kHistoryWeight, kDepthTolerance, 0.0f, 0.0f};
	mPendingDenoise.params2 = {historyUsable ? 1.0f : 0.0f, kSpatialSigma, 0.0f, 0.0f};

	// 1) Upload the constants recorded since the previous frame. The buffers are mapped for
	//    the duration of the write only: a persistent mapped pointer would silently write
	//    into a released allocation if the buffer is ever recreated.
	const D3D12_RANGE written = {0, sizeof(ShadowConstants)};
	if (mConstants)
	{
		void* mapped = nullptr;
		if (SUCCEEDED(mConstants->Map(0, &written, &mapped)) && mapped)
		{
			memcpy(mapped, &mPendingConstants, sizeof(ShadowConstants));
			const D3D12_RANGE none = {0, 0};
			mConstants->Unmap(0, &none);
		}
	}
	if (mDenoiseConstants)
	{
		void* mapped = nullptr;
		if (SUCCEEDED(mDenoiseConstants->Map(0, &written, &mapped)) && mapped)
		{
			memcpy(mapped, &mPendingDenoise, sizeof(DenoiseConstants));
			const D3D12_RANGE none = {0, 0};
			mDenoiseConstants->Unmap(0, &none);
		}
	}

	// 2) Ray dispatch: one primary ray and kShadowSamples shadow rays per pixel, written to
	//    the raw target as a UAV.
	Transition(commandList, mRawTarget.get(), mRawState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	ID3D12DescriptorHeap* heaps[] = {mHeap.Get()};
	commandList->SetDescriptorHeaps(1, heaps);

	commandList->SetComputeRootSignature(mRootSignature.Get());
	commandList->SetComputeRootConstantBufferView(0, mConstants->GetGPUVirtualAddress());
	commandList->SetComputeRootShaderResourceView(1, tlasAddress);
	commandList->SetComputeRootDescriptorTable(2, GpuDescriptor(DescriptorSlot::RawUav));
	commandList->SetComputeRootShaderResourceView(
		3, mInstanceAlphaMasks->GetGPUVirtualAddress());
	// The shader only reads t2 when the flag above is set. Bind the real first-hit buffer
	// for the main view; for the reflected view (or a fallback frame) bind a valid dummy
	// buffer so the root SRV never contains an unset address.
	commandList->SetComputeRootShaderResourceView(4,
		firstHitAddress != 0 ? firstHitAddress : mConstants->GetGPUVirtualAddress());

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

	// 3) Temporal resolve: raw + previous history -> history[write]. The ping-pong index
	//    moves forward every frame, so the buffer written this frame becomes the one read
	//    next frame.
	Transition(commandList, mRawTarget.get(), mRawState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	const UINT readIndex = mHistoryIndex;
	const UINT writeIndex = mHistoryIndex ^ 1u;

	Transition(commandList, mHistory[writeIndex].get(), mHistoryState[writeIndex],
		D3D12_RESOURCE_STATE_RENDER_TARGET);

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

	D3D12_CPU_DESCRIPTOR_HANDLE historyRtv =
		RenderTarget(writeIndex == 0u ? RenderTargetSlot::History0 : RenderTargetSlot::History1);
	commandList->OMSetRenderTargets(1, &historyRtv, FALSE, nullptr);

	commandList->SetGraphicsRootSignature(mDenoiseRootSignature.Get());
	commandList->SetGraphicsRootDescriptorTable(0, GpuDescriptor(DescriptorSlot::RawSrv));
	commandList->SetGraphicsRootDescriptorTable(1,
		GpuDescriptor(readIndex == 0u ? DescriptorSlot::HistorySrv0 : DescriptorSlot::HistorySrv1));
	commandList->SetGraphicsRootConstantBufferView(2, mDenoiseConstants->GetGPUVirtualAddress());

	commandList->SetPipelineState(mTemporalPipelineState.Get());
	commandList->DrawInstanced(3, 1, 0, 0);

	// 4) Spatial resolve: the just-written history -> resolved. The spatial pass has its own
	//    root signature (one SRV table + one CBV), so there is no unused table to satisfy.
	Transition(commandList, mHistory[writeIndex].get(), mHistoryState[writeIndex],
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	Transition(commandList, mResolvedTarget.get(), mResolvedState, D3D12_RESOURCE_STATE_RENDER_TARGET);
	D3D12_CPU_DESCRIPTOR_HANDLE resolvedRtv = RenderTarget(RenderTargetSlot::Resolved);
	commandList->OMSetRenderTargets(1, &resolvedRtv, FALSE, nullptr);

	commandList->SetGraphicsRootSignature(mSpatialRootSignature.Get());
	commandList->SetGraphicsRootDescriptorTable(0,
		GpuDescriptor(writeIndex == 0u ? DescriptorSlot::HistorySrv0 : DescriptorSlot::HistorySrv1));
	commandList->SetGraphicsRootConstantBufferView(1, mDenoiseConstants->GetGPUVirtualAddress());

	commandList->SetPipelineState(mSpatialPipelineState.Get());
	commandList->DrawInstanced(3, 1, 0, 0);

	// 5) Linearize the resolved visibility for model_lit. The old composite path darkened
	//    ambient, GI and emissive terms too; the model now applies this factor only to the
	//    direct spotlight contribution.
	Transition(commandList, mResolvedTarget.get(), mResolvedState,
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	Transition(commandList, mVisibilityBuffer.get(), mVisibilityBufferState,
		D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	commandList->SetComputeRootSignature(mCopyRootSignature.Get());
	commandList->SetComputeRootDescriptorTable(0, GpuDescriptor(DescriptorSlot::ResolvedSrv));
	commandList->SetComputeRootUnorderedAccessView(1,
		mVisibilityBuffer->GetGPUVirtualAddress());
	commandList->SetPipelineState(mCopyPipelineState.Get());
	commandList->Dispatch((mWidth + 7u) / 8u, (mHeight + 7u) / 8u, 1);

	Transition(commandList, mVisibilityBuffer.get(), mVisibilityBufferState,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

	if (applyComposite)
	{
		// Legacy whole-image composite. Kept for callers that do not sample the linear
		// visibility buffer; the model path passes applyComposite=false.
		Transition(commandList, mResolvedTarget.get(), mResolvedState,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		commandList->OMSetRenderTargets(1, &targetRtv, FALSE, nullptr);

		commandList->SetPipelineState(mCompositePipelineState.Get());
		commandList->SetGraphicsRootSignature(mCompositeRootSignature.Get());

		commandList->SetGraphicsRootDescriptorTable(0, GpuDescriptor(DescriptorSlot::ResolvedSrv));

		UINT strengthBits = 0;
		std::memcpy(&strengthBits, &mShadowStrength, sizeof(strengthBits));
		commandList->SetGraphicsRoot32BitConstant(1, strengthBits, 0);

		commandList->DrawInstanced(3, 1, 0, 0);
	}

	// 6) Book-keeping for the next frame's reprojection.
	mHistoryIndex = writeIndex;
	mHistoryValid = true;
	mHasPreviousFrame = true;
	mPrevViewProj = mPendingConstants.camera.viewProj;
	mPrevCameraPosition = {mPendingConstants.camera.position.x,
		mPendingConstants.camera.position.y, mPendingConstants.camera.position.z};
	mPrevLightPosition = {mPendingConstants.light.position.x,
		mPendingConstants.light.position.y, mPendingConstants.light.position.z};
	mFrameIndex += 1u;
}
