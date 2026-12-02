#pragma once

#include "CrossWindow/CrossWindow.h"
#include "CrossWindow/Graphics.h"
#include "RaytracingAS.h"
#include "RaytracingShadow.h"
#include "SdkMeshModel.h"
#include "ToonMaterials.h"

#include <DirectXMath.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <direct.h>
#include "../build/Light.h"

// Common Utils

inline std::vector<char> readFile(const std::string& filename)
{
    std::ifstream file(filename, std::ios::ate | std::ios::binary);
    bool exists = (bool)file;

    if (!exists || !file.is_open())
    {
        throw std::runtime_error("failed to open file!");
    }

    size_t fileSize = (size_t)file.tellg();
    std::vector<char> buffer(fileSize);

    file.seekg(0);
    file.read(buffer.data(), fileSize);

    file.close();

    return buffer;
};

// Renderer

class Renderer
{
  public:
    Renderer(xwin::Window& window);

    ~Renderer();

    // Render onto the render target
    void render();

    // Resize the window and internal data structures
    void resize(unsigned width, unsigned height);

    // Mouse camera controls: left drag orbits, right drag pans, wheel zooms
    void onMouseButton(bool left, bool pressed, bool isRight);
    void onMouseMove(int deltaX, int deltaY);
    void onMouseWheel(float delta);

  protected:
    // Initialize your Graphics API
    void initializeAPI(xwin::Window& window);

    // Destroy any Graphics API data structures used in this example
    void destroyAPI();

    // Initialize any resources such as VBOs, IBOs, used in this example
    void initializeResources();

    // Destroy any resources used in this example
    void destroyResources();

    // Create graphics API specific data structures to send commands to the GPU
    void createCommands();

    // Set up commands used when rendering frame by this app
    void setupCommands();

    // Destroy all commands
    void destroyCommands();

    // Set up the FrameBuffer
    void initFrameBuffer();

    void destroyFrameBuffer();

    // Set up the RenderPass
    void createRenderPass();

    void createSynchronization();

    // Set up the swapchain
    void setupSwapchain(unsigned width, unsigned height);

    SdkMeshModel mModel;
    BottomLevelAS mBlas;
    ToonMaterialSet mToonMaterials;

    std::chrono::time_point<std::chrono::steady_clock> tStart, tEnd;
    float mElapsedTime = 0.0f;

    float mCamYaw = 0.0f;
    float mCamPitch = 0.0f;
    float mCamDistance = 2.5f;
    DirectX::XMFLOAT3 mCamPan = {0.0f, 0.0f, 0.0f};
    bool mOrbiting = false;
    bool mPanning = false;

    struct
    {
        DirectX::XMFLOAT4X4 projectionMatrix;
        DirectX::XMFLOAT4X4 modelMatrix;
        DirectX::XMFLOAT4X4 viewMatrix;
        DirectX::XMFLOAT4 cameraPosition;
    } uboVS;

    struct alignas(16)
    {
        DirectX::XMFLOAT4 color;
        DirectX::XMFLOAT4 specular;
        DirectX::XMFLOAT4 ambient;
        DirectX::XMFLOAT4 emissive;
        // x: toon type (0 none/1 texture/2 internal), y: toon index,
        // z: sphere mode, w: edge size (0 = no edge)
        DirectX::XMFLOAT4 toon;
        DirectX::XMFLOAT4 edgeColor;
        // x: 1 when a baked AO map is bound to t2
        DirectX::XMFLOAT4 extra;
    } mMaterialCB;

    static constexpr UINT kMaterialSlotCount = 512;
    static constexpr UINT kMaterialSlotStride = (sizeof(mMaterialCB) + 255) & ~255u;

    static const UINT backbufferCount = 2;

    xwin::Window* mWindow;
    unsigned mWidth, mHeight;

    // Initialization
    IDXGIFactory4* mFactory;
    IDXGIAdapter1* mAdapter;
#if defined(_DEBUG)
    ID3D12Debug1* mDebugController;
    ID3D12DebugDevice* mDebugDevice;
#endif
    ID3D12Device* mDevice;
    ID3D12CommandQueue* mCommandQueue;
    ID3D12CommandAllocator* mCommandAllocator;
    ID3D12GraphicsCommandList* mCommandList;

    // Current Frame
    UINT mCurrentBuffer;
    ID3D12DescriptorHeap* mRtvHeap;
    ID3D12DescriptorHeap* mDsvHeap;
    ID3D12Resource* mRenderTargets[backbufferCount];
    ID3D12Resource* mDepthStencil;
    IDXGISwapChain3* mSwapchain;

    // Resources
    D3D12_VIEWPORT mViewport;
    D3D12_RECT mSurfaceSize;

    ID3D12Resource* mUniformBuffer;
    ID3D12Resource* mMaterialBuffer;
    ID3D12Resource* mPointLightBuffer;
    ID3D12DescriptorHeap* mUniformBufferHeap;
    UINT mSphereBaseIndex;
    std::map<std::string, UINT> mSphereTextureIndex;
    UINT8* mMappedUniformBuffer;
    UINT8* mMappedMaterialBuffer;
    UINT mCbvSrvDescriptorSize;
    UINT mTextureDescriptorBase;

    UINT mRtvDescriptorSize;
    ID3D12RootSignature* mRootSignature;
    ID3D12PipelineState* mPipelineState;
    ID3D12PipelineState* mTransparentPipelineState;
    ID3D12PipelineState* mDepthOnlyPipelineState;

    // M0: linear-space HDR scene target + tonemap resolve.
    ID3D12Resource* mHdrTarget;
    D3D12_RESOURCE_STATES mHdrState;
    ID3D12DescriptorHeap* mTonemapHeap;
    ID3D12RootSignature* mTonemapRootSignature;
    ID3D12PipelineState* mTonemapPipelineState;

    // Ray tracing capability probe (stage 0: detection only).
    // Resolved once after the device and command list exist. Every RT code path is
    // gated on mRaytracingSupported so the app keeps running on non-DXR hardware.
    void queryRaytracingSupport();
    void buildAccelerationStructures();

    // Stage 3: ray tracing pipeline (TLAS + debug dispatch).
    struct RTCameraConstants
    {
        DirectX::XMFLOAT4 position;
        DirectX::XMFLOAT4 right;
        DirectX::XMFLOAT4 up;
        DirectX::XMFLOAT4 forward;
        DirectX::XMFLOAT4 params;   // x: tan(fovX/2), y: tan(fovY/2)
    };

    void createRaytracingPipeline();
    void releaseRaytracingPipeline();
    void dispatchRaytracingDebug();

    TopLevelAS mTlas;
    bool mRtPipelineReady;
    bool mRtTlasSrvPending;
    ID3D12RootSignature* mRtRootSignature;
    ID3D12StateObject* mRtStateObject;
    ID3D12StateObjectProperties* mRtStateObjectProps;
    D3D12ResourcePtr mRtSbtBuffer;
    D3D12ResourcePtr mRtConstantBuffer;
    RTCameraConstants* mRtMappedConstants;
    ID3D12Resource* mRtOutputTexture;
    D3D12_RESOURCE_STATES mRtOutputState;
    ID3D12DescriptorHeap* mRtHeap;
    ID3D12PipelineState* mRtBlitPipelineState;
    D3D12_GPU_VIRTUAL_ADDRESS mRtRayGenAddress;
    D3D12_GPU_VIRTUAL_ADDRESS mRtMissAddress;
    D3D12_GPU_VIRTUAL_ADDRESS mRtHitGroupAddress;
    RTCameraConstants mRtCamera;

    // Stage 4: ray traced shadows. Owns its pipeline, visibility target and composite.
    RaytracingShadowPass mShadowPass;
    bool mRtDebugOverlay = false;   // stage 3 hit-distance preview, off by default
    bool mRtShadowsEnabled = true;  // stage 4 ray traced shadows

    ID3D12Device5* mDevice5;                   // null when the device cannot do DXR
    ID3D12GraphicsCommandList4* mCommandList4; // null when the list cannot be upgraded
    D3D12_RAYTRACING_TIER mRaytracingTier;
    bool mRaytracingSupported;

    // Sync
    UINT mFrameIndex;
    HANDLE mFenceEvent;
    ID3D12Fence* mFence;
    UINT64 mFenceValue;
};