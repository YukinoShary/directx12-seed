#include "Renderer.h"

#include <cstdio>
#include <cstring>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
	// Prints whatever the D3D12 debug layer queued up; without this the state object
	// failures only show a generic "could not create" message.
	void DumpInfoQueue(ID3D12Device* device, const char* context)
	{
		ComPtr<ID3D12InfoQueue> infoQueue;
		if (FAILED(device->QueryInterface(IID_PPV_ARGS(infoQueue.GetAddressOf()))))
		{
			return;
		}

		const UINT64 count = infoQueue->GetNumStoredMessages();
		for (UINT64 i = 0; i < count; ++i)
		{
			SIZE_T length = 0;
			if (FAILED(infoQueue->GetMessage(i, nullptr, &length)) || length == 0)
			{
				continue;
			}
			std::vector<char> buffer(length);
			D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
			if (SUCCEEDED(infoQueue->GetMessage(i, message, &length)))
			{
				printf("[RT][%s] %s\n", context, message->pDescription);
			}
		}
		infoQueue->ClearStoredMessages();
	}

	const wchar_t* kRayGenName = L"RayGenDebug";
	const wchar_t* kMissName = L"MissDebug";
	const wchar_t* kClosestHitName = L"ClosestHitDebug";
	const wchar_t* kHitGroupName = L"HitGroupDebug";

	// Shader identifiers are 32 bytes and every table record must be 32-byte aligned.
	const UINT kShaderRecordStride = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
	const UINT kRecordCount = 3;
}

void Renderer::createRaytracingPipeline()
{
	if (!mRaytracingSupported || !mDevice5)
	{
		printf("[RT] ray tracing pipeline skipped (device probe failed)\n");
		return;
	}

	if (!mTlas.IsValid() || mRtHeap == nullptr || mRtOutputTexture == nullptr)
	{
		printf("[RT] ray tracing pipeline skipped (no TLAS / heap / output texture)\n");
		return;
	}

	char cwdBuffer[1024] = {};
	_getcwd(cwdBuffer, 1024);
	const std::string basePath = std::string(cwdBuffer) + "\\";

	std::wstring rtShaderPath(basePath.begin(), basePath.end());
	rtShaderPath += L"assets\\rt_debug.hlsl";

	std::wstring blitShaderPath(basePath.begin(), basePath.end());
	blitShaderPath += L"assets\\rt_debug_blit.frag.hlsl";

	std::wstring fullscreenPath(basePath.begin(), basePath.end());
	fullscreenPath += L"assets\\tonemap.vert.hlsl";

#if defined(_DEBUG)
	const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
	const UINT compileFlags = 0;
#endif

	// D3DCompile cannot produce lib_6_3, so the DXIL library is compiled by dxc at build
	// time (see CMakeLists.txt) and loaded here.
	std::wstring dxilPath(basePath.begin(), basePath.end());
	dxilPath += L"assets\\rt_debug.dxil";

	std::FILE* dxilFile = nullptr;
	if (_wfopen_s(&dxilFile, dxilPath.c_str(), L"rb") != 0 || dxilFile == nullptr)
	{
		printf("[RT] could not open assets\\rt_debug.dxil (build the raytracing_shaders target)\n");
		return;
	}

	std::vector<char> dxilBytes;
	{
		std::fseek(dxilFile, 0, SEEK_END);
		const long length = std::ftell(dxilFile);
		std::fseek(dxilFile, 0, SEEK_SET);
		if (length > 0)
		{
			dxilBytes.resize(static_cast<size_t>(length));
			std::fread(dxilBytes.data(), 1, dxilBytes.size(), dxilFile);
		}
		std::fclose(dxilFile);
	}

	if (dxilBytes.empty())
	{
		printf("[RT] assets\\rt_debug.dxil is empty\n");
		return;
	}

	// ---- global root signature: CBV b0 + SRV table t0 + UAV table u0 ----
	{
		D3D12_DESCRIPTOR_RANGE1 srvRange = {};
		srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		srvRange.NumDescriptors = 1;
		srvRange.BaseShaderRegister = 0;
		srvRange.RegisterSpace = 0;
		srvRange.OffsetInDescriptorsFromTableStart = 0;

		D3D12_DESCRIPTOR_RANGE1 uavRange = {};
		uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		uavRange.NumDescriptors = 1;
		uavRange.BaseShaderRegister = 0;
		uavRange.RegisterSpace = 0;
		uavRange.OffsetInDescriptorsFromTableStart = 0;

		D3D12_ROOT_PARAMETER1 parameters[3] = {};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[0].Descriptor.ShaderRegister = 0;
		parameters[0].Descriptor.RegisterSpace = 0;

		// The TLAS is bound as a root SRV: this skips the descriptor heap entirely, which
		// isolates "is the acceleration structure bound" from "is the descriptor right".
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[1].Descriptor.ShaderRegister = 0;
		parameters[1].Descriptor.RegisterSpace = 0;

		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		parameters[2].DescriptorTable.NumDescriptorRanges = 1;
		parameters[2].DescriptorTable.pDescriptorRanges = &uavRange;

		D3D12_VERSIONED_ROOT_SIGNATURE_DESC rootDesc = {};
		rootDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		rootDesc.Desc_1_1.NumParameters = 3;
		rootDesc.Desc_1_1.pParameters = parameters;
		rootDesc.Desc_1_1.NumStaticSamplers = 0;
		rootDesc.Desc_1_1.pStaticSamplers = nullptr;
		rootDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

		ComPtr<ID3DBlob> signature;
		ComPtr<ID3DBlob> signatureError;
		if (FAILED(D3D12SerializeVersionedRootSignature(&rootDesc,
			signature.GetAddressOf(), signatureError.GetAddressOf())))
		{
			printf("[RT] could not serialize the ray tracing root signature\n");
			return;
		}

		if (FAILED(mDevice->CreateRootSignature(0, signature->GetBufferPointer(),
			signature->GetBufferSize(), IID_PPV_ARGS(&mRtRootSignature))))
		{
			printf("[RT] could not create the ray tracing root signature\n");
			return;
		}
	}

	// ---- state object ----
	{
		D3D12_EXPORT_DESC exports[3] = {};
		exports[0].Name = kRayGenName;
		exports[1].Name = kMissName;
		exports[2].Name = kClosestHitName;

		D3D12_DXIL_LIBRARY_DESC libraryDesc = {};
		libraryDesc.DXILLibrary.pShaderBytecode = dxilBytes.data();
		libraryDesc.DXILLibrary.BytecodeLength = dxilBytes.size();
		libraryDesc.NumExports = 3;
		libraryDesc.pExports = exports;

		D3D12_HIT_GROUP_DESC hitGroup = {};
		hitGroup.HitGroupExport = kHitGroupName;
		hitGroup.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
		hitGroup.ClosestHitShaderImport = kClosestHitName;

		D3D12_RAYTRACING_SHADER_CONFIG shaderConfig = {};
		shaderConfig.MaxPayloadSizeInBytes = sizeof(float);
		shaderConfig.MaxAttributeSizeInBytes = sizeof(float) * 2;   // barycentrics

		D3D12_RAYTRACING_PIPELINE_CONFIG pipelineConfig = {};
		pipelineConfig.MaxTraceRecursionDepth = 1;

		D3D12_GLOBAL_ROOT_SIGNATURE globalRoot = {};
		globalRoot.pGlobalRootSignature = mRtRootSignature;

		enum SubobjectIndex { Lib, Hit, Config, Pipeline, Root, Association, SubobjectCount };
		D3D12_STATE_SUBOBJECT subobjects[SubobjectCount] = {};

		subobjects[Lib].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
		subobjects[Lib].pDesc = &libraryDesc;
		subobjects[Hit].Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
		subobjects[Hit].pDesc = &hitGroup;
		subobjects[Config].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
		subobjects[Config].pDesc = &shaderConfig;
		subobjects[Pipeline].Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
		subobjects[Pipeline].pDesc = &pipelineConfig;
		subobjects[Root].Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
		subobjects[Root].pDesc = &globalRoot;

		// Every export that uses the payload must be associated with the shader config,
		// including the miss shader.
		const wchar_t* associatedExports[3] = {kRayGenName, kMissName, kHitGroupName};
		D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION association = {};
		association.pSubobjectToAssociate = &subobjects[Config];
		association.NumExports = 3;
		association.pExports = associatedExports;
		subobjects[Association].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
		subobjects[Association].pDesc = &association;

		D3D12_STATE_OBJECT_DESC stateObjectDesc = {};
		stateObjectDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
		stateObjectDesc.NumSubobjects = SubobjectCount;
		stateObjectDesc.pSubobjects = subobjects;

		if (FAILED(mDevice5->CreateStateObject(&stateObjectDesc, IID_PPV_ARGS(&mRtStateObject))))
		{
			printf("[RT] could not create the ray tracing state object\n");
			DumpInfoQueue(mDevice, "state object");
			return;
		}

		if (FAILED(mRtStateObject->QueryInterface(IID_PPV_ARGS(&mRtStateObjectProps))))
		{
			printf("[RT] could not query the state object properties\n");
			return;
		}
	}

	// ---- shader binding table ----
	{
		D3D12_HEAP_PROPERTIES uploadProperties = {};
		uploadProperties.Type = D3D12_HEAP_TYPE_UPLOAD;

		D3D12_RESOURCE_DESC bufferDesc = {};
		bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bufferDesc.Width = 256;
		bufferDesc.Height = 1;
		bufferDesc.DepthOrArraySize = 1;
		bufferDesc.MipLevels = 1;
		bufferDesc.Format = DXGI_FORMAT_UNKNOWN;
		bufferDesc.SampleDesc.Count = 1;
		bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		if (FAILED(mDevice->CreateCommittedResource(&uploadProperties, D3D12_HEAP_FLAG_NONE,
			&bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
			IID_PPV_ARGS(&mRtSbtBuffer))))
		{
			printf("[RT] could not allocate the shader binding table\n");
			return;
		}

		void* identifiers[kRecordCount] = {
			mRtStateObjectProps->GetShaderIdentifier(kRayGenName),
			mRtStateObjectProps->GetShaderIdentifier(kMissName),
			mRtStateObjectProps->GetShaderIdentifier(kHitGroupName)};

		UINT8* mapped = nullptr;
		if (FAILED(mRtSbtBuffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
		{
			printf("[RT] could not map the shader binding table\n");
			return;
		}

		for (UINT i = 0; i < kRecordCount; ++i)
		{
			if (!identifiers[i])
			{
				printf("[RT] missing shader identifier %u\n", i);
				mRtSbtBuffer->Unmap(0, nullptr);
				return;
			}
			memcpy(mapped + i * kShaderRecordStride, identifiers[i], kShaderRecordStride);
		}
		mRtSbtBuffer->Unmap(0, nullptr);

		const D3D12_GPU_VIRTUAL_ADDRESS base = mRtSbtBuffer->GetGPUVirtualAddress();
		mRtRayGenAddress = base;
		mRtMissAddress = base + kShaderRecordStride;
		mRtHitGroupAddress = base + 2 * kShaderRecordStride;
	}

	// ---- camera constants ----
	{
		D3D12_HEAP_PROPERTIES uploadProperties = {};
		uploadProperties.Type = D3D12_HEAP_TYPE_UPLOAD;

		D3D12_RESOURCE_DESC bufferDesc = {};
		bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bufferDesc.Width = 256;
		bufferDesc.Height = 1;
		bufferDesc.DepthOrArraySize = 1;
		bufferDesc.MipLevels = 1;
		bufferDesc.Format = DXGI_FORMAT_UNKNOWN;
		bufferDesc.SampleDesc.Count = 1;
		bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		if (FAILED(mDevice->CreateCommittedResource(&uploadProperties, D3D12_HEAP_FLAG_NONE,
			&bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
			IID_PPV_ARGS(&mRtConstantBuffer))))
		{
			printf("[RT] could not allocate the ray tracing constant buffer\n");
			return;
		}

		if (FAILED(mRtConstantBuffer->Map(0, nullptr,
			reinterpret_cast<void**>(&mRtMappedConstants))))
		{
			printf("[RT] could not map the ray tracing constant buffer\n");
			return;
		}
	}

	// ---- blending pipeline for the debug blit (reuses the tonemap root signature) ----
	{
		ComPtr<ID3DBlob> vsBlob;
		ComPtr<ID3DBlob> psBlob;
		ComPtr<ID3DBlob> ignored;

		if (FAILED(D3DCompileFromFile(fullscreenPath.c_str(), nullptr, nullptr, "main", "vs_5_0",
			compileFlags, 0, vsBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())) ||
			FAILED(D3DCompileFromFile(blitShaderPath.c_str(), nullptr, nullptr, "main", "ps_5_0",
				compileFlags, 0, psBlob.GetAddressOf(), ignored.ReleaseAndGetAddressOf())))
		{
			printf("[RT] could not compile the debug blit shaders\n");
			return;
		}

		D3D12_GRAPHICS_PIPELINE_STATE_DESC blitDesc = {};
		blitDesc.pRootSignature = mTonemapRootSignature;
		blitDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
		blitDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
		blitDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		blitDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		blitDesc.RasterizerState.DepthClipEnable = TRUE;
		blitDesc.BlendState.RenderTarget[0].BlendEnable = TRUE;
		blitDesc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
		blitDesc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		blitDesc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
		blitDesc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
		blitDesc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
		blitDesc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
		blitDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		blitDesc.DepthStencilState.DepthEnable = FALSE;
		blitDesc.DepthStencilState.StencilEnable = FALSE;
		blitDesc.SampleMask = UINT_MAX;
		blitDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		blitDesc.NumRenderTargets = 1;
		blitDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
		blitDesc.SampleDesc.Count = 1;

		if (FAILED(mDevice->CreateGraphicsPipelineState(&blitDesc, IID_PPV_ARGS(&mRtBlitPipelineState))))
		{
			printf("[RT] could not create the debug blit pipeline state\n");
			return;
		}
	}

	mRtTlasSrvPending = true;
	mRtPipelineReady = true;
	printf("[RT] ray tracing pipeline ready (SBT %u records)\n", kRecordCount);
}

void Renderer::releaseRaytracingPipeline()
{
	mRtPipelineReady = false;

	if (mRtConstantBuffer)
	{
		mRtConstantBuffer->Unmap(0, nullptr);
		mRtMappedConstants = nullptr;
		mRtConstantBuffer->Release();
		mRtConstantBuffer = nullptr;
	}
	if (mRtSbtBuffer)
	{
		mRtSbtBuffer->Release();
		mRtSbtBuffer = nullptr;
	}
	if (mRtBlitPipelineState)
	{
		mRtBlitPipelineState->Release();
		mRtBlitPipelineState = nullptr;
	}
	if (mRtStateObjectProps)
	{
		mRtStateObjectProps->Release();
		mRtStateObjectProps = nullptr;
	}
	if (mRtStateObject)
	{
		mRtStateObject->Release();
		mRtStateObject = nullptr;
	}
	if (mRtRootSignature)
	{
		mRtRootSignature->Release();
		mRtRootSignature = nullptr;
	}
}

void Renderer::dispatchRaytracingDebug()
{
	if (!mRtPipelineReady || !mCommandList4)
	{
		return;
	}

	const UINT increment = mCbvSrvDescriptorSize;
	const D3D12_GPU_DESCRIPTOR_HANDLE heapStart = mRtHeap->GetGPUDescriptorHandleForHeapStart();


	memcpy(mRtMappedConstants, &mRtCamera, sizeof(mRtCamera));

	if (mRtOutputState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
	{
		D3D12_RESOURCE_BARRIER toUav = {};
		toUav.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		toUav.Transition.pResource = mRtOutputTexture;
		toUav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		toUav.Transition.StateBefore = mRtOutputState;
		toUav.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		mCommandList->ResourceBarrier(1, &toUav);
		mRtOutputState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	}

	ID3D12DescriptorHeap* heaps[] = {mRtHeap};
	mCommandList->SetDescriptorHeaps(_countof(heaps), heaps);

	D3D12_GPU_DESCRIPTOR_HANDLE tlasHandle = heapStart;
	D3D12_GPU_DESCRIPTOR_HANDLE outputUav = heapStart;
	outputUav.ptr += increment;
	D3D12_GPU_DESCRIPTOR_HANDLE outputSrv = heapStart;
	outputSrv.ptr += 2 * increment;

	mCommandList4->SetComputeRootSignature(mRtRootSignature);
	mCommandList4->SetComputeRootConstantBufferView(0, mRtConstantBuffer->GetGPUVirtualAddress());
	mCommandList4->SetComputeRootShaderResourceView(1, mTlas.GetGpuAddress());
	mCommandList4->SetComputeRootDescriptorTable(2, outputUav);
	mCommandList4->SetPipelineState1(mRtStateObject);

	D3D12_DISPATCH_RAYS_DESC dispatch = {};
	dispatch.RayGenerationShaderRecord.StartAddress = mRtRayGenAddress;
	dispatch.RayGenerationShaderRecord.SizeInBytes = kShaderRecordStride;
	dispatch.MissShaderTable.StartAddress = mRtMissAddress;
	dispatch.MissShaderTable.SizeInBytes = kShaderRecordStride;
	dispatch.MissShaderTable.StrideInBytes = kShaderRecordStride;
	dispatch.HitGroupTable.StartAddress = mRtHitGroupAddress;
	dispatch.HitGroupTable.SizeInBytes = kShaderRecordStride;
	dispatch.HitGroupTable.StrideInBytes = kShaderRecordStride;
	dispatch.Width = mWidth;
	dispatch.Height = mHeight;
	dispatch.Depth = 1;

	mCommandList4->DispatchRays(&dispatch);

	D3D12_RESOURCE_BARRIER toShaderResource = {};
	toShaderResource.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	toShaderResource.Transition.pResource = mRtOutputTexture;
	toShaderResource.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	toShaderResource.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	toShaderResource.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	mCommandList->ResourceBarrier(1, &toShaderResource);
	mRtOutputState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	// Blend the hit-distance image over the HDR scene target.
	D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv(mRtvHeap->GetCPUDescriptorHandleForHeapStart());
	hdrRtv.ptr += static_cast<SIZE_T>(backbufferCount) * mRtvDescriptorSize;
	mCommandList->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
	mCommandList->SetPipelineState(mRtBlitPipelineState);
	mCommandList->SetGraphicsRootSignature(mTonemapRootSignature);
	mCommandList->SetGraphicsRootDescriptorTable(0, outputSrv);
	mCommandList->DrawInstanced(3, 1, 0, 0);
}
