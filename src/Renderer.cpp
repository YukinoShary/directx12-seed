#include "Renderer.h"

#include <cstring>
#include <d3dcompiler.h>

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
    mMappedUniformBuffer = nullptr;
    mMappedMaterialBuffer = nullptr;

    mRootSignature = nullptr;
    mPipelineState = nullptr;
    mTransparentPipelineState = nullptr;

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
        rtvHeapDesc.NumDescriptors = backbufferCount;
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

        D3D12_STATIC_SAMPLER_DESC samplerDesc = {};
        samplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplerDesc.MipLODBias = 0.0f;
        samplerDesc.MaxAnisotropy = 1;
        samplerDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplerDesc.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        samplerDesc.MinLOD = 0.0f;
        samplerDesc.MaxLOD = D3D12_FLOAT32_MAX;
        samplerDesc.ShaderRegister = 0;
        samplerDesc.RegisterSpace = 0;
        samplerDesc.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_PARAMETER1 rootParameters[4] = {};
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

    // Load SDKMESH before creating the PSO so its vertex declaration is available.
    constexpr float kModelYOffset = -0.8f;
    if (!mModel.LoadFromFile(mDevice, mCommandQueue, L"assets\\Luna_End.sdkmesh",
                             kModelYOffset))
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
        std::wstring vertPath = wpath + L"assets\\model_lit.vert.hlsl";
        std::wstring fragPath = wpath + L"assets\\model_lit.frag.hlsl";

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
        materialResourceDesc.Width = (sizeof(mMaterialCB) + 255) & ~255;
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

        D3D12_CONSTANT_BUFFER_VIEW_DESC materialCbvDesc = {};
        materialCbvDesc.BufferLocation = mMaterialBuffer->GetGPUVirtualAddress();
        materialCbvDesc.SizeInBytes = (sizeof(mMaterialCB) + 255) & ~255;

        D3D12_CPU_DESCRIPTOR_HANDLE materialCbvHandle(
            mUniformBufferHeap->GetCPUDescriptorHandleForHeapStart());
        materialCbvHandle.ptr += mCbvSrvDescriptorSize;
        mDevice->CreateConstantBufferView(&materialCbvDesc, materialCbvHandle);

        D3D12_RANGE readRange = {0, 0};
        mMaterialCB.color = DirectX::XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
        ThrowIfFailed(mMaterialBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedMaterialBuffer)));
        memcpy(mMappedMaterialBuffer, &mMaterialCB, sizeof(mMaterialCB));
        mMaterialBuffer->Unmap(0, nullptr);

        ThrowIfFailed(mUniformBuffer->Map(
            0, &readRange, reinterpret_cast<void**>(&mMappedUniformBuffer)));
        memcpy(mMappedUniformBuffer, &uboVS, sizeof(uboVS));
        mUniformBuffer->Unmap(0, nullptr);

        constexpr UINT kPointLightCount = 4;
        DirectX12Seed::Light::PointLight pointLights[kPointLightCount] = {};
        pointLights[0] = DirectX12Seed::Light::createPointLight();
        pointLights[1].position = {0.0f, 1.8f, 1.2f};
        pointLights[1].Range = 8.0f;
        pointLights[1].color = {1.0f, 0.95f, 0.9f};
        pointLights[1].Intensity = 2.2f;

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
        transparentDepthStencilDesc.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        transparentPsoDesc.DepthStencilState = transparentDepthStencilDesc;

        ThrowIfFailed(mDevice->CreateGraphicsPipelineState(
            &transparentPsoDesc, IID_PPV_ARGS(&mTransparentPipelineState)));

        if (vertexShader)
            vertexShader->Release();
        if (pixelShader)
            pixelShader->Release();
        if (errors)
            errors->Release();
    }

    createCommands();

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

    ID3D12DescriptorHeap* pDescriptorHeaps[] = {mUniformBufferHeap};
    if (auto* texHeap = mModel.GetTextureHeap())
    {
        ID3D12DescriptorHeap* heaps[] = {texHeap};
        mCommandList->SetDescriptorHeaps(_countof(heaps), heaps);
        mCommandList->SetGraphicsRootDescriptorTable(
            3, texHeap->GetGPUDescriptorHandleForHeapStart());
    }
    else
    {
        mCommandList->SetDescriptorHeaps(_countof(pDescriptorHeaps),
                                         pDescriptorHeaps);
    }

    mCommandList->SetGraphicsRootConstantBufferView(
        0, mUniformBuffer->GetGPUVirtualAddress());
    mCommandList->SetGraphicsRootConstantBufferView(
        1, mMaterialBuffer->GetGPUVirtualAddress());
    mCommandList->SetGraphicsRootShaderResourceView(
        2, mPointLightBuffer->GetGPUVirtualAddress());

    // Indicate that the back buffer will be used as a render target.
    D3D12_RESOURCE_BARRIER renderTargetBarrier;
    renderTargetBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    renderTargetBarrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    renderTargetBarrier.Transition.pResource = mRenderTargets[mFrameIndex];
    renderTargetBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    renderTargetBarrier.Transition.StateAfter =
        D3D12_RESOURCE_STATE_RENDER_TARGET;
    renderTargetBarrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    mCommandList->ResourceBarrier(1, &renderTargetBarrier);

    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle(
        mRtvHeap->GetCPUDescriptorHandleForHeapStart());
    rtvHandle.ptr = rtvHandle.ptr + (mFrameIndex * mRtvDescriptorSize);
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle(
        mDsvHeap->GetCPUDescriptorHandleForHeapStart());
    mCommandList->OMSetRenderTargets(1, &rtvHandle, FALSE, &dsvHandle);

    // Record commands.
    const float clearColor[] = {0.2f, 0.2f, 0.2f, 1.0f};
    mCommandList->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);
    mCommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    const DirectX::XMMATRIX world =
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
        auto drawPart = [&](const DirectX::ModelMeshPart* part)
        {
            if (!part)
            {
                return;
            }

            DirectX::XMFLOAT4 materialColor(1.0f, 1.0f, 1.0f, 1.0f);
            DirectX::XMFLOAT4 materialSpecular(0.0f, 0.0f, 0.0f, 0.0f);
            if (part->materialIndex < model->materials.size())
            {
                const auto& mat = model->materials[part->materialIndex];
                materialColor = DirectX::XMFLOAT4(mat.diffuseColor.x, mat.diffuseColor.y,
                                                  mat.diffuseColor.z, mat.alphaValue);
                materialSpecular = DirectX::XMFLOAT4(mat.specularColor.x, mat.specularColor.y,
                                                     mat.specularColor.z, mat.specularPower);
            }

            mMaterialCB.color = materialColor;
            mMaterialCB.specular = materialSpecular;
            D3D12_RANGE materialReadRange = {0, 0};
            ThrowIfFailed(mMaterialBuffer->Map(
                0, &materialReadRange,
                reinterpret_cast<void**>(&mMappedMaterialBuffer)));
            memcpy(mMappedMaterialBuffer, &mMaterialCB, sizeof(mMaterialCB));
            mMaterialBuffer->Unmap(0, &materialReadRange);

            if (auto* textureHeap = mModel.GetTextureHeap())
            {
                auto textureHandle = model->GetGpuTextureHandleForMaterialIndex(
                    part->materialIndex, textureHeap, mCbvSrvDescriptorSize, 0);
                if (textureHandle.ptr != 0)
                {
                    mCommandList->SetGraphicsRootDescriptorTable(3, textureHandle);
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

        mCommandList->SetPipelineState(mTransparentPipelineState);
        for (const auto& item : alphaDrawItems)
        {
            drawPart(item.part);
        }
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