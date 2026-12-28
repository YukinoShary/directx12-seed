#include "Renderer.h"

#include <cstring>
#include <d3dcompiler.h>
#include <DDSTextureLoader.h>
#include <fstream>

#include <ResourceUploadBatch.h>

#pragma comment(lib, "d3dcompiler.lib")

// Helper functions

inline void ThrowIfFailed(HRESULT hr)
{
    if (FAILED(hr))
    {
        throw std::exception();
    }
}

// Renderer

Renderer::Renderer(xwin::Window& window)
{
    mWindow = &window;

    // Initialization
    mFactory = nullptr;
    mAdapter = nullptr;
#if defined(_DEBUG)
    mDebugController = nullptr;
#endif
    mDevice = nullptr;
    mCommandQueue = nullptr;
    mCommandAllocator = nullptr;
    mCommandList = nullptr;
    mSwapchain = nullptr;

    // Resources
    mUniformBuffer = nullptr;
    mMaterialBuffer = nullptr;
    mUniformBufferHeap = nullptr;
    mSphereBaseIndex = 0;
    mMappedUniformBuffer = nullptr;
    mMappedMaterialBuffer = nullptr;
    mMappedLightBuffer = nullptr;

    mRootSignature = nullptr;
    mPipelineState = nullptr;
    mTransparentPipelineState = nullptr;
    mDepthOnlyPipelineState = nullptr;
    mSkyPipelineState = nullptr;
    mWaterRootSignature = nullptr;
    mWaterPipelineState = nullptr;
    mGlassPipelineState = nullptr;
    mGlassIndexCount = 0;

    mHdrTarget = nullptr;
    mHdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    mReflectionTarget = nullptr;
    mReflectionState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    mTonemapHeap = nullptr;
    mTonemapRootSignature = nullptr;
    mTonemapPipelineState = nullptr;

    // Ray tracing probe (stage 0)
    mDevice5 = nullptr;
    mCommandList4 = nullptr;
    mRaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    mRaytracingSupported = false;


    // Current Frame
    mRtvHeap = nullptr;
    mDsvHeap = nullptr;
    mDepthStencil = nullptr;
    for (size_t i = 0; i < backbufferCount; ++i)
    {
        mRenderTargets[i] = nullptr;
    }
    // Sync
    mFence = nullptr;

    initializeAPI(window);
    initializeResources();
    tStart = std::chrono::high_resolution_clock::now();
}

Renderer::~Renderer()
{
    if (mSwapchain != nullptr)
    {
        mSwapchain->SetFullscreenState(false, nullptr);
        mSwapchain->Release();
        mSwapchain = nullptr;
    }

    destroyCommands();
    destroyFrameBuffer();
    destroyResources();
    destroyAPI();
}

void Renderer::initializeAPI(xwin::Window& window)
{
    // The renderer needs the window when resizing the swapchain
    mWindow = &window;

    // Create Factory

    UINT dxgiFactoryFlags = 0;
#if defined(_DEBUG)
    ID3D12Debug* debugController;
    ThrowIfFailed(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController)));
    ThrowIfFailed(
        debugController->QueryInterface(IID_PPV_ARGS(&mDebugController)));
    mDebugController->EnableDebugLayer();
    mDebugController->SetEnableGPUBasedValidation(true);

    dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;

    debugController->Release();
    debugController = nullptr;

#endif
    ThrowIfFailed(
        CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(&mFactory)));

    // Create Adapter

    for (UINT adapterIndex = 0; DXGI_ERROR_NOT_FOUND != mFactory->EnumAdapters1(adapterIndex, &mAdapter); ++adapterIndex)
    {
        DXGI_ADAPTER_DESC1 desc;
        mAdapter->GetDesc1(&desc);

        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        {
            // Don't select the Basic Render Driver adapter.
            continue;
        }

        // Check to see if the adapter supports Direct3D 12, but don't create
        // the actual device yet.
        if (SUCCEEDED(D3D12CreateDevice(mAdapter, D3D_FEATURE_LEVEL_12_0,
                                        _uuidof(ID3D12Device), nullptr)))
        {
            printf("Direct3D 12 compatible adapter found: %ls, Dedicated Video Memory: %llu MB\n",
                        desc.Description, desc.DedicatedVideoMemory / (1024 * 1024));
            break;
        }

        // We won't use this adapter, so release it
        mAdapter->Release();
    }

    // Create Device
    ID3D12Device* pDev = nullptr;
    ThrowIfFailed(D3D12CreateDevice(mAdapter, D3D_FEATURE_LEVEL_12_0,
                                    IID_PPV_ARGS(&mDevice)));

    mDevice->SetName(L"Hello Triangle Device");

#if defined(_DEBUG)
    // Get debug device
    ThrowIfFailed(mDevice->QueryInterface(&mDebugDevice));
#endif

    // Create Command Queue
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

    ThrowIfFailed(
        mDevice->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&mCommandQueue)));

    // Create Command Allocator
    ThrowIfFailed(mDevice->CreateCommandAllocator(
        D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&mCommandAllocator)));
     
    // Sync
    ThrowIfFailed(
        mDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mFence)));
    mFenceValue = 0;
    mFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (mFenceEvent == nullptr)
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()));
    }

    // Create Swapchain
    const xwin::WindowDesc wdesc = window.getDesc();
    resize(wdesc.width, wdesc.height);
}

void Renderer::destroyAPI()
{
    if (mFence)
    {
        mFence->Release();
        mFence = nullptr;
    }

    if (mCommandAllocator)
    {
        ThrowIfFailed(mCommandAllocator->Reset());
        mCommandAllocator->Release();
        mCommandAllocator = nullptr;
    }

    if (mCommandQueue)
    {
        mCommandQueue->Release();
        mCommandQueue = nullptr;
    }

    if (mDevice5)
    {
        mDevice5->Release();
        mDevice5 = nullptr;
    }

    if (mDevice)
    {
        mDevice->Release();
        mDevice = nullptr;
    }

    if (mAdapter)
    {
        mAdapter->Release();
        mAdapter = nullptr;
    }

    if (mFactory)
    {
        mFactory->Release();
        mFactory = nullptr;
    }

#if defined(_DEBUG)
    if (mDebugController)
    {
        mDebugController->Release();
        mDebugController = nullptr;
    }

    D3D12_RLDO_FLAGS flags =
        D3D12_RLDO_SUMMARY | D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL;

    if (mDebugDevice)
    {
        mDebugDevice->ReportLiveDeviceObjects(flags);
        mDebugDevice->Release();
        mDebugDevice = nullptr;
    }
#endif
}

void Renderer::initFrameBuffer()
{
    mCurrentBuffer = mSwapchain->GetCurrentBackBufferIndex();

    // Create descriptor heaps.
    {
        // Describe and create a render target view (RTV) descriptor heap.
        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
        // back buffers + HDR scene target + water reflection target
        rtvHeapDesc.NumDescriptors = backbufferCount + 2;
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        ThrowIfFailed(mDevice->CreateDescriptorHeap(&rtvHeapDesc,
                                                    IID_PPV_ARGS(&mRtvHeap)));

        mRtvDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

        D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc = {};
        dsvHeapDesc.NumDescriptors = 1;
        dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        dsvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        ThrowIfFailed(mDevice->CreateDescriptorHeap(&dsvHeapDesc,
                                                    IID_PPV_ARGS(&mDsvHeap)));
    }

    // Create frame resources.
    {
        D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle(
            mRtvHeap->GetCPUDescriptorHandleForHeapStart());

        // Create a RTV for each frame.
        for (UINT n = 0; n < backbufferCount; n++)
        {
            ThrowIfFailed(
                mSwapchain->GetBuffer(n, IID_PPV_ARGS(&mRenderTargets[n])));
            mDevice->CreateRenderTargetView(mRenderTargets[n], nullptr,
                                            rtvHandle);
            rtvHandle.ptr += (1 * mRtvDescriptorSize);
        }

        // ---- HDR scene target (linear space) ----
        D3D12_RESOURCE_DESC hdrDesc = {};
        hdrDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        hdrDesc.Alignment = 0;
        hdrDesc.Width = mWidth;
        hdrDesc.Height = mHeight;
        hdrDesc.DepthOrArraySize = 1;
        hdrDesc.MipLevels = 1;
        hdrDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdrDesc.SampleDesc.Count = 1;
        hdrDesc.SampleDesc.Quality = 0;
        hdrDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        hdrDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE hdrClear = {};
        hdrClear.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdrClear.Color[0] = 0.046f;
        hdrClear.Color[1] = 0.046f;
        hdrClear.Color[2] = 0.046f;
        hdrClear.Color[3] = 1.0f;

        D3D12_HEAP_PROPERTIES hdrHeapProps = {};
        hdrHeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
        hdrHeapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        hdrHeapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        hdrHeapProps.CreationNodeMask = 1;
        hdrHeapProps.VisibleNodeMask = 1;

        ThrowIfFailed(mDevice->CreateCommittedResource(
            &hdrHeapProps, D3D12_HEAP_FLAG_NONE, &hdrDesc,
            D3D12_RESOURCE_STATE_RENDER_TARGET, &hdrClear,
            IID_PPV_ARGS(&mHdrTarget)));
        mHdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;

        D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv(
            mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        hdrRtv.ptr += static_cast<SIZE_T>(backbufferCount) * mRtvDescriptorSize;
        mDevice->CreateRenderTargetView(mHdrTarget, nullptr, hdrRtv);

        // ---- Planar reflection target for the water surface ----
        // Same size and format as the HDR target. Rendered before the main pass with the
        // world mirrored across the water plane, then sampled by the water shader.
        D3D12_RESOURCE_DESC reflectionDesc = hdrDesc;
        D3D12_HEAP_PROPERTIES reflectionHeapProps = hdrHeapProps;
        ThrowIfFailed(mDevice->CreateCommittedResource(
            &reflectionHeapProps, D3D12_HEAP_FLAG_NONE, &reflectionDesc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&mReflectionTarget)));
        mReflectionState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        D3D12_CPU_DESCRIPTOR_HANDLE reflectionRtv(
            mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        reflectionRtv.ptr +=
            static_cast<SIZE_T>(backbufferCount + 1) * mRtvDescriptorSize;
        mDevice->CreateRenderTargetView(mReflectionTarget, nullptr, reflectionRtv);

        D3D12_DESCRIPTOR_HEAP_DESC tonemapHeapDesc = {};
        // 0: HDR resolve source, 1: water reflection source
        tonemapHeapDesc.NumDescriptors = 2;
        tonemapHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        tonemapHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ThrowIfFailed(mDevice->CreateDescriptorHeap(&tonemapHeapDesc,
                                                    IID_PPV_ARGS(&mTonemapHeap)));

        D3D12_SHADER_RESOURCE_VIEW_DESC hdrSrvDesc = {};
        hdrSrvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdrSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        hdrSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        hdrSrvDesc.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE hdrSrvHandle =
            mTonemapHeap->GetCPUDescriptorHandleForHeapStart();
        mDevice->CreateShaderResourceView(mHdrTarget, &hdrSrvDesc, hdrSrvHandle);

        D3D12_CPU_DESCRIPTOR_HANDLE reflectionSrvHandle = hdrSrvHandle;
        reflectionSrvHandle.ptr += mDevice->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        mDevice->CreateShaderResourceView(mReflectionTarget, &hdrSrvDesc,
                                          reflectionSrvHandle);


        D3D12_RESOURCE_DESC depthDesc = {};
        depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        depthDesc.Alignment = 0;
        depthDesc.Width = mWidth;
        depthDesc.Height = mHeight;
        depthDesc.DepthOrArraySize = 1;
        depthDesc.MipLevels = 1;
        depthDesc.Format = DXGI_FORMAT_D32_FLOAT;
        depthDesc.SampleDesc.Count = 1;
        depthDesc.SampleDesc.Quality = 0;
        depthDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE depthOptimizedClearValue = {};
        depthOptimizedClearValue.Format = DXGI_FORMAT_D32_FLOAT;
        depthOptimizedClearValue.DepthStencil.Depth = 1.0f;
        depthOptimizedClearValue.DepthStencil.Stencil = 0;

        D3D12_HEAP_PROPERTIES depthHeapProps = {};
        depthHeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
        depthHeapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        depthHeapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        depthHeapProps.CreationNodeMask = 1;
        depthHeapProps.VisibleNodeMask = 1;

        ThrowIfFailed(mDevice->CreateCommittedResource(
            &depthHeapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
            D3D12_RESOURCE_STATE_DEPTH_WRITE, &depthOptimizedClearValue,
            IID_PPV_ARGS(&mDepthStencil)));

        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dsvDesc.Flags = D3D12_DSV_FLAG_NONE;
        mDevice->CreateDepthStencilView(
            mDepthStencil, &dsvDesc,
            mDsvHeap->GetCPUDescriptorHandleForHeapStart());
    }
}

void Renderer::destroyFrameBuffer()
{
    for (size_t i = 0; i < backbufferCount; ++i)
    {
        if (mRenderTargets[i])
        {
            mRenderTargets[i]->Release();
            mRenderTargets[i] = 0;
        }
    }
    if (mRtvHeap)
    {
        mRtvHeap->Release();
        mRtvHeap = nullptr;
    }
    if (mDepthStencil)
    {
        mDepthStencil->Release();
        mDepthStencil = nullptr;
    }
    if (mDsvHeap)
    {
        mDsvHeap->Release();
        mDsvHeap = nullptr;
    }
    if (mTonemapHeap)
    {
        mTonemapHeap->Release();
        mTonemapHeap = nullptr;
    }
    if (mHdrTarget)
    {
        mHdrTarget->Release();
        mHdrTarget = nullptr;
    }
    if (mReflectionTarget)
    {
        mReflectionTarget->Release();
        mReflectionTarget = nullptr;
    }

}

void Renderer::initializeResources()
{
    // Create the root signature.
    {
        D3D12_FEATURE_DATA_ROOT_SIGNATURE featureData = {};
        featureData.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;

        if (FAILED(mDevice->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE,
                                                &featureData,
                                                sizeof(featureData))))
        {
            featureData.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_0;
        }

        D3D12_DESCRIPTOR_RANGE1 srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;
        srvRange.RegisterSpace = 0;
        srvRange.OffsetInDescriptorsFromTableStart = 0;
        srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;

        // MMD sphere map (add / multiply) lives at t1.
        D3D12_DESCRIPTOR_RANGE1 sphereRange = {};
        sphereRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        sphereRange.NumDescriptors = 1;
        sphereRange.BaseShaderRegister = 1;
        sphereRange.RegisterSpace = 0;
        sphereRange.OffsetInDescriptorsFromTableStart = 0;
        sphereRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;

        // Baked AO map lives at t2.
        D3D12_DESCRIPTOR_RANGE1 aoRange = {};
        aoRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        aoRange.NumDescriptors = 1;
        aoRange.BaseShaderRegister = 2;
        aoRange.RegisterSpace = 0;
        aoRange.OffsetInDescriptorsFromTableStart = 0;
        aoRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;

        D3D12_STATIC_SAMPLER_DESC samplerDesc = {};
        samplerDesc.Filter = D3D12_FILTER_ANISOTROPIC;
        samplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.MipLODBias = 0.0f;
        samplerDesc.MaxAnisotropy = 16;
        samplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        samplerDesc.MinLOD = 0.0f;
        samplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
        samplerDesc.ShaderRegister = 0;
        samplerDesc.RegisterSpace = 0;
        samplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_PARAMETER1 rootParameters[8] = {};
        rootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rootParameters[0].Descriptor.ShaderRegister = 0;
        rootParameters[0].Descriptor.RegisterSpace = 0;
        rootParameters[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        rootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[1].Descriptor.ShaderRegister = 1;
        rootParameters[1].Descriptor.RegisterSpace = 0;
        rootParameters[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        rootParameters[2].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[2].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[2].DescriptorTable.pDescriptorRanges = &srvRange;

        rootParameters[3].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[3].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[3].DescriptorTable.pDescriptorRanges = &sphereRange;

        rootParameters[4].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[4].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[4].DescriptorTable.pDescriptorRanges = &aoRange;

        // Dynamic spotlight buffer (SpotLightConfig::Output), read as StructuredBuffer<t3>.
        rootParameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        rootParameters[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[5].Descriptor.ShaderRegister = 3;
        rootParameters[5].Descriptor.RegisterSpace = 0;
        rootParameters[5].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        // Linearized resolved AO/GI target (RGB = GI, A = AO), read as a
        // StructuredBuffer<float4> through a root SRV at t4.
        rootParameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        rootParameters[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[6].Descriptor.ShaderRegister = 4;
        rootParameters[6].Descriptor.RegisterSpace = 0;
        rootParameters[6].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        // Linearized ray-traced shadow visibility, read as StructuredBuffer<float> at t5.
        rootParameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        rootParameters[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[7].Descriptor.ShaderRegister = 5;
        rootParameters[7].Descriptor.RegisterSpace = 0;
        rootParameters[7].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rootSignatureDesc;
        rootSignatureDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rootSignatureDesc.Desc_1_1.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        rootSignatureDesc.Desc_1_1.NumParameters = _countof(rootParameters);
        rootSignatureDesc.Desc_1_1.pParameters = rootParameters;
        rootSignatureDesc.Desc_1_1.NumStaticSamplers = 1;
        rootSignatureDesc.Desc_1_1.pStaticSamplers = &samplerDesc;

        ID3DBlob* signature = nullptr;
        ID3DBlob* error = nullptr;
        ThrowIfFailed(D3D12SerializeVersionedRootSignature(
            &rootSignatureDesc, &signature, &error));
        ThrowIfFailed(mDevice->CreateRootSignature(
            0, signature->GetBufferPointer(), signature->GetBufferSize(),
            IID_PPV_ARGS(&mRootSignature)));
        if (signature)
        {
            signature->Release();
        }
        if (error)
        {
            error->Release();
        }
    }

    // The toon material json has to be read first: it lists the MMD sphere maps that the
    // model loader appends to its texture heap.
    if (!mToonMaterials.LoadFromFile("assets\\Luna_End.materials.json"))
    {
        std::cerr << "Toon materials json not loaded, using default shading\n";
    }

    std::vector<std::wstring> sphereTextures;
    for (const auto& mat : mToonMaterials.All())
    {
        if (mat.sphereDds.empty())
        {
            continue;
        }
        const std::wstring wideName(mat.sphereDds.begin(), mat.sphereDds.end());
        if (std::find(sphereTextures.begin(), sphereTextures.end(), wideName) == sphereTextures.end())
        {
            sphereTextures.push_back(wideName);
        }
    }

    // Load SDKMESH before creating the PSO so its vertex declaration is available.
    constexpr float kModelYOffset = -0.8f;
    if (!mModel.LoadFromFile(mDevice, mCommandQueue, L"assets\\Luna_End.sdkmesh",
                             kModelYOffset, sphereTextures))
    {
        throw std::runtime_error("Failed to load SDKMESH model");
    }

    // ---- Water ground plane ------------------------------------------------------
    // A single large quad living in the model's local space at y = 0, so the model's world
    // transform (Z mirror + Y offset) also positions it at the character's feet. The same
    // vertices feed both the rasterizer and the ground BLAS.
    {
        const float e = kGroundHalfExtent;
        const GroundVertex vertices[kGroundVertexCount] = {
            {{-e, 0.0f, -e}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}},
            {{-e, 0.0f,  e}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}},
            {{ e, 0.0f,  e}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}},
            {{ e, 0.0f, -e}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}},
        };
        const UINT16 indices[kGroundIndexCount] = {0, 1, 2, 0, 2, 3};

        const UINT64 vertexBytes = sizeof(vertices);
        const UINT64 indexBytes = sizeof(indices);

        mGroundVertexBuffer = AccelerationStructure::CreateGpuBuffer(
            mDevice, vertexBytes, D3D12_RESOURCE_FLAG_NONE,
            D3D12_RESOURCE_STATE_COMMON, L"Ground vertex buffer");
        mGroundIndexBuffer = AccelerationStructure::CreateGpuBuffer(
            mDevice, indexBytes, D3D12_RESOURCE_FLAG_NONE,
            D3D12_RESOURCE_STATE_COMMON, L"Ground index buffer");
        if (!mGroundVertexBuffer || !mGroundIndexBuffer)
        {
            throw std::runtime_error("Failed to create ground plane buffers");
        }

        DirectX::ResourceUploadBatch upload(mDevice);
        upload.Begin();

        D3D12_SUBRESOURCE_DATA vertexData = {};
        vertexData.pData = vertices;
        vertexData.RowPitch = vertexBytes;
        vertexData.SlicePitch = vertexBytes;
        upload.Upload(mGroundVertexBuffer.get(), 0, &vertexData, 1);

        D3D12_SUBRESOURCE_DATA indexData = {};
        indexData.pData = indices;
        indexData.RowPitch = indexBytes;
        indexData.SlicePitch = indexBytes;
        upload.Upload(mGroundIndexBuffer.get(), 0, &indexData, 1);

        auto finished = upload.End(mCommandQueue);
        finished.wait();
    }

    // ---- JSON configs (spotlight and glass wall are deliberately separate files) ----
    if (!mLightConfig.LoadFromJson("config\\spotlight.json"))
    {
        std::cerr << "[Light] config\\spotlight.json not loaded, using defaults\n";
    }
    if (!mGlassWall.LoadConfigFromJson("config\\glasswall.json"))
    {
        std::cerr << "[GlassWall] config\\glasswall.json not loaded, using defaults\n";
    }

    // One-element linear visibility fallback; the model shader loads this when ray-traced
    // shadows are unavailable instead of reading an unbound root SRV.
    {
        mShadowVisibilityFallback = AccelerationStructure::CreateGpuBuffer(
            mDevice, 16u, D3D12_RESOURCE_FLAG_NONE,
            D3D12_RESOURCE_STATE_GENERIC_READ, L"Shadow visibility fallback",
            D3D12_HEAP_TYPE_UPLOAD);
        if (!mShadowVisibilityFallback)
        {
            throw std::runtime_error("Failed to create shadow visibility fallback buffer");
        }
        void* mapped = nullptr;
        const D3D12_RANGE readRange = {0, 0};
        ThrowIfFailed(mShadowVisibilityFallback->Map(0, &readRange, &mapped));
        const float one = 1.0f;
        memcpy(mapped, &one, sizeof(one));
        mShadowVisibilityFallback->Unmap(0, nullptr);
    }

    // ---- Dynamic spotlight data: CPU upload buffer, read as StructuredBuffer<t3> ----
    {
        mLightBuffer = AccelerationStructure::CreateGpuBuffer(
            mDevice, sizeof(SpotLightConfig::Output), D3D12_RESOURCE_FLAG_NONE,
            D3D12_RESOURCE_STATE_GENERIC_READ, L"Spotlight output",
            D3D12_HEAP_TYPE_UPLOAD);
        if (!mLightBuffer)
        {
            throw std::runtime_error("Failed to create spotlight output buffer");
        }
        D3D12_RANGE readRange = {0, 0};
        ThrowIfFailed(mLightBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedLightBuffer)));
        memcpy(mMappedLightBuffer, &mLightConfig.GetOutput(),
            sizeof(SpotLightConfig::Output));
    }

    // ---- Glass wall vertex/index buffers ----
    {
        const std::vector<GlassWall::Vertex>& glassVertices = mGlassWall.GetVertices();
        const std::vector<uint16_t>& glassIndices = mGlassWall.GetIndices();
        mGlassIndexCount = static_cast<UINT>(glassIndices.size());
        if (!glassVertices.empty() && !glassIndices.empty())
        {
            const UINT64 vertexBytes =
                static_cast<UINT64>(glassVertices.size()) * sizeof(GlassWall::Vertex);
            const UINT64 indexBytes =
                static_cast<UINT64>(glassIndices.size()) * sizeof(uint16_t);

            mGlassVertexBuffer = AccelerationStructure::CreateGpuBuffer(
                mDevice, vertexBytes, D3D12_RESOURCE_FLAG_NONE,
                D3D12_RESOURCE_STATE_COMMON, L"Glass vertex buffer");
            mGlassIndexBuffer = AccelerationStructure::CreateGpuBuffer(
                mDevice, indexBytes, D3D12_RESOURCE_FLAG_NONE,
                D3D12_RESOURCE_STATE_COMMON, L"Glass index buffer");
            if (!mGlassVertexBuffer || !mGlassIndexBuffer)
            {
                throw std::runtime_error("Failed to create glass wall buffers");
            }

            DirectX::ResourceUploadBatch upload(mDevice);
            upload.Begin();
            D3D12_SUBRESOURCE_DATA vertexData = {};
            vertexData.pData = glassVertices.data();
            vertexData.RowPitch = vertexBytes;
            vertexData.SlicePitch = vertexBytes;
            upload.Upload(mGlassVertexBuffer.get(), 0, &vertexData, 1);
            D3D12_SUBRESOURCE_DATA indexData = {};
            indexData.pData = glassIndices.data();
            indexData.RowPitch = indexBytes;
            indexData.SlicePitch = indexBytes;
            upload.Upload(mGlassIndexBuffer.get(), 0, &indexData, 1);
            auto finished = upload.End(mCommandQueue);
            finished.wait();
        }
    }

    // Create the pipeline state, which includes compiling and loading shaders.
    {
        ID3DBlob* vertexShader = nullptr;
        ID3DBlob* pixelShader = nullptr;
        ID3DBlob* errors = nullptr;

#if defined(_DEBUG)
        UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        UINT compileFlags = 0;
#endif

        std::string path = "";
        char pBuf[1024];

        _getcwd(pBuf, 1024);
        path = pBuf;
        path += "\\";
        std::wstring wpath = std::wstring(path.begin(), path.end());
        std::wstring vertPath = wpath + L"shaders\\model_lit.vert.hlsl";
        std::wstring fragPath = wpath + L"shaders\\model_lit.frag.hlsl";

        auto checkCompile = [&errors](HRESULT hr)
        {
            if (FAILED(hr) && errors)
            {
                OutputDebugStringA(
                    static_cast<const char*>(errors->GetBufferPointer()));
            }
            ThrowIfFailed(hr);
        };

        checkCompile(D3DCompileFromFile(vertPath.c_str(), nullptr, nullptr,
                                        "main", "vs_5_0", compileFlags, 0,
                                        &vertexShader, &errors));
        checkCompile(D3DCompileFromFile(fragPath.c_str(), nullptr, nullptr,
                                        "main", "ps_5_0", compileFlags, 0,
                                        &pixelShader, &errors));

        std::vector<D3D12_INPUT_ELEMENT_DESC> inputElementDescs;
        const DirectX::Model* model = mModel.Get();
        const DirectX::ModelMeshPart* firstPart = nullptr;

        if (model)
        {
            for (const auto& mesh : model->meshes)
            {
                if (!mesh)
                {
                    continue;
                }

                if (!mesh->opaqueMeshParts.empty())
                {
                    firstPart = mesh->opaqueMeshParts.front().get();
                }
                else if (!mesh->alphaMeshParts.empty())
                {
                    firstPart = mesh->alphaMeshParts.front().get();
                }

                if (firstPart)
                {
                    break;
                }
            }
        }

        if (firstPart && firstPart->vbDecl)
        {
            for (const auto& sourceElement : *firstPart->vbDecl)
            {
                if (!sourceElement.SemanticName)
                {
                    continue;
                }

                const bool isPosition =
                    strcmp(sourceElement.SemanticName, "POSITION") == 0 ||
                    strcmp(sourceElement.SemanticName, "SV_Position") == 0;
                const bool isNormal =
                    strcmp(sourceElement.SemanticName, "NORMAL") == 0;
                const bool isTexcoord =
                    strcmp(sourceElement.SemanticName, "TEXCOORD") == 0;

                if (!isPosition && !isNormal && !isTexcoord)
                {
                    continue;
                }

                D3D12_INPUT_ELEMENT_DESC element = sourceElement;
                if (isPosition)
                {
                    element.SemanticName = "POSITION";
                }
                inputElementDescs.push_back(element);
            }
        }

        if (inputElementDescs.empty())
        {
            inputElementDescs = {
                {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24,
                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        }

        D3D12_HEAP_PROPERTIES heapProps;
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
        heapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        heapProps.CreationNodeMask = 1;
        heapProps.VisibleNodeMask = 1;

        D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
        heapDesc.NumDescriptors = 4;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        ThrowIfFailed(mDevice->CreateDescriptorHeap(&heapDesc,
                                                    IID_PPV_ARGS(&mUniformBufferHeap)));
        mCbvSrvDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        mTextureDescriptorBase = 3;

        // ---- MMD sphere maps (add mode etc.): assets\\<name>.dds, one SRV each ----
        {
            std::vector<std::string> names;
            for (const auto& mat : mToonMaterials.All())
            {
                if (!mat.sphereDds.empty() &&
                    std::find(names.begin(), names.end(), mat.sphereDds) == names.end())
                {
                    names.push_back(mat.sphereDds);
                }
            }

            // The sphere maps were appended to the model texture heap by SdkMeshModel,
            // right after the model's own textures.
            mSphereBaseIndex = static_cast<UINT>(mModel.GetModelTextureCount());
            for (size_t i = 0; i < names.size(); ++i)
            {
                mSphereTextureIndex[names[i]] = static_cast<UINT>(i);
            }
        }

        D3D12_RESOURCE_DESC uboResourceDesc;
        uboResourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        uboResourceDesc.Alignment = 0;
        // Four slots: [0] main model, [1] reflection model, [2] main glass,
        // [3] reflection glass. The glass needs its own model matrix.
        uboResourceDesc.Width = ((sizeof(uboVS) + 255) & ~255) * 4;
        uboResourceDesc.Height = 1;
        uboResourceDesc.DepthOrArraySize = 1;
        uboResourceDesc.MipLevels = 1;
        uboResourceDesc.Format = DXGI_FORMAT_UNKNOWN;
        uboResourceDesc.SampleDesc.Count = 1;
        uboResourceDesc.SampleDesc.Quality = 0;
        uboResourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        uboResourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

        ThrowIfFailed(mDevice->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &uboResourceDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            IID_PPV_ARGS(&mUniformBuffer)));

        D3D12_CONSTANT_BUFFER_VIEW_DESC cbvDesc = {};
        cbvDesc.BufferLocation = mUniformBuffer->GetGPUVirtualAddress();
        cbvDesc.SizeInBytes = (sizeof(uboVS) + 255) & ~255;

        D3D12_CPU_DESCRIPTOR_HANDLE cbvHandle(
            mUniformBufferHeap->GetCPUDescriptorHandleForHeapStart());
        mDevice->CreateConstantBufferView(&cbvDesc, cbvHandle);

        D3D12_RESOURCE_DESC materialResourceDesc;
        materialResourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        materialResourceDesc.Alignment = 0;
        materialResourceDesc.Width = static_cast<UINT64>(kMaterialSlotStride) * kMaterialSlotCount;
        materialResourceDesc.Height = 1;
        materialResourceDesc.DepthOrArraySize = 1;
        materialResourceDesc.MipLevels = 1;
        materialResourceDesc.Format = DXGI_FORMAT_UNKNOWN;
        materialResourceDesc.SampleDesc.Count = 1;
        materialResourceDesc.SampleDesc.Quality = 0;
        materialResourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        materialResourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

        ThrowIfFailed(mDevice->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &materialResourceDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            IID_PPV_ARGS(&mMaterialBuffer)));

        // The material buffer stays persistently mapped; every draw writes its own slot.
        D3D12_RANGE readRange = {0, 0};
        ThrowIfFailed(mMaterialBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedMaterialBuffer)));
        memset(mMappedMaterialBuffer, 0,
               static_cast<size_t>(kMaterialSlotStride) * kMaterialSlotCount);

        memset(&uboVS, 0, sizeof(uboVS));
        ThrowIfFailed(mUniformBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedUniformBuffer)));
        memcpy(mMappedUniformBuffer, &uboVS, sizeof(uboVS));
        mUniformBuffer->Unmap(0, nullptr);

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.InputLayout = {
            inputElementDescs.data(),
            static_cast<UINT>(inputElementDescs.size())};
        psoDesc.pRootSignature = mRootSignature;
        psoDesc.VS = {vertexShader->GetBufferPointer(),
                      vertexShader->GetBufferSize()};
        psoDesc.PS = {pixelShader->GetBufferPointer(),
                      pixelShader->GetBufferSize()};
        D3D12_RASTERIZER_DESC rasterDesc;
        rasterDesc.FillMode = D3D12_FILL_MODE_SOLID;
        rasterDesc.CullMode = D3D12_CULL_MODE_NONE;
        rasterDesc.FrontCounterClockwise = FALSE;
        rasterDesc.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
        rasterDesc.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
        rasterDesc.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
        rasterDesc.DepthClipEnable = TRUE;
        rasterDesc.MultisampleEnable = FALSE;
        rasterDesc.AntialiasedLineEnable = FALSE;
        rasterDesc.ForcedSampleCount = 0;
        rasterDesc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        psoDesc.RasterizerState = rasterDesc;

        D3D12_BLEND_DESC opaqueBlendDesc = {};
        opaqueBlendDesc.AlphaToCoverageEnable = FALSE;
        opaqueBlendDesc.IndependentBlendEnable = FALSE;
        const D3D12_RENDER_TARGET_BLEND_DESC defaultRenderTargetBlendDesc = {
            FALSE,
            FALSE,
            D3D12_BLEND_ONE,
            D3D12_BLEND_ZERO,
            D3D12_BLEND_OP_ADD,
            D3D12_BLEND_ONE,
            D3D12_BLEND_ZERO,
            D3D12_BLEND_OP_ADD,
            D3D12_LOGIC_OP_NOOP,
            D3D12_COLOR_WRITE_ENABLE_ALL,
        };
        for (UINT i = 0; i < D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        {
            opaqueBlendDesc.RenderTarget[i] = defaultRenderTargetBlendDesc;
        }
        psoDesc.BlendState = opaqueBlendDesc;
        D3D12_DEPTH_STENCIL_DESC depthStencilDesc = {};
        depthStencilDesc.DepthEnable = TRUE;
        depthStencilDesc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        depthStencilDesc.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        depthStencilDesc.StencilEnable = FALSE;
        psoDesc.DepthStencilState = depthStencilDesc;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        // The forward pass renders into the linear RGBA16F HDR target.
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        psoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        psoDesc.SampleDesc.Count = 1;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &psoDesc, IID_PPV_ARGS(&mPipelineState)));

        D3D12_GRAPHICS_PIPELINE_STATE_DESC transparentPsoDesc = psoDesc;
        D3D12_BLEND_DESC transparentBlendDesc = opaqueBlendDesc;
        transparentBlendDesc.RenderTarget[0].BlendEnable = TRUE;
        transparentBlendDesc.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
        transparentBlendDesc.RenderTarget[0].DestBlend =
            D3D12_BLEND_INV_SRC_ALPHA;
        transparentBlendDesc.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
        transparentBlendDesc.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
        transparentBlendDesc.RenderTarget[0].DestBlendAlpha =
            D3D12_BLEND_INV_SRC_ALPHA;
        transparentBlendDesc.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
        transparentPsoDesc.BlendState = transparentBlendDesc;

        D3D12_DEPTH_STENCIL_DESC transparentDepthStencilDesc = depthStencilDesc;
        transparentDepthStencilDesc.DepthEnable = TRUE;
        transparentDepthStencilDesc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        // LESS_EQUAL: the translucent pass runs after the depth-only prepass, so it has
        // to accept surfaces whose depth was already written by that prepass.
        transparentDepthStencilDesc.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        transparentPsoDesc.DepthStencilState = transparentDepthStencilDesc;

        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &transparentPsoDesc, IID_PPV_ARGS(&mTransparentPipelineState)));

        // Depth-only prepass for the translucent skirt: writes depth (so the skirt
        // occludes itself and the scene correctly) but no colour.
        D3D12_GRAPHICS_PIPELINE_STATE_DESC depthOnlyPsoDesc = psoDesc;
        D3D12_BLEND_DESC depthOnlyBlendDesc = opaqueBlendDesc;
        for (UINT rt = 0; rt < D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT; ++rt)
        {
            depthOnlyBlendDesc.RenderTarget[rt].RenderTargetWriteMask = 0;
        }
        depthOnlyPsoDesc.BlendState = depthOnlyBlendDesc;
        D3D12_DEPTH_STENCIL_DESC depthOnlyDepthDesc = depthStencilDesc;
        depthOnlyDepthDesc.DepthEnable = TRUE;
        depthOnlyDepthDesc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        depthOnlyDepthDesc.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        depthOnlyPsoDesc.DepthStencilState = depthOnlyDepthDesc;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &depthOnlyPsoDesc, IID_PPV_ARGS(&mDepthOnlyPipelineState)));

        if (vertexShader)
            vertexShader->Release();
        if (pixelShader)
            pixelShader->Release();
        if (errors)
            errors->Release();
    }

    // ---- Tonemap pass: full-screen triangle resolving the HDR target to the back buffer ----
    {
        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errors = nullptr;

        char cwdBuffer[1024] = {};
        _getcwd(cwdBuffer, 1024);
        const std::string basePath = std::string(cwdBuffer) + "\\";
        std::wstring vertPath(basePath.begin(), basePath.end());
        vertPath += L"shaders\\fullscreen.vert.hlsl";
        std::wstring fragPath(basePath.begin(), basePath.end());
        fragPath += L"shaders\\tonemap.frag.hlsl";

#if defined(_DEBUG)
        const UINT tonemapCompileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        const UINT tonemapCompileFlags = 0;
#endif
        ThrowIfFailed(D3DCompileFromFile(vertPath.c_str(), nullptr, nullptr, "main",
                                        "vs_5_0", tonemapCompileFlags, 0, &vsBlob, &errors));
        ThrowIfFailed(D3DCompileFromFile(fragPath.c_str(), nullptr, nullptr, "main",
                                        "ps_5_0", tonemapCompileFlags, 0, &psBlob, &errors));

        D3D12_DESCRIPTOR_RANGE1 srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;
        srvRange.RegisterSpace = 0;
        srvRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER1 param = {};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        param.DescriptorTable.NumDescriptorRanges = 1;
        param.DescriptorTable.pDescriptorRanges = &srvRange;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MipLODBias = 0.0f;
        sampler.MaxAnisotropy = 1;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        sampler.MinLOD = 0.0f;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        rsDesc.Desc_1_1.NumParameters = 1;
        rsDesc.Desc_1_1.pParameters = &param;
        rsDesc.Desc_1_1.NumStaticSamplers = 1;
        rsDesc.Desc_1_1.pStaticSamplers = &sampler;

        ID3DBlob* signature = nullptr;
        ID3DBlob* sigError = nullptr;
        ThrowIfFailed(D3D12SerializeVersionedRootSignature(&rsDesc, &signature, &sigError));
        ThrowIfFailed(mDevice->CreateRootSignature(
            0, signature->GetBufferPointer(), signature->GetBufferSize(),
            IID_PPV_ARGS(&mTonemapRootSignature)));
        signature->Release();
        if (sigError)
        {
            sigError->Release();
        }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC tonemapPsoDesc = {};
        tonemapPsoDesc.pRootSignature = mTonemapRootSignature;
        tonemapPsoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
        tonemapPsoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
        tonemapPsoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        tonemapPsoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        tonemapPsoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        tonemapPsoDesc.RasterizerState.DepthClipEnable = TRUE;
        tonemapPsoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        tonemapPsoDesc.DepthStencilState.DepthEnable = FALSE;
        tonemapPsoDesc.DepthStencilState.StencilEnable = FALSE;
        tonemapPsoDesc.SampleMask = UINT_MAX;
        tonemapPsoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        tonemapPsoDesc.NumRenderTargets = 1;
        tonemapPsoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        tonemapPsoDesc.SampleDesc.Count = 1;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &tonemapPsoDesc, IID_PPV_ARGS(&mTonemapPipelineState)));

        vsBlob->Release();
        psBlob->Release();
        if (errors)
        {
            errors->Release();
        }
    }

    // ---- Sky / moon full-screen pass (fullscreen.vert + sky.frag) ----
    {
        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errors = nullptr;

        char cwdBuffer[1024] = {};
        _getcwd(cwdBuffer, 1024);
        const std::string basePath = std::string(cwdBuffer) + "\\";
        std::wstring vertPath(basePath.begin(), basePath.end());
        vertPath += L"shaders\\fullscreen.vert.hlsl";
        std::wstring fragPath(basePath.begin(), basePath.end());
        fragPath += L"shaders\\sky.frag.hlsl";

#if defined(_DEBUG)
        const UINT skyCompileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        const UINT skyCompileFlags = 0;
#endif
        ThrowIfFailed(D3DCompileFromFile(vertPath.c_str(), nullptr, nullptr, "main",
                                        "vs_5_0", skyCompileFlags, 0, &vsBlob, &errors));
        ThrowIfFailed(D3DCompileFromFile(fragPath.c_str(), nullptr, nullptr, "main",
                                        "ps_5_0", skyCompileFlags, 0, &psBlob, &errors));

        D3D12_GRAPHICS_PIPELINE_STATE_DESC skyPsoDesc = {};
        skyPsoDesc.pRootSignature = mRootSignature;
        skyPsoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
        skyPsoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
        skyPsoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        skyPsoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        skyPsoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        skyPsoDesc.RasterizerState.DepthClipEnable = TRUE;
        skyPsoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        skyPsoDesc.DepthStencilState.DepthEnable = FALSE;
        skyPsoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        skyPsoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        skyPsoDesc.DepthStencilState.StencilEnable = FALSE;
        skyPsoDesc.SampleMask = UINT_MAX;
        skyPsoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        skyPsoDesc.NumRenderTargets = 1;
        skyPsoDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        skyPsoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        skyPsoDesc.SampleDesc.Count = 1;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &skyPsoDesc, IID_PPV_ARGS(&mSkyPipelineState)));

        vsBlob->Release();
        psBlob->Release();
        if (errors)
        {
            errors->Release();
        }
    }

    // ---- Water ground pass: model vertex shader + water.frag ----
    {
        // Root signature: b0 = SceneCB, t0 = planar reflection, s0 = clamp sampler.
        D3D12_DESCRIPTOR_RANGE1 srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;
        srvRange.RegisterSpace = 0;
        srvRange.OffsetInDescriptorsFromTableStart = 0;
        srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;

        D3D12_ROOT_PARAMETER1 rootParameters[2] = {};
        rootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rootParameters[0].Descriptor.ShaderRegister = 0;
        rootParameters[0].Descriptor.RegisterSpace = 0;
        rootParameters[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        rootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[1].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[1].DescriptorTable.pDescriptorRanges = &srvRange;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MipLODBias = 0.0f;
        sampler.MaxAnisotropy = 1;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        sampler.MinLOD = 0.0f;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        rsDesc.Desc_1_1.NumParameters = _countof(rootParameters);
        rsDesc.Desc_1_1.pParameters = rootParameters;
        rsDesc.Desc_1_1.NumStaticSamplers = 1;
        rsDesc.Desc_1_1.pStaticSamplers = &sampler;

        ID3DBlob* signature = nullptr;
        ID3DBlob* sigError = nullptr;
        ThrowIfFailed(D3D12SerializeVersionedRootSignature(&rsDesc, &signature, &sigError));
        ThrowIfFailed(mDevice->CreateRootSignature(
            0, signature->GetBufferPointer(), signature->GetBufferSize(),
            IID_PPV_ARGS(&mWaterRootSignature)));
        signature->Release();
        if (sigError)
        {
            sigError->Release();
        }

        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errors = nullptr;
        char cwdBuffer[1024] = {};
        _getcwd(cwdBuffer, 1024);
        const std::string basePath = std::string(cwdBuffer) + "\\";
        std::wstring vertPath(basePath.begin(), basePath.end());
        vertPath += L"shaders\\model_lit.vert.hlsl";
        std::wstring fragPath(basePath.begin(), basePath.end());
        fragPath += L"shaders\\water.frag.hlsl";

#if defined(_DEBUG)
        const UINT waterCompileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        const UINT waterCompileFlags = 0;
#endif
        ThrowIfFailed(D3DCompileFromFile(vertPath.c_str(), nullptr, nullptr, "main",
                                        "vs_5_0", waterCompileFlags, 0, &vsBlob, &errors));
        ThrowIfFailed(D3DCompileFromFile(fragPath.c_str(), nullptr, nullptr, "main",
                                        "ps_5_0", waterCompileFlags, 0, &psBlob, &errors));

        const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC waterPsoDesc = {};
        waterPsoDesc.InputLayout = {inputLayout, _countof(inputLayout)};
        waterPsoDesc.pRootSignature = mWaterRootSignature;
        waterPsoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
        waterPsoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
        waterPsoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        waterPsoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        waterPsoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        waterPsoDesc.RasterizerState.DepthClipEnable = TRUE;
        waterPsoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        waterPsoDesc.DepthStencilState.DepthEnable = TRUE;
        waterPsoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        waterPsoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        waterPsoDesc.DepthStencilState.StencilEnable = FALSE;
        waterPsoDesc.SampleMask = UINT_MAX;
        waterPsoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        waterPsoDesc.NumRenderTargets = 1;
        waterPsoDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        waterPsoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        waterPsoDesc.SampleDesc.Count = 1;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &waterPsoDesc, IID_PPV_ARGS(&mWaterPipelineState)));

        vsBlob->Release();
        psBlob->Release();
        if (errors)
        {
            errors->Release();
        }
    }

    // ---- Glass wall pass: model_lit.vert + glass.frag, alpha blended ----
    {
        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errors = nullptr;
        char cwdBuffer[1024] = {};
        _getcwd(cwdBuffer, 1024);
        const std::string basePath = std::string(cwdBuffer) + "\\";
        std::wstring vertPath(basePath.begin(), basePath.end());
        vertPath += L"shaders\\model_lit.vert.hlsl";
        std::wstring fragPath(basePath.begin(), basePath.end());
        fragPath += L"shaders\\glass.frag.hlsl";

#if defined(_DEBUG)
        const UINT glassCompileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        const UINT glassCompileFlags = 0;
#endif
        ThrowIfFailed(D3DCompileFromFile(vertPath.c_str(), nullptr, nullptr, "main",
                                        "vs_5_0", glassCompileFlags, 0, &vsBlob, &errors));
        ThrowIfFailed(D3DCompileFromFile(fragPath.c_str(), nullptr, nullptr, "main",
                                        "ps_5_0", glassCompileFlags, 0, &psBlob, &errors));

        const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC glassPsoDesc = {};
        glassPsoDesc.InputLayout = {inputLayout, _countof(inputLayout)};
        glassPsoDesc.pRootSignature = mRootSignature;
        glassPsoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
        glassPsoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
        glassPsoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        glassPsoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        glassPsoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        glassPsoDesc.RasterizerState.DepthClipEnable = TRUE;
        glassPsoDesc.BlendState.RenderTarget[0].BlendEnable = TRUE;
        glassPsoDesc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
        glassPsoDesc.BlendState.RenderTarget[0].DestBlend =
            D3D12_BLEND_INV_SRC_ALPHA;
        glassPsoDesc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
        glassPsoDesc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
        glassPsoDesc.BlendState.RenderTarget[0].DestBlendAlpha =
            D3D12_BLEND_INV_SRC_ALPHA;
        glassPsoDesc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
        glassPsoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        glassPsoDesc.DepthStencilState.DepthEnable = TRUE;
        glassPsoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        glassPsoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        glassPsoDesc.DepthStencilState.StencilEnable = FALSE;
        glassPsoDesc.SampleMask = UINT_MAX;
        glassPsoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        glassPsoDesc.NumRenderTargets = 1;
        glassPsoDesc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        glassPsoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        glassPsoDesc.SampleDesc.Count = 1;
        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &glassPsoDesc, IID_PPV_ARGS(&mGlassPipelineState)));

        vsBlob->Release();
        psBlob->Release();
        if (errors)
        {
            errors->Release();
        }
    }

    // ---- Spotlight control-panel overlay (D3D12 immediate-mode quads + GDI font atlas) ----
    {
        char workingDirectory[1024] = {};
        _getcwd(workingDirectory, 1024);
        if (!mUiRenderer.Initialize(mDevice, mCommandQueue,
                std::string(workingDirectory)))
        {
            std::cerr << "[UI] control panel renderer initialization failed\n";
        }
    }

    createCommands();

    queryRaytracingSupport();
    buildAccelerationStructures();

    // Stage 4: ray traced shadows. The pass owns every GPU object it needs and releases
    // them again in its destructor.
    {
        char workingDirectory[1024] = {};
        _getcwd(workingDirectory, 1024);
        mShadowPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
            std::string(workingDirectory));
        mReflectionShadowPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
            std::string(workingDirectory));
        if (mRaytracingSupported)
        {
            mAOGIPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
                std::string(workingDirectory));
            if (mAOGIPass.IsReady() &&
                (!mAOGIPass.CreateAOGITables(mDevice, mModel, mToonMaterials,
                    mTlasInstanceCount, mModelInstanceId) ||
                 !mAOGIPass.CreateAOGIGeometrySrvs(mDevice, mModel)))
            {
                printf("[RT] AO/GI: could not create the geometry tables/SRV descriptors\n");
            }
        }

        // Alpha tested geometry (skirt, hair) must not cast a solid black shadow. The
        // subset order is the same order the BLAS geometries were built in.
        UINT alphaMask = 0;
        UINT alphaCount = 0;
        const std::vector<SdkMeshModel::SubsetGeometry>& subsets = mModel.GetSubsetGeometries();
        for (size_t i = 0; i < subsets.size() && i < 32; ++i)
        {
            if (subsets[i].isAlpha)
            {
                alphaMask |= (1u << i);
                ++alphaCount;
            }
        }
        // One mask per TLAS instance, indexed by InstanceID in the any-hit shader. Only
        // the model has alpha-tested geometry; the ground instance gets an all-zero mask.
        std::vector<UINT> instanceAlphaMasks(
            static_cast<size_t>(mTlasInstanceCount), 0u);
        if (mModelInstanceId < instanceAlphaMasks.size())
        {
            instanceAlphaMasks[mModelInstanceId] = alphaMask;
        }
        mShadowInstanceAlphaMasks = instanceAlphaMasks;
        mShadowPass.SetInstanceAlphaMasks(instanceAlphaMasks);
        mReflectionShadowPass.SetInstanceAlphaMasks(instanceAlphaMasks);
        // Main-view shadow rays need the model and the water. The mirrored-camera resolve
        // must ignore the water: its camera is below the plane, so the water would
        // otherwise occlude every reflected model pixel.
        mShadowPass.SetInstanceMask(0x3u);
        mReflectionShadowPass.SetInstanceMask(0x1u);

        printf("[RT] shadow: %u alpha geometry(s) excluded from shadow casting (instance %u)\n",
               alphaCount, mModelInstanceId);
    }
    // Command lists are created in the recording state, but there is nothing
    // to record yet. The main loop expects it to be closed, so close it now.
    ThrowIfFailed(mCommandList->Close());

    // Create synchronization objects and wait until assets have been uploaded
    // to the GPU.
    {
        mFenceValue = 1;

        // Wait for the command list to execute; we are reusing the same command
        // list in our main loop but for now, we just want to wait for setup to
        // complete before continuing.
        // Signal and increment the fence value.
        const UINT64 fence = mFenceValue;
        ThrowIfFailed(mCommandQueue->Signal(mFence, fence));
        mFenceValue++;

        // Wait until the previous frame is finished.
        if (mFence->GetCompletedValue() < fence)
        {
            ThrowIfFailed(mFence->SetEventOnCompletion(fence, mFenceEvent));
            WaitForSingleObject(mFenceEvent, INFINITE);
        }

        mFrameIndex = mSwapchain->GetCurrentBackBufferIndex();
    }
}

void Renderer::destroyResources()
{
    mShadowPass.Release();
    mReflectionShadowPass.Release();
    mAOGIPass.Release();
    mUiRenderer.Release();
    if (mLightBuffer && mMappedLightBuffer)
    {
        mLightBuffer->Unmap(0, nullptr);
        mMappedLightBuffer = nullptr;
    }
    if (mMaterialBuffer && mMappedMaterialBuffer)
    {
        mMaterialBuffer->Unmap(0, nullptr);
        mMappedMaterialBuffer = nullptr;
    }
    mMappedUniformBuffer = nullptr;

    const auto release = [](auto*& pointer)
    {
        if (pointer)
        {
            pointer->Release();
            pointer = nullptr;
        }
    };
    // Pipeline states and root signatures are plain COM pointers in this renderer.
    release(mPipelineState);
    release(mTransparentPipelineState);
    release(mDepthOnlyPipelineState);
    release(mSkyPipelineState);
    release(mWaterPipelineState);
    release(mGlassPipelineState);
    release(mTonemapPipelineState);
    release(mRootSignature);
    release(mWaterRootSignature);
    release(mTonemapRootSignature);
    release(mUniformBuffer);
    release(mMaterialBuffer);
    release(mUniformBufferHeap);

    // Sync
    if (mFenceEvent)
    {
        CloseHandle(mFenceEvent);
    }

}

void Renderer::createCommands()
{
    // Create the command list.
    ThrowIfFailed(mDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             mCommandAllocator, mPipelineState,
                                             IID_PPV_ARGS(&mCommandList)));
    mCommandList->SetName(L"Hello Triangle Command List");
}

void Renderer::queryRaytracingSupport()
{
    printf("\n=== Ray tracing capability probe (stage 0) ===\n");

    // This machine exposes both an integrated and a discrete adapter, so record which
    // one the device actually landed on: real-time ray tracing needs the discrete one.
    DXGI_ADAPTER_DESC1 adapterDesc = {};
    if (mAdapter != nullptr && SUCCEEDED(mAdapter->GetDesc1(&adapterDesc)))
    {
        printf("[RT] adapter         : %ls (vendor 0x%04X, device 0x%04X)\n",
               adapterDesc.Description, adapterDesc.VendorId, adapterDesc.DeviceId);
    }

    // 1) The DXR entry points live on ID3D12Device5.
    HRESULT hr = mDevice->QueryInterface(IID_PPV_ARGS(&mDevice5));
    if (FAILED(hr))
    {
        mDevice5 = nullptr;
        mRaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
        mRaytracingSupported = false;
        printf("[RT] ID3D12Device5   : unavailable (hr=0x%08X)\n",
               static_cast<unsigned int>(hr));
        printf("[RT] -> ray tracing DISABLED, falling back to rasterization\n");
        return;
    }

    // 2) Hardware tier: 1_0 or 1_1 is required.
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    hr = mDevice5->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5,
                                       sizeof(options5));
    if (FAILED(hr))
    {
        options5.RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    }
    mRaytracingTier = options5.RaytracingTier;

    // Ordered descending so a tier newer than the SDK knows still reads sensibly.
    const char* tierName = "NOT_SUPPORTED";
    if (mRaytracingTier >= D3D12_RAYTRACING_TIER_1_2)
    {
        tierName = "1.2";
    }
    else if (mRaytracingTier >= D3D12_RAYTRACING_TIER_1_1)
    {
        tierName = "1.1";
    }
    else if (mRaytracingTier >= D3D12_RAYTRACING_TIER_1_0)
    {
        tierName = "1.0";
    }

    // 3) Acceleration structure builds need a command list that can reach v4
    //    (BuildRaytracingAccelerationStructure / SetPipelineState1 / DispatchRays).
    hr = mCommandList->QueryInterface(IID_PPV_ARGS(&mCommandList4));
    if (FAILED(hr))
    {
        mCommandList4 = nullptr;
    }

    mRaytracingSupported =
        (mRaytracingTier >= D3D12_RAYTRACING_TIER_1_0) && (mCommandList4 != nullptr);

    printf("[RT] raytracing tier : %s\n", tierName);
    printf("[RT] command list v4 : %s\n",
           mCommandList4 != nullptr ? "available" : "unavailable");
    printf("[RT] -> ray tracing %s\n",
           mRaytracingSupported ? "ENABLED" : "DISABLED, falling back to rasterization");
}

void Renderer::buildAccelerationStructures()
{
    if (!mRaytracingSupported)
    {
        printf("[RT] acceleration structures skipped (ray tracing unavailable)\n");
        return;
    }

    const std::vector<SdkMeshModel::SubsetGeometry>& subsets = mModel.GetSubsetGeometries();
    printf("[RT] building BLAS from %zu subset(s)...\n", subsets.size());

    if (!mBlas.Build(mDevice5, mCommandQueue, subsets))
    {
        printf("[RT] BLAS build FAILED, ray tracing stays disabled\n");
        mRaytracingSupported = false;
        return;
    }

    printf("[RT] BLAS ready: %u geometries, %.2f MB (scratch %.2f MB)\n",
           mBlas.GetGeometryCount(),
           static_cast<double>(mBlas.GetSizeBytes()) / (1024.0 * 1024.0),
           static_cast<double>(mBlas.GetScratchBytes()) / (1024.0 * 1024.0));

    // ---- Ground plane BLAS (water surface) ----
    bool groundRayTracingReady = false;
    if (mGroundVertexBuffer && mGroundIndexBuffer)
    {
        SdkMeshModel::SubsetGeometry groundSubset = {};
        groundSubset.vertexBuffer = mGroundVertexBuffer.get();
        groundSubset.indexBuffer = mGroundIndexBuffer.get();
        groundSubset.vertexAddress = mGroundVertexBuffer->GetGPUVirtualAddress();
        groundSubset.indexAddress = mGroundIndexBuffer->GetGPUVirtualAddress();
        groundSubset.vertexStride = sizeof(GroundVertex);
        groundSubset.vertexCount = kGroundVertexCount;
        groundSubset.vertexOffset = 0;
        groundSubset.startIndex = 0;
        groundSubset.indexCount = kGroundIndexCount;
        groundSubset.indexFormat = DXGI_FORMAT_R16_UINT;
        groundSubset.materialId = 0;
        groundSubset.isAlpha = false;

        std::vector<SdkMeshModel::SubsetGeometry> groundSubsets = {groundSubset};
        if (mGroundBlas.Build(mDevice5, mCommandQueue, groundSubsets))
        {
            groundRayTracingReady = true;
            printf("[RT] ground BLAS ready: %u geometry, %.3f MB\n",
                   mGroundBlas.GetGeometryCount(),
                   static_cast<double>(mGroundBlas.GetSizeBytes()) / (1024.0 * 1024.0));
        }
        else
        {
            printf("[RT] ground BLAS build FAILED, continuing with the model only\n");
        }
    }

    // The TLAS instance transform has to match the rasterizer, including the Z mirror.
    {
        const DirectX::XMMATRIX world =
            DirectX::XMMatrixScaling(1.0f, 1.0f, -1.0f) *
            DirectX::XMMatrixTranslation(0.0f, mModel.GetYOffset(), 0.0f);
        DirectX::XMFLOAT4X4 worldF;
        DirectX::XMStoreFloat4x4(&worldF, world);

        std::vector<TopLevelASInstance> instances;
        TopLevelASInstance modelInstance;
        modelInstance.blasAddress = mBlas.GetGpuAddress();
        modelInstance.worldTransform = worldF;
        modelInstance.instanceID = 0;   // index into the shader's per-instance alpha masks
        modelInstance.instanceMask = 0x1u;
        modelInstance.flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        instances.push_back(modelInstance);

        if (groundRayTracingReady)
        {
            TopLevelASInstance groundInstance;
            groundInstance.blasAddress = mGroundBlas.GetGpuAddress();
            groundInstance.worldTransform = worldF;
            groundInstance.instanceID = 1;
            groundInstance.instanceMask = 0x2u;
            // The water is drawn with culling disabled (and the plane can be seen from
            // either side), so rays must not cull its back faces either.
            groundInstance.flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
            instances.push_back(groundInstance);
        }

        mModelInstanceId = modelInstance.instanceID;
        mTlasInstanceCount = static_cast<UINT>(instances.size());

        if (!mTlas.Build(mDevice5, mCommandQueue, instances))
        {
            printf("[RT] TLAS build FAILED, ray tracing stays disabled\n");
            mRaytracingSupported = false;
            return;
        }
        printf("[RT] TLAS ready: %zu instance(s), %.3f MB\n", instances.size(),
               static_cast<double>(mTlas.GetSizeBytes()) / (1024.0 * 1024.0));
    }
}

void Renderer::setupCommands()
{
    // Command list allocators can only be reset when the associated
    // command lists have finished execution on the GPU; apps should use
    // fences to determine GPU execution progress.
    ThrowIfFailed(mCommandAllocator->Reset());

    // However, when ExecuteCommandList() is called on a particular command
    // list, that command list can then be reset at any time and must be before
    // re-recording.
    ThrowIfFailed(mCommandList->Reset(mCommandAllocator, mPipelineState));
    // The command list resets its IA topology to undefined. Sky/full-screen draws happen
    // before the first model draw, so establish the triangle-list topology up front.
    mCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    // Set necessary state.
    mCommandList->SetGraphicsRootSignature(mRootSignature);
    mCommandList->RSSetViewports(1, &mViewport);
    mCommandList->RSSetScissorRects(1, &mSurfaceSize);

    // The model heap holds the model textures followed by the MMD sphere maps. The
    // resolved AO/GI target is read through a root SRV (StructuredBuffer) at t4 because
    // D3D12 permits only one CBV/SRV/UAV heap to be bound at a time.
    ID3D12DescriptorHeap* texHeap = mModel.GetTextureHeap();
    const bool aoGiAvailable = mRtAOGIEnabled && mAOGIPass.IsReady() &&
        mRaytracingSupported && mTlas.IsValid() && mAOGIPass.HasSceneData();
    // The AO/GI raygen also produces the shared main-view first hit. Its Dispatch requires
    // the shadow pass's alpha-mask buffer, so only advertise the first hit when that pass
    // will actually run this frame.
    const bool aoGiDispatched = aoGiAvailable && mShadowPass.GetInstanceAlphaMasksAddress() != 0;
    auto bindSceneTables = [&]()
    {
        ID3D12DescriptorHeap* baseHeap = texHeap ? texHeap : mUniformBufferHeap;
        ID3D12DescriptorHeap* sceneHeaps[] = { baseHeap };
        mCommandList->SetDescriptorHeaps(_countof(sceneHeaps), sceneHeaps);

        if (texHeap)
        {
            const D3D12_GPU_DESCRIPTOR_HANDLE texStart =
                texHeap->GetGPUDescriptorHandleForHeapStart();
            // Bind valid descriptors to every table the root signature declares; the sky
            // and water passes do not use all of them.
            mCommandList->SetGraphicsRootDescriptorTable(2, texStart);
            mCommandList->SetGraphicsRootDescriptorTable(3, texStart);
            mCommandList->SetGraphicsRootDescriptorTable(4, texStart);
        }
        if (mLightBuffer)
        {
            mCommandList->SetGraphicsRootShaderResourceView(
                5, mLightBuffer->GetGPUVirtualAddress());
        }
        // Bind a valid buffer for t4 here. The main model draw overrides this with the
        // AO/GI resolved buffer only after the ray pass has transitioned it to a shader
        // resource; binding it at the start of the frame would be a state-tracking error.
        mCommandList->SetGraphicsRootShaderResourceView(
            6, mUniformBuffer->GetGPUVirtualAddress());
        mCommandList->SetGraphicsRootShaderResourceView(
            7, mShadowVisibilityFallback->GetGPUVirtualAddress());
    };
    bindSceneTables();

    // Scene constants live in two consecutive 256-byte-aligned slots of the same upload
    // buffer: [0] the main camera, [1] the mirrored camera used by the reflection pass.
    const UINT uboStride = (sizeof(uboVS) + 255u) & ~255u;
    const UINT64 uboAddress = mUniformBuffer->GetGPUVirtualAddress();
    mCommandList->SetGraphicsRootConstantBufferView(0, uboAddress);
    mCommandList->SetGraphicsRootConstantBufferView(
        1, mMaterialBuffer->GetGPUVirtualAddress());

    // Upload the latest spotlight values (edited by the UI) and bind them for this frame.
    if (mMappedLightBuffer && mLightBuffer)
    {
        memcpy(mMappedLightBuffer, &mLightConfig.GetOutput(),
            sizeof(SpotLightConfig::Output));
        mCommandList->SetGraphicsRootShaderResourceView(
            5, mLightBuffer->GetGPUVirtualAddress());
    }

    // Build this frame's control-panel geometry. The vertices are drawn after tonemap.
    mUiRenderer.Begin(static_cast<int>(mWidth), static_cast<int>(mHeight));
    mLightConfig.BuildUi(mUiRenderer, static_cast<int>(mWidth),
        static_cast<int>(mHeight));
    mUiRenderer.End();

    // The sdkmesh was exported mirrored along Z (vertex positions came out as (x, y, -z)
    // of the original PMX), which inverts the model's chirality and makes asymmetric
    // texture regions (the skirt mask) land mirrored. Undo it in the model matrix;
    // for a +-1 diagonal reflection the model matrix is also the correct normal matrix.
    const DirectX::XMMATRIX world =
        DirectX::XMMatrixScaling(1.0f, 1.0f, -1.0f) *
        DirectX::XMMatrixTranslation(0.0f, mModel.GetYOffset(), 0.0f);
    const float cosP = cosf(mCamPitch);
    const DirectX::XMVECTOR pan = DirectX::XMLoadFloat3(&mCamPan);
    const DirectX::XMVECTOR camTarget =
        DirectX::XMVectorAdd(DirectX::XMVectorZero(), pan);
    const DirectX::XMVECTOR camOffset = DirectX::XMVectorScale(
        DirectX::XMVectorSet(cosP * sinf(mCamYaw), sinf(mCamPitch),
                             -cosP * cosf(mCamYaw), 0.0f),
        mCamDistance);
    DirectX::XMVECTOR cameraPositionWS =
        DirectX::XMVectorAdd(camTarget, camOffset);
    // Hard safety net for the orbit-camera constraints: the input handlers already
    // keep the eye above this line, but never let a legacy/edge state render below it.
    {
        DirectX::XMFLOAT3 cameraPosition;
        DirectX::XMStoreFloat3(&cameraPosition, cameraPositionWS);
        const float floorY = cameraFloorY();
        if (cameraPosition.y < floorY)
        {
            cameraPosition.y = floorY;
            cameraPositionWS = DirectX::XMLoadFloat3(&cameraPosition);
        }
    }
    const DirectX::XMMATRIX view = DirectX::XMMatrixLookAtLH(
        cameraPositionWS, camTarget, DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
	const DirectX::XMMATRIX projection = DirectX::XMMatrixPerspectiveFovLH(
		DirectX::XMConvertToRadians(45.0f),
		static_cast<float>(mWidth) / static_cast<float>(mHeight), 0.05f,
		1024.0f);
    // The shadow pass unprojects the same view * projection the rasteriser uses.
    {
        DirectX::XMFLOAT4 eye;
        DirectX::XMStoreFloat4(&eye, cameraPositionWS);
        const float tanHalfFovY = tanf(DirectX::XMConvertToRadians(45.0f) * 0.5f);
        const float aspect = static_cast<float>(mWidth) / static_cast<float>(mHeight);
        DirectX::XMFLOAT4X4 viewProjF;
        DirectX::XMStoreFloat4x4(&viewProjF, DirectX::XMMatrixMultiply(view, projection));
        mShadowPass.SetCamera({eye.x, eye.y, eye.z}, viewProjF,
            tanHalfFovY * aspect, tanHalfFovY);
        mAOGIPass.SetCamera({eye.x, eye.y, eye.z}, viewProjF,
            tanHalfFovY * aspect, tanHalfFovY);
    }

    // Moonlight: cold blue ambient light (also the light AO / GI will operate with) and
    // the direction of the analytic moon disk in the sky pass.
    DirectX::XMFLOAT4 moonDirection = {};
    DirectX::XMStoreFloat4(&moonDirection,
        DirectX::XMVector3Normalize(DirectX::XMVectorSet(0.38f, 0.30f, 0.87f, 0.0f)));
    moonDirection.w = 0.035f;   // angular radius in radians
    const DirectX::XMFLOAT4 moonColor = {0.55f, 0.68f, 1.0f, 0.7f};

    DirectX::XMStoreFloat4x4(&uboVS.modelMatrix, world);
    DirectX::XMStoreFloat4x4(&uboVS.viewMatrix, view);
    DirectX::XMStoreFloat4x4(&uboVS.projectionMatrix, projection);
    DirectX::XMStoreFloat4(&uboVS.cameraPosition, cameraPositionWS);
    uboVS.cameraPosition.w = 1.0f;
    DirectX::XMStoreFloat4x4(&uboVS.invViewProj,
        DirectX::XMMatrixInverse(nullptr, DirectX::XMMatrixMultiply(view, projection)));
    uboVS.moonDirection = moonDirection;
    uboVS.moonColor = moonColor;
    uboVS.skyParams = {mElapsedTime, 0.0f,
        1.0f / static_cast<float>(mWidth), 1.0f / static_cast<float>(mHeight)};
    uboVS.aoGiParams = {aoGiAvailable ? 1.0f : 0.0f, 1.0f, 1.0f,
        static_cast<float>(mWidth)};
    const SpotLightConfig::Output& shadowLight = mLightConfig.GetOutput();
    const bool mainShadowVisibilityAvailable =
        mRtShadowsEnabled && mShadowPass.IsReady() && mTlas.IsValid();
    const bool reflectionShadowVisibilityAvailable =
        mRtShadowsEnabled && mReflectionShadowPass.IsReady() && mTlas.IsValid();
    uboVS.shadowParams = {mainShadowVisibilityAvailable ? 1.0f : 0.0f,
        shadowLight.shadow.y, 0.0f, 0.0f};

    // ---- Planar reflection camera ----
    // Mirror the world about the water plane (world y = mModel.GetYOffset()). Rendering
    // the mirrored model with the same camera produces the mirror image, so the water can
    // sample the reflection target at its own screen position.
    const float groundY = mModel.GetYOffset();
    // Row-vector reflection about the horizontal plane y = groundY (2*groundY - y).
    const DirectX::XMMATRIX waterMirror = DirectX::XMMatrixSet(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 2.0f * groundY, 0.0f, 1.0f);
    const DirectX::XMMATRIX reflectionView =
        DirectX::XMMatrixMultiply(waterMirror, view);
    DirectX::XMFLOAT4 eyeF;
    DirectX::XMStoreFloat4(&eyeF, cameraPositionWS);
    eyeF.w = 1.0f;
    const DirectX::XMVECTOR reflectedEye = DirectX::XMVector4Transform(
        DirectX::XMVectorSet(eyeF.x, eyeF.y, eyeF.z, 1.0f), waterMirror);
    DirectX::XMFLOAT4 reflectedEyeF;
    DirectX::XMStoreFloat4(&reflectedEyeF, reflectedEye);
    reflectedEyeF.w = 1.0f;

    // The reflected image needs shadows resolved from the mirrored camera, otherwise its
    // shadow-receiving surfaces are unshadowed in the water reflection.
    {
        DirectX::XMFLOAT4X4 reflectionViewProjF;
        DirectX::XMStoreFloat4x4(&reflectionViewProjF,
            DirectX::XMMatrixMultiply(reflectionView, projection));
        const float tanHalfFovY = tanf(DirectX::XMConvertToRadians(45.0f) * 0.5f);
        const float aspect = static_cast<float>(mWidth) / static_cast<float>(mHeight);
        mReflectionShadowPass.SetCamera(
            {reflectedEyeF.x, reflectedEyeF.y, reflectedEyeF.z},
            reflectionViewProjF, tanHalfFovY * aspect, tanHalfFovY);
    }

    auto reflectionUbo = uboVS;
    DirectX::XMStoreFloat4x4(&reflectionUbo.viewMatrix, reflectionView);
    DirectX::XMStoreFloat4x4(&reflectionUbo.invViewProj,
        DirectX::XMMatrixInverse(nullptr,
            DirectX::XMMatrixMultiply(reflectionView, projection)));
    reflectionUbo.cameraPosition = reflectedEyeF;
    // AO/GI is main-view only in this revision; the mirrored model keeps neutral AO=1,
    // GI=0 until a mirrored AO/GI resolve is added.
    reflectionUbo.aoGiParams = {0.0f, 0.0f, 0.0f, 0.0f};
    reflectionUbo.shadowParams = {reflectionShadowVisibilityAvailable ? 1.0f : 0.0f,
        shadowLight.shadow.y, 0.0f, 0.0f};
    // The water shader supplies its own stretched moon glint; do not also draw the
    // undeformed moon disk into the mirror image.
    reflectionUbo.skyParams.y = 1.0f;

    // The glass wall has its own world transform (rotation + position), so it gets its own
    // model matrix in both the main and the mirrored camera slots.
    const DirectX::XMMATRIX glassWorld = mGlassWall.GetWorldMatrix();
    auto glassUbo = uboVS;
    DirectX::XMStoreFloat4x4(&glassUbo.modelMatrix, glassWorld);
    glassUbo.aoGiParams = {0.0f, 0.0f, 0.0f, 0.0f};
    auto reflectionGlassUbo = reflectionUbo;
    DirectX::XMStoreFloat4x4(&reflectionGlassUbo.modelMatrix, glassWorld);

    {
        D3D12_RANGE readRange = {0, 0};
        ThrowIfFailed(mUniformBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedUniformBuffer)));
        memcpy(mMappedUniformBuffer, &uboVS, sizeof(uboVS));
        memcpy(mMappedUniformBuffer + uboStride, &reflectionUbo, sizeof(uboVS));
        memcpy(mMappedUniformBuffer + uboStride * 2, &glassUbo, sizeof(uboVS));
        memcpy(mMappedUniformBuffer + uboStride * 3, &reflectionGlassUbo, sizeof(uboVS));
        mUniformBuffer->Unmap(0, &readRange);
    }

    // Draws the whole model (opaque, then the alpha-tested depth prepass + transparent
    // pass). Called twice per frame: once for the mirrored water reflection and once for
    // the main view. `sortCameraPosition` only affects the back-to-front alpha sort.
    UINT materialSlot = 0;
    auto drawModel = [&](const DirectX::XMVECTOR& sortCameraPosition)
    {
        auto* model = mModel.Get();
        if (!model)
        {
            return;
        }
        auto drawPart = [&](const DirectX::ModelMeshPart* part)
        {
            if (!part)
            {
                return;
            }

            DirectX::XMFLOAT4 materialColor(1.0f, 1.0f, 1.0f, 1.0f);
            DirectX::XMFLOAT4 materialSpecular(0.0f, 0.0f, 0.0f, 0.0f);
            DirectX::XMFLOAT4 materialAmbient(0.0f, 0.0f, 0.0f, 0.0f);
            DirectX::XMFLOAT4 materialEmissive(0.0f, 0.0f, 0.0f, 0.0f);
            if (part->materialIndex < model->materials.size())
            {
                const auto& mat = model->materials[part->materialIndex];
                materialColor = DirectX::XMFLOAT4(mat.diffuseColor.x, mat.diffuseColor.y,
                                                  mat.diffuseColor.z, mat.alphaValue);
                materialSpecular = DirectX::XMFLOAT4(mat.specularColor.x, mat.specularColor.y,
                                                     mat.specularColor.z, mat.specularPower);
                materialAmbient = DirectX::XMFLOAT4(mat.ambientColor.x, mat.ambientColor.y,
                                                    mat.ambientColor.z, mat.alphaValue);
                materialEmissive = DirectX::XMFLOAT4(mat.emissiveColor.x, mat.emissiveColor.y,
                                                     mat.emissiveColor.z, mat.alphaValue);
            }

            mMaterialCB.color = materialColor;
            mMaterialCB.specular = materialSpecular;
            mMaterialCB.ambient = materialAmbient;
            mMaterialCB.emissive = materialEmissive;
            mMaterialCB.toon = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
            mMaterialCB.edgeColor = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
            mMaterialCB.extra = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
            // alphaValue < 1 marks the mask/cutout materials (the skirt layers).
            mMaterialCB.extra.y = (materialColor.w < 1.0f) ? 1.0f : 0.0f;

            D3D12_GPU_DESCRIPTOR_HANDLE diffuseHandle = {};
            if (auto* heap = mModel.GetTextureHeap())
            {
                diffuseHandle = model->GetGpuTextureHandleForMaterialIndex(
                    part->materialIndex, heap, mCbvSrvDescriptorSize, 0);
                if (part->materialIndex < model->materials.size())
                {
                    const int texIndex = model->materials[part->materialIndex].diffuseTextureIndex;
                    if (texIndex >= 0)
                    {
                        const D3D12_GPU_DESCRIPTOR_HANDLE aoHandle =
                            mModel.GetAoHandleForTexture(static_cast<size_t>(texIndex));
                        if (aoHandle.ptr != 0)
                        {
                            mMaterialCB.extra.x = 1.0f;
                        }
                    }
                }
            }

            // z: 1 when a diffuse map is bound. The old per-pixel test treated fully
            // transparent texels as if there were no texture, which made the skirt opaque.
            mMaterialCB.extra.z = (diffuseHandle.ptr != 0) ? 1.0f : 0.0f;

            const ToonMaterial* toonMat = mToonMaterials.FindByMaterialIndex(
                static_cast<int>(part->materialIndex));
            if (toonMat)
            {
                mMaterialCB.ambient = DirectX::XMFLOAT4(toonMat->ambient[0], toonMat->ambient[1],
                                                        toonMat->ambient[2], materialAmbient.w);
                mMaterialCB.toon = DirectX::XMFLOAT4(
                    static_cast<float>(toonMat->toonType), static_cast<float>(toonMat->toonIndex),
                    static_cast<float>(toonMat->sphereMode),
                    toonMat->edgeEnabled ? toonMat->edgeSize : 0.0f);
                mMaterialCB.edgeColor = DirectX::XMFLOAT4(toonMat->edgeColor[0], toonMat->edgeColor[1],
                                                          toonMat->edgeColor[2], toonMat->edgeColor[3]);
            }
            if (materialSlot >= kMaterialSlotCount)
            {
                materialSlot = kMaterialSlotCount - 1;
            }
            memcpy(mMappedMaterialBuffer + static_cast<size_t>(materialSlot) * kMaterialSlotStride,
                   &mMaterialCB, sizeof(mMaterialCB));
            mCommandList->SetGraphicsRootConstantBufferView(
                1, mMaterialBuffer->GetGPUVirtualAddress() +
                       static_cast<UINT64>(materialSlot) * kMaterialSlotStride);
            ++materialSlot;

            // Bind this material's MMD sphere map (t1).
            if (mModel.GetTextureHeap())
            {
                UINT sphereIndex = 0;
                if (toonMat && !toonMat->sphereDds.empty())
                {
                    const auto it = mSphereTextureIndex.find(toonMat->sphereDds);
                    if (it != mSphereTextureIndex.end())
                    {
                        sphereIndex = it->second;
                    }
                }
                const D3D12_GPU_DESCRIPTOR_HANDLE sphereHandle =
                    mModel.GetGpuTextureHandle(mSphereBaseIndex + sphereIndex);
                if (sphereHandle.ptr != 0)
                {
                    mCommandList->SetGraphicsRootDescriptorTable(3, sphereHandle);
                }
            }

            if (diffuseHandle.ptr != 0)
            {
                mCommandList->SetGraphicsRootDescriptorTable(2, diffuseHandle);
            }

            // Baked AO (t2). Bind a valid descriptor even when the material has none;
            // the shader only samples it when mMaterialCB.extra.x is set.
            {
                D3D12_GPU_DESCRIPTOR_HANDLE aoHandle = {};
                if (diffuseHandle.ptr != 0 && part->materialIndex < model->materials.size())
                {
                    const int texIndex = model->materials[part->materialIndex].diffuseTextureIndex;
                    if (texIndex >= 0)
                    {
                        aoHandle = mModel.GetAoHandleForTexture(static_cast<size_t>(texIndex));
                    }
                }
                if (aoHandle.ptr == 0)
                {
                    aoHandle = diffuseHandle;
                }
                if (aoHandle.ptr != 0)
                {
                    mCommandList->SetGraphicsRootDescriptorTable(4, aoHandle);
                }
            }

            part->Draw(mCommandList);
        };

        struct AlphaDrawItem
        {
            const DirectX::ModelMeshPart* part;
            float distanceSq;
        };

        std::vector<AlphaDrawItem> alphaDrawItems;

        for (const auto& mesh : model->meshes)
        {
            if (!mesh)
            {
                continue;
            }

            for (const auto& part : mesh->opaqueMeshParts)
            {
                drawPart(part.get());
            }

            const DirectX::XMVECTOR meshCenterLocal =
                DirectX::XMLoadFloat3(&mesh->boundingSphere.Center);
            const DirectX::XMVECTOR meshCenterWorld =
                DirectX::XMVector3TransformCoord(meshCenterLocal, world);
            const DirectX::XMVECTOR toCamera =
                DirectX::XMVectorSubtract(meshCenterWorld, sortCameraPosition);
            const float distanceSq =
                DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(toCamera));

            for (const auto& part : mesh->alphaMeshParts)
            {
                if (part)
                {
                    alphaDrawItems.push_back({part.get(), distanceSq});
                }
            }
        }

        std::sort(alphaDrawItems.begin(), alphaDrawItems.end(),
                  [](const AlphaDrawItem& a, const AlphaDrawItem& b)
                  {
                      return a.distanceSq > b.distanceSq;
                  });

        // Mask materials: the shader clips the jagged mask edge, the transparent PSO
        // alpha-blends the remaining translucent texels (no depth write, sorted back to front).
        // Pass 1: depth only, so the transparent layers occlude correctly.
        mCommandList->SetPipelineState(mDepthOnlyPipelineState);
        for (const auto& item : alphaDrawItems)
        {
            drawPart(item.part);
        }

        // Pass 2: colour, alpha blended against the depth written above.
        mCommandList->SetPipelineState(mTransparentPipelineState);
        for (const auto& item : alphaDrawItems)
        {
            drawPart(item.part);
        }
    };

    // Reserve the last material slot for the glass wall so the model's material counter
    // cannot collide with it.
    const UINT glassMaterialSlot = kMaterialSlotCount - 1;
    if (mGlassPipelineState != nullptr)
    {
        const DirectX::XMFLOAT3 tint = mGlassWall.GetTint();
        mMaterialCB.color = {tint.x, tint.y, tint.z, mGlassWall.GetAlpha()};
        mMaterialCB.specular = {1.0f, 1.0f, 1.0f, 96.0f};
        mMaterialCB.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
        mMaterialCB.emissive = {0.0f, 0.0f, 0.0f, 0.0f};
        mMaterialCB.toon = {0.0f, 0.0f, 0.0f, 0.0f};
        mMaterialCB.edgeColor = {0.0f, 0.0f, 0.0f, 1.0f};
        mMaterialCB.extra = {mGlassWall.GetReflectivity(), 0.0f, 0.0f, 0.0f};
        memcpy(mMappedMaterialBuffer +
                   static_cast<size_t>(glassMaterialSlot) * kMaterialSlotStride,
               &mMaterialCB, sizeof(mMaterialCB));
    }

    // Draws the glass into either the main HDR target or the water reflection target.
    // The explicit state binding is needed because the ray-traced shadow resolve runs
    // immediately before the reflection glass draw.
    auto drawGlass = [&](D3D12_CPU_DESCRIPTOR_HANDLE targetRtv,
                         D3D12_CPU_DESCRIPTOR_HANDLE targetDsv,
                         D3D12_GPU_VIRTUAL_ADDRESS uboSlot)
    {
        if (mGlassPipelineState == nullptr || mGlassVertexBuffer == nullptr ||
            mGlassIndexBuffer == nullptr || mGlassIndexCount == 0 || texHeap == nullptr)
        {
            return;
        }

        mCommandList->SetGraphicsRootSignature(mRootSignature);
        bindSceneTables();
        mCommandList->SetGraphicsRootConstantBufferView(0, uboSlot);
        mCommandList->SetGraphicsRootConstantBufferView(
            1, mMaterialBuffer->GetGPUVirtualAddress() +
                   static_cast<UINT64>(glassMaterialSlot) * kMaterialSlotStride);
        mCommandList->OMSetRenderTargets(1, &targetRtv, FALSE, &targetDsv);
        mCommandList->RSSetViewports(1, &mViewport);
        mCommandList->RSSetScissorRects(1, &mSurfaceSize);
        mCommandList->SetPipelineState(mGlassPipelineState);

        D3D12_VERTEX_BUFFER_VIEW vertexBufferView = {};
        vertexBufferView.BufferLocation = mGlassVertexBuffer->GetGPUVirtualAddress();
        vertexBufferView.SizeInBytes = static_cast<UINT>(
            mGlassWall.GetVertices().size() * sizeof(GlassWall::Vertex));
        vertexBufferView.StrideInBytes = sizeof(GlassWall::Vertex);
        D3D12_INDEX_BUFFER_VIEW indexBufferView = {};
        indexBufferView.BufferLocation = mGlassIndexBuffer->GetGPUVirtualAddress();
        indexBufferView.SizeInBytes =
            static_cast<UINT>(mGlassWall.GetIndices().size() * sizeof(uint16_t));
        indexBufferView.Format = DXGI_FORMAT_R16_UINT;
        mCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        mCommandList->IASetVertexBuffers(0, 1, &vertexBufferView);
        mCommandList->IASetIndexBuffer(&indexBufferView);
        mCommandList->DrawIndexedInstanced(mGlassIndexCount, 1, 0, 0, 0);
    };

    // ---- Planar reflection pass: water surface reflection ----
    if (mReflectionTarget != nullptr && mSkyPipelineState != nullptr)
    {
        if (mReflectionState != D3D12_RESOURCE_STATE_RENDER_TARGET)
        {
            D3D12_RESOURCE_BARRIER toReflection = {};
            toReflection.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            toReflection.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            toReflection.Transition.pResource = mReflectionTarget;
            toReflection.Transition.StateBefore = mReflectionState;
            toReflection.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            toReflection.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            mCommandList->ResourceBarrier(1, &toReflection);
            mReflectionState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        }

        D3D12_CPU_DESCRIPTOR_HANDLE reflectionRtvHandle(
            mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        reflectionRtvHandle.ptr +=
            static_cast<SIZE_T>(backbufferCount + 1) * mRtvDescriptorSize;
        D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle(
            mDsvHeap->GetCPUDescriptorHandleForHeapStart());
        mCommandList->OMSetRenderTargets(1, &reflectionRtvHandle, FALSE, &dsvHandle);
        const float reflectionClear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        mCommandList->ClearRenderTargetView(reflectionRtvHandle, reflectionClear, 0, nullptr);
        mCommandList->ClearDepthStencilView(
            dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

        mCommandList->SetGraphicsRootConstantBufferView(0, uboAddress + uboStride);
        mCommandList->SetPipelineState(mSkyPipelineState);
        mCommandList->DrawInstanced(3, 1, 0, 0);

        // Resolve mirrored-camera shadows before drawing the reflected model so the model
        // shader can apply visibility only to its direct spotlight term. The reflection
        // camera is below the water plane, so this pass excludes the water instance.
        if (mRtShadowsEnabled && mReflectionShadowPass.IsReady() && mTlas.IsValid())
        {
            const SpotLightConfig::Output& light = mLightConfig.GetOutput();
            mReflectionShadowPass.SetLight(
                {light.position.x, light.position.y, light.position.z}, 1.0f);
            mReflectionShadowPass.SetLightRadius(light.shadow.x);
            mReflectionShadowPass.SetShadowStrength(light.shadow.y);
            mReflectionShadowPass.Dispatch(mCommandList4, mTlas.GetGpuAddress(),
                reflectionRtvHandle, 0, false, false);
        }

        // The shadow pass changed the root signature, descriptor heap and root arguments.
        // Restore the mirrored camera's scene state and bind its linear visibility buffer.
        mCommandList->SetGraphicsRootSignature(mRootSignature);
        bindSceneTables();
        mCommandList->SetGraphicsRootConstantBufferView(0, uboAddress + uboStride);
        if (reflectionShadowVisibilityAvailable)
        {
            mCommandList->SetGraphicsRootShaderResourceView(
                7, mReflectionShadowPass.GetVisibilityBufferAddress());
        }
        mCommandList->SetPipelineState(mPipelineState);
        drawModel(reflectedEye);

        // The glass wall is part of the mirrored scene; it does not consume the model
        // shadow visibility buffer.
        drawGlass(reflectionRtvHandle, dsvHandle, uboAddress + uboStride * 3);

        D3D12_RESOURCE_BARRIER reflectionToSrv = {};
        reflectionToSrv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        reflectionToSrv.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        reflectionToSrv.Transition.pResource = mReflectionTarget;
        reflectionToSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        reflectionToSrv.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        reflectionToSrv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        mCommandList->ResourceBarrier(1, &reflectionToSrv);
        mReflectionState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }

    // ---- Stage 6: AO + one-bounce GI for the main camera ----
    // This runs after the reflection image has consumed its own shadow resolve and before
    // the model shader samples the resolved AO/GI target. The water reflection remains
    // neutral for AO/GI in this revision (see the scene UBO's aoGiParams).
    if (aoGiDispatched)
    {
        mAOGIPass.SetLight(mLightConfig.GetOutput());
        mAOGIPass.Dispatch(mCommandList4, mTlas.GetGpuAddress(),
            mShadowPass.GetInstanceAlphaMasksAddress());
    }

    // ---- Main-view shadows for the direct spotlight term ----
    // Resolve visibility before drawing the main model. model_lit consumes the linear
    // buffer; the whole-HDR shadow composite is intentionally not used for this path.
    if (mRtShadowsEnabled && mShadowPass.IsReady() && mTlas.IsValid())
    {
        const SpotLightConfig::Output& light = mLightConfig.GetOutput();
        mShadowPass.SetLight(
            {light.position.x, light.position.y, light.position.z}, 1.0f);
        mShadowPass.SetLightRadius(light.shadow.x);
        mShadowPass.SetShadowStrength(light.shadow.y);

        D3D12_CPU_DESCRIPTOR_HANDLE shadowTarget(mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        shadowTarget.ptr += static_cast<SIZE_T>(backbufferCount) * mRtvDescriptorSize;
        const D3D12_GPU_VIRTUAL_ADDRESS firstHitAddress =
            aoGiDispatched ? mAOGIPass.GetFirstHitBufferAddress() : 0;
        const bool useFirstHit = aoGiDispatched && firstHitAddress != 0;
        mShadowPass.Dispatch(mCommandList4, mTlas.GetGpuAddress(), shadowTarget,
            firstHitAddress, useFirstHit, false);
    }

    // ---- Main pass: sky, model and water into the HDR target ----
    // The scene renders into the HDR target; a tonemap pass resolves it to the back buffer.
    if (mHdrState != D3D12_RESOURCE_STATE_RENDER_TARGET)
    {
        D3D12_RESOURCE_BARRIER toHdr = {};
        toHdr.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toHdr.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        toHdr.Transition.pResource = mHdrTarget;
        toHdr.Transition.StateBefore = mHdrState;
        toHdr.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        toHdr.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        mCommandList->ResourceBarrier(1, &toHdr);
        mHdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE hdrRtvHandle(
        mRtvHeap->GetCPUDescriptorHandleForHeapStart());
    hdrRtvHandle.ptr += static_cast<SIZE_T>(backbufferCount) * mRtvDescriptorSize;
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle(
        mDsvHeap->GetCPUDescriptorHandleForHeapStart());
    mCommandList->OMSetRenderTargets(1, &hdrRtvHandle, FALSE, &dsvHandle);

    // Record commands (linear-space clear colour).
    const float clearColor[] = {0.046f, 0.046f, 0.046f, 1.0f};
    mCommandList->ClearRenderTargetView(hdrRtvHandle, clearColor, 0, nullptr);
    mCommandList->ClearDepthStencilView(
        dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    // Restore the main scene state: the reflection pass may have ended in its shadow
    // resolve or glass root signature/descriptor-heap state.
    mCommandList->SetGraphicsRootSignature(mRootSignature);
    bindSceneTables();
    if (aoGiAvailable)
    {
        mCommandList->SetGraphicsRootShaderResourceView(
            6, mAOGIPass.GetResolvedBufferAddress());
    }
    if (mainShadowVisibilityAvailable)
    {
        mCommandList->SetGraphicsRootShaderResourceView(
            7, mShadowPass.GetVisibilityBufferAddress());
    }

    mCommandList->SetGraphicsRootConstantBufferView(0, uboAddress);
    if (mSkyPipelineState != nullptr)
    {
        mCommandList->SetPipelineState(mSkyPipelineState);
        mCommandList->DrawInstanced(3, 1, 0, 0);
    }

    mCommandList->SetPipelineState(mPipelineState);
    drawModel(cameraPositionWS);

    // ---- Water surface ----
    if (mWaterPipelineState != nullptr && mWaterRootSignature != nullptr &&
        mGroundVertexBuffer && mGroundIndexBuffer && mTonemapHeap != nullptr)
    {
        mCommandList->SetPipelineState(mWaterPipelineState);
        mCommandList->SetGraphicsRootSignature(mWaterRootSignature);

        ID3D12DescriptorHeap* waterHeaps[] = {mTonemapHeap};
        mCommandList->SetDescriptorHeaps(_countof(waterHeaps), waterHeaps);
        mCommandList->SetGraphicsRootConstantBufferView(0, uboAddress);
        D3D12_GPU_DESCRIPTOR_HANDLE reflectionSrvHandle(
            mTonemapHeap->GetGPUDescriptorHandleForHeapStart());
        reflectionSrvHandle.ptr += static_cast<SIZE_T>(mCbvSrvDescriptorSize) * 1;
        mCommandList->SetGraphicsRootDescriptorTable(1, reflectionSrvHandle);

        D3D12_VERTEX_BUFFER_VIEW vertexBufferView = {};
        vertexBufferView.BufferLocation = mGroundVertexBuffer->GetGPUVirtualAddress();
        vertexBufferView.SizeInBytes =
            static_cast<UINT>(sizeof(GroundVertex)) * kGroundVertexCount;
        vertexBufferView.StrideInBytes = sizeof(GroundVertex);
        D3D12_INDEX_BUFFER_VIEW indexBufferView = {};
        indexBufferView.BufferLocation = mGroundIndexBuffer->GetGPUVirtualAddress();
        indexBufferView.SizeInBytes = sizeof(UINT16) * kGroundIndexCount;
        indexBufferView.Format = DXGI_FORMAT_R16_UINT;
        mCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        mCommandList->IASetVertexBuffers(0, 1, &vertexBufferView);
        mCommandList->IASetIndexBuffer(&indexBufferView);
        mCommandList->DrawIndexedInstanced(kGroundIndexCount, 1, 0, 0, 0);
    }

    // ---- Glass wall (alpha blended, after the RT shadow resolve) ----
    drawGlass(hdrRtvHandle, dsvHandle, uboAddress + uboStride * 2);


    // ---- Tonemap: HDR target -> back buffer ----
    {
        D3D12_RESOURCE_BARRIER hdrToSrv = {};
        hdrToSrv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        hdrToSrv.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        hdrToSrv.Transition.pResource = mHdrTarget;
        hdrToSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        hdrToSrv.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        hdrToSrv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        mCommandList->ResourceBarrier(1, &hdrToSrv);
        mHdrState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        D3D12_RESOURCE_BARRIER toBackBuffer = {};
        toBackBuffer.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toBackBuffer.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        toBackBuffer.Transition.pResource = mRenderTargets[mFrameIndex];
        toBackBuffer.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        toBackBuffer.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        toBackBuffer.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        mCommandList->ResourceBarrier(1, &toBackBuffer);

        D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv(
            mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        backBufferRtv.ptr += static_cast<SIZE_T>(mFrameIndex) * mRtvDescriptorSize;
        mCommandList->OMSetRenderTargets(1, &backBufferRtv, FALSE, nullptr);

        mCommandList->SetPipelineState(mTonemapPipelineState);
        mCommandList->SetGraphicsRootSignature(mTonemapRootSignature);
        ID3D12DescriptorHeap* tonemapHeaps[] = {mTonemapHeap};
        mCommandList->SetDescriptorHeaps(_countof(tonemapHeaps), tonemapHeaps);
        mCommandList->SetGraphicsRootDescriptorTable(
            0, mTonemapHeap->GetGPUDescriptorHandleForHeapStart());
        mCommandList->DrawInstanced(3, 1, 0, 0);
    }

    // Control panel overlays the final tonemapped image.
    mUiRenderer.Render(mCommandList);

    // Indicate that the back buffer will now be used to present.
    D3D12_RESOURCE_BARRIER presentBarrier;
    presentBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    presentBarrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    presentBarrier.Transition.pResource = mRenderTargets[mFrameIndex];
    presentBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    presentBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    presentBarrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    mCommandList->ResourceBarrier(1, &presentBarrier);

    ThrowIfFailed(mCommandList->Close());
}

void Renderer::destroyCommands()
{
    if (mCommandList)
    {
        mCommandList->Reset(mCommandAllocator, mPipelineState);
        mCommandList->ClearState(mPipelineState);
        ThrowIfFailed(mCommandList->Close());
        ID3D12CommandList* ppCommandLists[] = {mCommandList};
        mCommandQueue->ExecuteCommandLists(_countof(ppCommandLists),
                                           ppCommandLists);

        // Wait for GPU to finish work
        const UINT64 fence = mFenceValue;
        ThrowIfFailed(mCommandQueue->Signal(mFence, fence));
        mFenceValue++;
        if (mFence->GetCompletedValue() < fence)
        {
            ThrowIfFailed(mFence->SetEventOnCompletion(fence, mFenceEvent));
            WaitForSingleObject(mFenceEvent, INFINITE);
        }

        mCommandList->Release();
        mCommandList = nullptr;
    }

    if (mCommandList4)
    {
        mCommandList4->Release();
        mCommandList4 = nullptr;
    }
}

void Renderer::setupSwapchain(unsigned width, unsigned height)
{

    mSurfaceSize.left = 0;
    mSurfaceSize.top = 0;
    mSurfaceSize.right = static_cast<LONG>(mWidth);
    mSurfaceSize.bottom = static_cast<LONG>(mHeight);

    mViewport.TopLeftX = 0.0f;
    mViewport.TopLeftY = 0.0f;
    mViewport.Width = static_cast<float>(mWidth);
    mViewport.Height = static_cast<float>(mHeight);
    mViewport.MinDepth = 0.0f;
    mViewport.MaxDepth = 1.0f;

    if (mSwapchain != nullptr)
    {
        mSwapchain->ResizeBuffers(backbufferCount, mWidth, mHeight,
                                  DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    }
    else
    {
        DXGI_SWAP_CHAIN_DESC1 swapchainDesc = {};
        swapchainDesc.BufferCount = backbufferCount;
        swapchainDesc.Width = width;
        swapchainDesc.Height = height;
        swapchainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swapchainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swapchainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        swapchainDesc.SampleDesc.Count = 1;

        IDXGISwapChain1* swapchain = xgfx::createSwapchain(
            mWindow, mFactory, mCommandQueue, &swapchainDesc);
        HRESULT swapchainSupport = swapchain->QueryInterface(
            __uuidof(IDXGISwapChain3), (void**)&swapchain);
        if (SUCCEEDED(swapchainSupport))
        {
            mSwapchain = (IDXGISwapChain3*)swapchain;
        }
    }
    mFrameIndex = mSwapchain->GetCurrentBackBufferIndex();

}

float Renderer::cameraFloorY() const
{
    return mModel.GetYOffset() + kCameraGroundClearance;
}

float Renderer::cameraPositionY() const
{
    return mCamPan.y + sinf(mCamPitch) * mCamDistance;
}

void Renderer::clampCameraOrbitToGround()
{
    const float floorY = cameraFloorY();
    if (mCamPan.y < floorY)
    {
        mCamPan.y = floorY;
    }

    // camera.y = pan.y + sin(pitch) * distance.  Clamp pitch so the eye can never
    // go below floorY; at the limit the pitch simply stops changing while yaw still
    // works normally.
    const float minSinRaw = (floorY - mCamPan.y) / mCamDistance;
    const float minSin = minSinRaw < -1.0f ? -1.0f : (minSinRaw > 0.0f ? 0.0f : minSinRaw);
    const float groundPitch = asinf(minSin);
    const float limit = DirectX::XM_PIDIV2 - 0.01f;
    const float lower = groundPitch > -limit ? groundPitch : -limit;
    if (mCamPitch < lower)
    {
        mCamPitch = lower;
    }
    if (mCamPitch > limit)
    {
        mCamPitch = limit;
    }
}

void Renderer::onMouseButton(bool left, bool pressed, bool isRight)
{
    int mouseX = 0;
    int mouseY = 0;
    queryMousePosition(mouseX, mouseY);

    if (isRight)
    {
        mPanning = pressed && !mLightConfig.IsMouseOver(mouseX, mouseY);
    }
    else if (left)
    {
        HWND hwnd = mWindow ? mWindow->getHwnd() : nullptr;
        if (pressed)
        {
            if (mLightConfig.OnMouseDown(mouseX, mouseY))
            {
                mOrbiting = false;
                if (hwnd && mLightConfig.IsCapturingMouse())
                {
                    SetCapture(hwnd);
                }
            }
            else
            {
                mOrbiting = true;
            }
        }
        else
        {
            if (hwnd && GetCapture() == hwnd)
            {
                ReleaseCapture();
            }
            mLightConfig.OnMouseUp();
            mOrbiting = false;
        }
    }
}

void Renderer::onMouseMove(int x, int y, int deltaX, int deltaY)
{
    // CrossWindow reports 0xFFFFFFFF when the cursor is outside the client area; for UI
    // dragging (captured with SetCapture) resolve the real client position instead.
    if (x < 0 || y < 0)
    {
        queryMousePosition(x, y);
    }
    mLightConfig.OnMouseMove(x, y);
    if (mLightConfig.IsCapturingMouse())
    {
        return;
    }
    if (mOrbiting)
    {
        const float sensitivity = 0.005f;
        mCamYaw -= deltaX * sensitivity;
        mCamPitch += deltaY * sensitivity;
        clampCameraOrbitToGround();
    }
    else if (mPanning)
    {
        const float scale = mCamDistance * 0.0015f;
        const float cosP = cosf(mCamPitch);
        const DirectX::XMVECTOR forward = DirectX::XMVectorSet(
            -cosP * sinf(mCamYaw), -sinf(mCamPitch), cosP * cosf(mCamYaw), 0.0f);
        const DirectX::XMVECTOR right = DirectX::XMVector3Normalize(
            DirectX::XMVector3Cross(DirectX::XMVectorSet(0, 1, 0, 0), forward));
        const DirectX::XMVECTOR up = DirectX::XMVector3Cross(forward, right);
        DirectX::XMVECTOR pan = DirectX::XMLoadFloat3(&mCamPan);

        // Panning moves both target and eye.  Clamp only the world-Y component of the
        // pan delta to the remaining ground clearance: at the floor, vertical panning
        // stops but the horizontal X/Z part of the drag still works.
        const float floorY = cameraFloorY();
        const float currentCameraY = cameraPositionY();
        const float lowestY = mCamPan.y < currentCameraY ? mCamPan.y : currentCameraY;
        const float minDeltaY = floorY - lowestY;

        const DirectX::XMVECTOR delta = DirectX::XMVectorAdd(
            DirectX::XMVectorScale(right, -deltaX * scale),
            DirectX::XMVectorScale(up, deltaY * scale));
        DirectX::XMFLOAT3 deltaF;
        DirectX::XMStoreFloat3(&deltaF, delta);
        if (deltaF.y < minDeltaY)
        {
            deltaF.y = minDeltaY;
        }
        pan = DirectX::XMVectorAdd(pan, DirectX::XMLoadFloat3(&deltaF));
        DirectX::XMStoreFloat3(&mCamPan, pan);
        clampCameraOrbitToGround();
    }
}

void Renderer::onKey(xwin::Key key, bool pressed, bool shift)
{
    (void)shift;
    if (pressed && key == xwin::Key::F1)
    {
        mRtAOGIEnabled = !mRtAOGIEnabled;
        mAOGIPass.ResetHistory();
    }
    mLightConfig.OnKey(key, pressed);
}

void Renderer::queryMousePosition(int& x, int& y) const
{
    x = 0;
    y = 0;
    if (!mWindow)
    {
        return;
    }
    HWND hwnd = mWindow->getHwnd();
    if (!hwnd)
    {
        return;
    }
    POINT point = {};
    if (GetCursorPos(&point) && ScreenToClient(hwnd, &point))
    {
        x = point.x;
        y = point.y;
    }
}

void Renderer::onMouseWheel(float delta)
{
    float newDistance = mCamDistance * powf(0.9f, delta);
    newDistance = newDistance > 100.0f ? 100.0f : (newDistance < 0.2f ? 0.2f : newDistance);

    // With a negative pitch, zooming out lowers the eye toward the target.  Stop
    // expanding at the distance that would reach the floor; zooming in remains
    // available because it raises the eye.
    const float floorY = cameraFloorY();
    if (mCamPan.y < floorY)
    {
        mCamPan.y = floorY;
    }
    const float sinPitch = sinf(mCamPitch);
    if (sinPitch < -1e-5f)
    {
        const float maxDistance = (mCamPan.y - floorY) / (-sinPitch);
        if (maxDistance > 0.0f && newDistance > maxDistance)
        {
            newDistance = maxDistance;
        }
    }
    mCamDistance = newDistance < 0.2f ? 0.2f : newDistance;
    clampCameraOrbitToGround();
}

void Renderer::resize(unsigned width, unsigned height)
{
    mWidth = (width < 1u) ? 1u : ((width > 0xffffu) ? 0xffffu : width);
    mHeight = (height < 1u) ? 1u : ((height > 0xffffu) ? 0xffffu : height);

    // WAITING FOR THE FRAME TO COMPLETE BEFORE CONTINUING IS NOT BEST PRACTICE.
    // This is code implemented as such for simplicity. The
    // D3D12HelloFrameBuffering sample illustrates how to use fences for
    // efficient resource usage and to maximize GPU utilization.

    // Signal and increment the fence value.
    const UINT64 fence = mFenceValue;
    ThrowIfFailed(mCommandQueue->Signal(mFence, fence));
    mFenceValue++;

    // Wait until the previous frame is finished.
    if (mFence->GetCompletedValue() < fence)
    {
        ThrowIfFailed(mFence->SetEventOnCompletion(fence, mFenceEvent));
        WaitForSingleObjectEx(mFenceEvent, INFINITE, false);
    }

    destroyFrameBuffer();
    setupSwapchain(width, height);
    initFrameBuffer();

    // The shadow pass owns a visibility target that has to follow the new resolution.
    if (mShadowPass.IsReady())
    {
        char workingDirectory[1024] = {};
        _getcwd(workingDirectory, 1024);
        mShadowPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
            std::string(workingDirectory));
        mReflectionShadowPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
            std::string(workingDirectory));
        if (mAOGIPass.IsReady())
        {
            mAOGIPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
                std::string(workingDirectory));
            if (!mAOGIPass.HasSceneData() &&
                (!mAOGIPass.CreateAOGITables(mDevice, mModel, mToonMaterials,
                    mTlasInstanceCount, mModelInstanceId) ||
                 !mAOGIPass.CreateAOGIGeometrySrvs(mDevice, mModel)))
            {
                printf("[RT] AO/GI: could not recreate the geometry tables/SRV descriptors after resize\n");
            }
        }
        mShadowPass.SetInstanceAlphaMasks(mShadowInstanceAlphaMasks);
        mReflectionShadowPass.SetInstanceAlphaMasks(mShadowInstanceAlphaMasks);
    }
}

void Renderer::render()
{
    // Present(1) paces the swapchain; do not busy-wait here. The previous 60 fps software
    // limiter returned immediately and spun in the main loop on every early frame.
    tEnd = std::chrono::high_resolution_clock::now();
    float time =
        std::chrono::duration<float, std::milli>(tEnd - tStart).count();
    tStart = std::chrono::high_resolution_clock::now();

    mElapsedTime += 0.001f * time;
    mElapsedTime = fmodf(mElapsedTime, 6.283185307179586f);

    // Record all the commands we need to render the scene into the command
    // list.
    setupCommands();

    // Execute the command list.
    ID3D12CommandList* ppCommandLists[] = {mCommandList};
    mCommandQueue->ExecuteCommandLists(_countof(ppCommandLists),
                                       ppCommandLists);
    mSwapchain->Present(1, 0);

    // WAITING FOR THE FRAME TO COMPLETE BEFORE CONTINUING IS NOT BEST PRACTICE.

    // Signal and increment the fence value.
    const UINT64 fence = mFenceValue;
    ThrowIfFailed(mCommandQueue->Signal(mFence, fence));
    mFenceValue++;

    // Wait until the previous frame is finished.
    if (mFence->GetCompletedValue() < fence)
    {
        ThrowIfFailed(mFence->SetEventOnCompletion(fence, mFenceEvent));
        WaitForSingleObject(mFenceEvent, INFINITE);
    }

    mFrameIndex = mSwapchain->GetCurrentBackBufferIndex();
}
