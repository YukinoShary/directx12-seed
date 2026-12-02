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
    mPointLightBuffer = nullptr;
    mUniformBufferHeap = nullptr;
    mSphereBaseIndex = 0;
    mMappedUniformBuffer = nullptr;
    mMappedMaterialBuffer = nullptr;

    mRootSignature = nullptr;
    mPipelineState = nullptr;
    mTransparentPipelineState = nullptr;
    mDepthOnlyPipelineState = nullptr;

    mHdrTarget = nullptr;
    mHdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    mTonemapHeap = nullptr;
    mTonemapRootSignature = nullptr;
    mTonemapPipelineState = nullptr;

    // Ray tracing probe (stage 0)
    mDevice5 = nullptr;
    mCommandList4 = nullptr;
    mRaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    mRaytracingSupported = false;

    // Stage 3: ray tracing pipeline
    mRtPipelineReady = false;
    mRtTlasSrvPending = false;
    mRtRootSignature = nullptr;
    mRtStateObject = nullptr;
    mRtStateObjectProps = nullptr;
    mRtSbtBuffer.reset();
    mRtConstantBuffer.reset();
    mRtMappedConstants = nullptr;
    mRtOutputTexture = nullptr;
    mRtOutputState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    mRtHeap = nullptr;
    mRtBlitPipelineState = nullptr;
    mRtRayGenAddress = 0;
    mRtMissAddress = 0;
    mRtHitGroupAddress = 0;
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
    setupCommands();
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

    mDebugDevice->ReportLiveDeviceObjects(flags);

    if (mDebugDevice)
    {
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
        rtvHeapDesc.NumDescriptors = backbufferCount + 1; // + HDR scene target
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

        D3D12_DESCRIPTOR_HEAP_DESC tonemapHeapDesc = {};
        tonemapHeapDesc.NumDescriptors = 1;
        tonemapHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        tonemapHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ThrowIfFailed(mDevice->CreateDescriptorHeap(&tonemapHeapDesc,
                                                    IID_PPV_ARGS(&mTonemapHeap)));

        D3D12_SHADER_RESOURCE_VIEW_DESC hdrSrvDesc = {};
        hdrSrvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdrSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        hdrSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        hdrSrvDesc.Texture2D.MipLevels = 1;
        mDevice->CreateShaderResourceView(
            mHdrTarget, &hdrSrvDesc,
            mTonemapHeap->GetCPUDescriptorHandleForHeapStart());

        // ---- Ray tracing stage 3: debug output texture + descriptor heap ----
        {
            D3D12_RESOURCE_DESC outputDesc = {};
            outputDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            outputDesc.Width = mWidth;
            outputDesc.Height = mHeight;
            outputDesc.DepthOrArraySize = 1;
            outputDesc.MipLevels = 1;
            outputDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            outputDesc.SampleDesc.Count = 1;
            outputDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            outputDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

            D3D12_HEAP_PROPERTIES outputHeap = {};
            outputHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

            if (SUCCEEDED(mDevice->CreateCommittedResource(&outputHeap, D3D12_HEAP_FLAG_NONE,
                &outputDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                IID_PPV_ARGS(&mRtOutputTexture))))
            {
                mRtOutputState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

                D3D12_DESCRIPTOR_HEAP_DESC rtHeapDesc = {};
                rtHeapDesc.NumDescriptors = 3;   // 0: TLAS, 1: output UAV, 2: output SRV
                rtHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                rtHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
                ThrowIfFailed(mDevice->CreateDescriptorHeap(&rtHeapDesc,
                                                            IID_PPV_ARGS(&mRtHeap)));

                D3D12_CPU_DESCRIPTOR_HANDLE descriptors(
                    mRtHeap->GetCPUDescriptorHandleForHeapStart()); 

                // mCbvSrvDescriptorSize is only assigned later in initializeResources, so
                // it is still zero/garbage here -- query the increment directly.
                const UINT descriptorIncrement = mDevice->GetDescriptorHandleIncrementSize(
                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

                D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
                uavDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                D3D12_CPU_DESCRIPTOR_HANDLE uavHandle = descriptors;
                uavHandle.ptr += static_cast<SIZE_T>(1) * descriptorIncrement;
                mDevice->CreateUnorderedAccessView(mRtOutputTexture, nullptr, &uavDesc, uavHandle);

                D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc2 = {};
                srvDesc2.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                srvDesc2.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                srvDesc2.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srvDesc2.Texture2D.MipLevels = 1;
                D3D12_CPU_DESCRIPTOR_HANDLE srvHandle = descriptors;
                srvHandle.ptr += static_cast<SIZE_T>(2) * descriptorIncrement;
                mDevice->CreateShaderResourceView(mRtOutputTexture, &srvDesc2, srvHandle);

                mRtTlasSrvPending = true;
            }
        }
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
    if (mRtHeap)
    {
        mRtHeap->Release();
        mRtHeap = nullptr;
    }
    if (mRtOutputTexture)
    {
        mRtOutputTexture->Release();
        mRtOutputTexture = nullptr;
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

        D3D12_ROOT_PARAMETER1 rootParameters[6] = {};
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

        rootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        rootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[2].Descriptor.ShaderRegister = 16;
        rootParameters[2].Descriptor.RegisterSpace = 0;
        rootParameters[2].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;

        rootParameters[3].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[3].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[3].DescriptorTable.pDescriptorRanges = &srvRange;

        rootParameters[4].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[4].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[4].DescriptorTable.pDescriptorRanges = &sphereRange;

        rootParameters[5].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParameters[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        rootParameters[5].DescriptorTable.NumDescriptorRanges = 1;
        rootParameters[5].DescriptorTable.pDescriptorRanges = &aoRange;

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
        uboResourceDesc.Width = (sizeof(uboVS) + 255) & ~255;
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

        ThrowIfFailed(mUniformBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedUniformBuffer)));
        memcpy(mMappedUniformBuffer, &uboVS, sizeof(uboVS));
        mUniformBuffer->Unmap(0, nullptr);

        constexpr UINT kPointLightCount = 4;
        DirectX12Seed::Light::PointLight pointLights[kPointLightCount] = {};
        // Key light: upper front-right, warm.
        pointLights[0].position = {2.0f, 3.6f, 2.2f};
        pointLights[0].Range = 14.0f;
        pointLights[0].color = {1.0f, 0.97f, 0.93f};
        pointLights[0].Intensity = 3.2f;

        // Fill light: opposite side, cool and weak.
        pointLights[1].position = {-2.4f, 2.8f, -2.6f};
        pointLights[1].Range = 10.0f;
        pointLights[1].color = {0.72f, 0.80f, 1.0f};
        pointLights[1].Intensity = 1.7f;

        D3D12_RESOURCE_DESC pointLightBufferDesc = {};
        pointLightBufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        pointLightBufferDesc.Alignment = 0;
        pointLightBufferDesc.Width = sizeof(pointLights);
        pointLightBufferDesc.Height = 1;
        pointLightBufferDesc.DepthOrArraySize = 1;
        pointLightBufferDesc.MipLevels = 1;
        pointLightBufferDesc.Format = DXGI_FORMAT_UNKNOWN;
        pointLightBufferDesc.SampleDesc.Count = 1;
        pointLightBufferDesc.SampleDesc.Quality = 0;
        pointLightBufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        pointLightBufferDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

        ThrowIfFailed(mDevice->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &pointLightBufferDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            IID_PPV_ARGS(&mPointLightBuffer)));

        UINT8* pPointLightDataBegin = nullptr;
        ThrowIfFailed(mPointLightBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&pPointLightDataBegin)));
        memcpy(pPointLightDataBegin, pointLights, sizeof(pointLights));
        mPointLightBuffer->Unmap(0, nullptr);

        D3D12_SHADER_RESOURCE_VIEW_DESC pointLightSrvDesc = {};
        pointLightSrvDesc.Shader4ComponentMapping =
            D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        pointLightSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
        pointLightSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        pointLightSrvDesc.Buffer.FirstElement = 0;
        pointLightSrvDesc.Buffer.NumElements = kPointLightCount;
        pointLightSrvDesc.Buffer.StructureByteStride =
            sizeof(DirectX12Seed::Light::PointLight);
        pointLightSrvDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

        D3D12_CPU_DESCRIPTOR_HANDLE srvHandle(
            mUniformBufferHeap->GetCPUDescriptorHandleForHeapStart());
        srvHandle.ptr += static_cast<SIZE_T>(mCbvSrvDescriptorSize) * 2;

        mDevice->CreateShaderResourceView(mPointLightBuffer,
                                          &pointLightSrvDesc, srvHandle);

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
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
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
        vertPath += L"shaders\\tonemap.vert.hlsl";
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

    createCommands();

    queryRaytracingSupport();
    buildAccelerationStructures();
    createRaytracingPipeline();

    // Stage 4: ray traced shadows. The pass owns every GPU object it needs and releases
    // them again in its destructor.
    {
        char workingDirectory[1024] = {};
        _getcwd(workingDirectory, 1024);
        mShadowPass.Initialize(mDevice5, mDevice, mWidth, mHeight,
            std::string(workingDirectory));
        mShadowPass.SetLight({1.4f, 3.2f, -2.2f}, 1.0f);   // above, right and in front of the model
    }
    // Command lists are created in the recording state, but there is nothing
    // to record yet. The main loop expects it to be closed, so close it now.
    ThrowIfFailed(mCommandList->Close());

    // Create synchronization objects and wait until assets have been uploaded
    // to the GPU.
    {
        mFenceValue = 1;

        // Create an event handle to use for frame synchronization.
        mFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (mFenceEvent == nullptr)
        {
            ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()));
        }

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
    releaseRaytracingPipeline();
    // Sync
    CloseHandle(mFenceEvent);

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

    // The TLAS instance transform has to match the rasterizer, including the Z mirror.
    {
        const DirectX::XMMATRIX world =
            DirectX::XMMatrixScaling(1.0f, 1.0f, -1.0f) *
            DirectX::XMMatrixTranslation(0.0f, mModel.GetYOffset(), 0.0f);
        DirectX::XMFLOAT4X4 worldF;
        DirectX::XMStoreFloat4x4(&worldF, world);

        if (!mTlas.Build(mDevice5, mCommandQueue, mBlas.GetGpuAddress(), worldF))
        {
            printf("[RT] TLAS build FAILED, ray tracing stays disabled\n");
            mRaytracingSupported = false;
            return;
        }
    printf("[RT] TLAS ready: 1 instance, %.3f MB\n",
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

    // Set necessary state.
    mCommandList->SetGraphicsRootSignature(mRootSignature);
    mCommandList->RSSetViewports(1, &mViewport);
    mCommandList->RSSetScissorRects(1, &mSurfaceSize);

    // The model heap holds the model textures followed by the MMD sphere maps.
    ID3D12DescriptorHeap* heaps[1] = {};
    UINT heapCount = 0;
    ID3D12DescriptorHeap* texHeap = mModel.GetTextureHeap();
    heaps[heapCount++] = texHeap ? texHeap : mUniformBufferHeap;
    mCommandList->SetDescriptorHeaps(heapCount, heaps);
    if (texHeap)
    {
        mCommandList->SetGraphicsRootDescriptorTable(
            3, texHeap->GetGPUDescriptorHandleForHeapStart());
    }

    mCommandList->SetGraphicsRootConstantBufferView(
        0, mUniformBuffer->GetGPUVirtualAddress());
    mCommandList->SetGraphicsRootConstantBufferView(
        1, mMaterialBuffer->GetGPUVirtualAddress());
    mCommandList->SetGraphicsRootShaderResourceView(
        2, mPointLightBuffer->GetGPUVirtualAddress());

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
    mCommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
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
    const DirectX::XMVECTOR cameraPositionWS =
        DirectX::XMVectorAdd(camTarget, camOffset);
    const DirectX::XMMATRIX view = DirectX::XMMatrixLookAtLH(
        cameraPositionWS, camTarget, DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    const DirectX::XMMATRIX projection = DirectX::XMMatrixPerspectiveFovLH(
        DirectX::XMConvertToRadians(45.0f),
        static_cast<float>(mWidth) / static_cast<float>(mHeight), 0.01f,
        1024.0f);
    // Camera basis for the ray generation shader (same view matrix as the rasterizer).
    {
        DirectX::XMFLOAT4X4 viewF;
        DirectX::XMStoreFloat4x4(&viewF, view);
        DirectX::XMFLOAT4 eye;
        DirectX::XMStoreFloat4(&eye, cameraPositionWS);
        mRtCamera.position = eye;
        mRtCamera.right = {viewF._11, viewF._12, viewF._13, 0.0f};
        mRtCamera.up = {viewF._21, viewF._22, viewF._23, 0.0f};
        mRtCamera.forward = {viewF._31, viewF._32, viewF._33, 0.0f};
        const float tanHalfFovY = tanf(DirectX::XMConvertToRadians(45.0f) * 0.5f);
        const float aspect = static_cast<float>(mWidth) / static_cast<float>(mHeight);
        mRtCamera.params = {tanHalfFovY * aspect, tanHalfFovY, 0.0f, 0.0f};

        // The shadow pass unprojects the same view * projection the rasteriser uses.
        DirectX::XMFLOAT4X4 viewProjF;
        DirectX::XMStoreFloat4x4(&viewProjF, DirectX::XMMatrixMultiply(view, projection));
        mShadowPass.SetCamera({eye.x, eye.y, eye.z}, viewProjF,
            tanHalfFovY * aspect, tanHalfFovY);    }

    DirectX::XMStoreFloat4x4(&uboVS.modelMatrix, world);
    DirectX::XMStoreFloat4x4(&uboVS.viewMatrix, view);
    DirectX::XMStoreFloat4x4(&uboVS.projectionMatrix, projection);
    DirectX::XMStoreFloat4(&uboVS.cameraPosition, cameraPositionWS);
    uboVS.cameraPosition.w = 1.0f;

    D3D12_RANGE readRange = {0, 0};
    ThrowIfFailed(mUniformBuffer->Map(
        0, &readRange, reinterpret_cast<void**>(&mMappedUniformBuffer)));
    memcpy(mMappedUniformBuffer, &uboVS, sizeof(uboVS));
    mUniformBuffer->Unmap(0, &readRange);

    if (auto* model = mModel.Get())
    {
        UINT materialSlot = 0;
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
                    mCommandList->SetGraphicsRootDescriptorTable(4, sphereHandle);
                }
            }

            if (diffuseHandle.ptr != 0)
            {
                mCommandList->SetGraphicsRootDescriptorTable(3, diffuseHandle);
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
                    mCommandList->SetGraphicsRootDescriptorTable(5, aoHandle);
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
                DirectX::XMVectorSubtract(meshCenterWorld, cameraPositionWS);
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
    }

    // ---- Ray traced shadows (stage 4) ----
    if (mRtShadowsEnabled && mShadowPass.IsReady() && mTlas.IsValid())
    {
        D3D12_CPU_DESCRIPTOR_HANDLE shadowTarget(mRtvHeap->GetCPUDescriptorHandleForHeapStart());
        shadowTarget.ptr += static_cast<SIZE_T>(backbufferCount) * mRtvDescriptorSize;
        mShadowPass.Dispatch(mCommandList4, mTlas.GetGpuAddress(), shadowTarget);
    }

    // ---- Ray tracing debug overlay (stage 3): off by default now that the shadow pass
    //      is the real consumer. Set mRtDebugOverlay to inspect hit distances again. ----
    if (mRtDebugOverlay && mRtPipelineReady)
    {
        dispatchRaytracingDebug();
    }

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

void Renderer::onMouseButton(bool left, bool pressed, bool isRight)
{
    if (isRight)
    {
        mPanning = pressed;
    }
    else if (left)
    {
        mOrbiting = pressed;
    }
}

void Renderer::onMouseMove(int deltaX, int deltaY)
{
    if (mOrbiting)
    {
        const float sensitivity = 0.005f;
        const float limit = DirectX::XM_PIDIV2 - 0.01f;
        mCamYaw -= deltaX * sensitivity;
        mCamPitch += deltaY * sensitivity;
        mCamPitch = mCamPitch > limit ? limit : (mCamPitch < -limit ? -limit : mCamPitch);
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
        pan = DirectX::XMVectorAdd(
            pan, DirectX::XMVectorScale(right, -deltaX * scale));
        pan = DirectX::XMVectorAdd(
            pan, DirectX::XMVectorScale(up, deltaY * scale));
        DirectX::XMStoreFloat3(&mCamPan, pan);
    }
}

void Renderer::onMouseWheel(float delta)
{
    mCamDistance *= powf(0.9f, delta);
    mCamDistance = mCamDistance > 100.0f ? 100.0f : (mCamDistance < 0.2f ? 0.2f : mCamDistance);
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
    }
}

void Renderer::render()
{
    // Framelimit set to 60 fps
    tEnd = std::chrono::high_resolution_clock::now();
    float time =
        std::chrono::duration<float, std::milli>(tEnd - tStart).count();
    if (time < (1000.0f / 60.0f))
    {
        return;
    }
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
