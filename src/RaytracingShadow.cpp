#include "RaytracingShadow.h"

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

	const DXGI_FORMAT kVisibilityFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

	// Payload of the shadow shaders: hit distance, visibility flag and the ray kind.
	const UINT kMaxPayloadBytes = 12;
	const UINT kMaxAttributeBytes = 8;   // two barycentrics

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

	if (mMappedConstants && mConstants)
	{
		mConstants->Unmap(0, nullptr);
		mMappedConstants = nullptr;
	}

	mConstants.reset();
	mSbtBuffer.reset();
	mVisibilityTarget.reset();
	mVisibilityState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	mHeap.Reset();
	mCompositePipelineState.Reset();
	mStateObjectProps.Reset();
	mStateObject.Reset();
	mCompositeRootSignature.Reset();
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

bool RaytracingShadowPass::CreateTargets(ID3D12Device* device, UINT width, UINT height)
{
	D3D12_HEAP_PROPERTIES heapProperties = {};
	heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_RESOURCE_DESC description = {};
	description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	description.Width = width;
	description.Height = height;
	description.DepthOrArraySize = 1;
	description.MipLevels = 1;
	description.Format = kVisibilityFormat;
	description.SampleDesc.Count = 1;
	description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

	ID3D12Resource* rawTarget = nullptr;
	if (FAILED(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE,
			&description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
			IID_PPV_ARGS(&rawTarget))))
	{
		return false;
	}
	rawTarget->SetName(L"RT shadow visibility");
	mVisibilityTarget.reset(rawTarget);
	mVisibilityState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
	heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heapDesc.NumDescriptors = static_cast<UINT>(DescriptorSlot::Count);
	heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mHeap))))
	{
		return false;
	}

	mDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

	D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
	uavDesc.Format = kVisibilityFormat;
	uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	device->CreateUnorderedAccessView(mVisibilityTarget.get(), nullptr, &uavDesc,
		CpuDescriptor(DescriptorSlot::VisibilityUav));

	D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	srvDesc.Format = kVisibilityFormat;
	srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srvDesc.Texture2D.MipLevels = 1;

	device->CreateShaderResourceView(mVisibilityTarget.get(), &srvDesc,
		CpuDescriptor(DescriptorSlot::VisibilitySrv));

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

	// ---- global root signature: CBV b0 + root SRV t0 + UAV table u0 ----
	{
		D3D12_DESCRIPTOR_RANGE1 uavRange = {};
		uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		uavRange.NumDescriptors = 1;
		uavRange.BaseShaderRegister = 0;
		uavRange.RegisterSpace = 0;
		uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
		uavRange.OffsetInDescriptorsFromTableStart = 0;

		D3D12_ROOT_PARAMETER1 parameters[3] = {};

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

		D3D12_ROOT_SIGNATURE_DESC1 signatureDesc = {};
		signatureDesc.NumParameters = 3;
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
		if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(),
				blob->GetBufferSize(), IID_PPV_ARGS(&mRootSignature))))
		{
			printf("[RT] shadow pass: could not create the root signature\n");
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

	if (FAILED(mConstants->Map(0, nullptr, reinterpret_cast<void**>(&mMappedConstants))))
	{
		return false;
	}
	memcpy(mMappedConstants, &mPendingConstants, sizeof(ShadowConstants));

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

// ---- per frame -----------------------------------------------------------------------

void RaytracingShadowPass::SetCamera(const DirectX::XMFLOAT3& eye,
	const DirectX::XMFLOAT4X4& viewProjection, float tanHalfFovX, float tanHalfFovY)
{
	mPendingConstants.camera.position = { eye.x, eye.y, eye.z, 1.0f };

	const DirectX::XMMATRIX vp = DirectX::XMLoadFloat4x4(&viewProjection);
	DirectX::XMFLOAT4X4 inverse;
	DirectX::XMStoreFloat4x4(&inverse, DirectX::XMMatrixInverse(nullptr, vp));
	mPendingConstants.camera.invViewProj = inverse;

	mPendingConstants.camera.params = { tanHalfFovX, tanHalfFovY, 0.0f, 0.0f };
}

void RaytracingShadowPass::SetLight(const DirectX::XMFLOAT3& position, float strength)
{
	mPendingConstants.light.position = { position.x, position.y, position.z, strength };
	mPendingConstants.light.color = { 1.0f, 1.0f, 1.0f, 1.0f };
}

void RaytracingShadowPass::SetAlphaGeometryMask(UINT mask)
{
	mPendingConstants.alphaGeometryMask = DirectX::XMUINT4(mask, 0u, 0u, 0u);
}

void RaytracingShadowPass::SetShadowStrength(float strength)
{
	mShadowStrength = (strength < 0.0f) ? 0.0f : ((strength > 1.0f) ? 1.0f : strength);
}

void RaytracingShadowPass::Dispatch(ID3D12GraphicsCommandList4* commandList,
	D3D12_GPU_VIRTUAL_ADDRESS tlasAddress, const D3D12_CPU_DESCRIPTOR_HANDLE& targetRtv)
{
	if (!mReady || !commandList || tlasAddress == 0)
	{
		return;
	}

	// 1) Upload the constants recorded since the previous frame. The buffer is mapped for
	//    the duration of the write only: a persistent mapped pointer would silently write
	//    into a released allocation if the buffer is ever recreated, which froze the
	//    shadow camera at whatever it was when the pass was initialised.
	if (mConstants)
	{
		void* mapped = nullptr;
		const D3D12_RANGE written = { 0, sizeof(ShadowConstants) };
		if (SUCCEEDED(mConstants->Map(0, &written, &mapped)) && mapped)
		{
			memcpy(mapped, &mPendingConstants, sizeof(ShadowConstants));
			const D3D12_RANGE none = { 0, 0 };
			mConstants->Unmap(0, &none);
		}
	}

	// 2) The visibility target is written as a UAV.
	if (mVisibilityState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
	{
		D3D12_RESOURCE_BARRIER barrier = {};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
		barrier.Transition.pResource = mVisibilityTarget.get();
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = mVisibilityState;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		commandList->ResourceBarrier(1, &barrier);
		mVisibilityState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	}

	// 3) Dispatch one primary ray (and one shadow ray) per pixel.
	ID3D12DescriptorHeap* heaps[] = { mHeap.Get() };
	commandList->SetDescriptorHeaps(1, heaps);

	commandList->SetComputeRootSignature(mRootSignature.Get());
	commandList->SetComputeRootConstantBufferView(0, mConstants->GetGPUVirtualAddress());
	commandList->SetComputeRootShaderResourceView(1, tlasAddress);
	commandList->SetComputeRootDescriptorTable(2, GpuDescriptor(DescriptorSlot::VisibilityUav));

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

	// 4) The composite reads the visibility mask as a shader resource.
	{
		D3D12_RESOURCE_BARRIER barrier = {};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
		barrier.Transition.pResource = mVisibilityTarget.get();
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		commandList->ResourceBarrier(1, &barrier);
		mVisibilityState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	}

	// 5) Darken the HDR target where the surface is occluded. The pixel shader returns
	//    black with alpha = occluded fraction, so SRC_ALPHA/INV_SRC_ALPHA multiplies the
	//    scene by the visibility factor without ever reading the target itself.
	D3D12_VIEWPORT viewport = {};
	viewport.Width = static_cast<float>(mWidth);
	viewport.Height = static_cast<float>(mHeight);
	viewport.MaxDepth = 1.0f;

	D3D12_RECT scissor = {};
	scissor.right = static_cast<LONG>(mWidth);
	scissor.bottom = static_cast<LONG>(mHeight);

	commandList->RSSetViewports(1, &viewport);
	commandList->RSSetScissorRects(1, &scissor);
	commandList->OMSetRenderTargets(1, &targetRtv, FALSE, nullptr);

	commandList->SetPipelineState(mCompositePipelineState.Get());
	commandList->SetGraphicsRootSignature(mCompositeRootSignature.Get());

	commandList->SetGraphicsRootDescriptorTable(0, GpuDescriptor(DescriptorSlot::VisibilitySrv));

	UINT strengthBits = 0;
	std::memcpy(&strengthBits, &mShadowStrength, sizeof(strengthBits));
	commandList->SetGraphicsRoot32BitConstant(1, strengthBits, 0);

	commandList->DrawInstanced(3, 1, 0, 0);
}
