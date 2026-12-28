#pragma once

#include "CrossWindow/CrossWindow.h"
#include "CrossWindow/Graphics.h"
#include "GlassWall.h"
#include "RaytracingAS.h"
#include "RaytracingAOGI.h"
#include "RaytracingShadow.h"
#include "SdkMeshModel.h"
#include "SpotLightConfig.h"
#include "ToonMaterials.h"
#include "UiRenderer.h"

#include <DirectXMath.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <direct.h>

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
    void onMouseMove(int x, int y, int deltaX, int deltaY);
    void onMouseWheel(float delta);
    void onKey(xwin::Key key, bool pressed, bool shift);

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

    // Cursor position in client pixels (used to place UI clicks).
    void queryMousePosition(int& x, int& y) const;

    SdkMeshModel mModel;
    BottomLevelAS mBlas;
    BottomLevelAS mGroundBlas;
    D3D12ResourcePtr mGroundVertexBuffer;
    D3D12ResourcePtr mGroundIndexBuffer;
    ToonMaterialSet mToonMaterials;
    GlassWall mGlassWall;
    D3D12ResourcePtr mGlassVertexBuffer;
    D3D12ResourcePtr mGlassIndexBuffer;
    // One-element float buffer containing 1.0; bound to the shadow visibility root SRV when
    // ray-traced shadows are unavailable so the shader can still perform a safe Load.
    D3D12ResourcePtr mShadowVisibilityFallback;
    UINT mGlassIndexCount = 0;
    ID3D12PipelineState* mGlassPipelineState;

    // Spotlight JSON config + the bottom-left control panel.
    SpotLightConfig mLightConfig;
    UiRenderer mUiRenderer;
    // SpotLightConfig::Output is copied into this upload buffer each frame and bound as
    // a StructuredBuffer SRV at t3.
    D3D12ResourcePtr mLightBuffer;
    UINT8* mMappedLightBuffer;

    // The water ground is a single quad in the model's local space (y = 0), so it shares
    // the model's world transform (Z mirror + Y offset) in both the rasterizer and the TLAS.
    struct GroundVertex
    {
        DirectX::XMFLOAT3 position;
        DirectX::XMFLOAT3 normal;
        DirectX::XMFLOAT2 uv;
    };
    static constexpr UINT kGroundVertexCount = 4;
    static constexpr UINT kGroundIndexCount = 6;
    static constexpr float kGroundHalfExtent = 400.0f;

    std::chrono::time_point<std::chrono::steady_clock> tStart, tEnd;
    float mElapsedTime = 0.0f;

    float mCamYaw = 0.0f;
    float mCamPitch = 0.0f;
    float mCamDistance = 2.5f;
    DirectX::XMFLOAT3 mCamPan = {0.0f, 0.0f, 0.0f};
    bool mOrbiting = false;
    bool mPanning = false;

    // Keep the eye slightly above the water plane so the orbit camera can never
    // see the scene from underneath the ground.
    static constexpr float kCameraGroundClearance = 0.05f;
    float cameraFloorY() const;
    float cameraPositionY() const;
    void clampCameraOrbitToGround();

    struct
    {
        DirectX::XMFLOAT4X4 projectionMatrix;
        DirectX::XMFLOAT4X4 modelMatrix;
        DirectX::XMFLOAT4X4 viewMatrix;
        DirectX::XMFLOAT4 cameraPosition;
        DirectX::XMFLOAT4X4 invViewProj;
        // xyz: direction from the scene towards the moon, w: angular radius in radians.
        DirectX::XMFLOAT4 moonDirection;
        // rgb: moonlight colour, a: ambient intensity (used as the ambient light for AO/GI).
        DirectX::XMFLOAT4 moonColor;
        // x: elapsed time, y: 1 in the reflection pass (hide the mirrored moon disk),
        // z/w: 1 / width, 1 / height.
        DirectX::XMFLOAT4 skyParams;
        // x: 1 when main-view AO/GI is enabled, y: GI strength, z: AO strength.
        DirectX::XMFLOAT4 aoGiParams;
        // x: 1 when a ray-traced shadow visibility buffer is bound, y: shadow strength.
        DirectX::XMFLOAT4 shadowParams;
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
    ID3D12PipelineState* mSkyPipelineState;
    ID3D12RootSignature* mWaterRootSignature;
    ID3D12PipelineState* mWaterPipelineState;

    // M0: linear-space HDR scene target + tonemap resolve.
    ID3D12Resource* mHdrTarget;
    D3D12_RESOURCE_STATES mHdrState;
    // Planar reflection target for the water surface (same size/format as the HDR target).
    ID3D12Resource* mReflectionTarget;
    D3D12_RESOURCE_STATES mReflectionState;
    ID3D12DescriptorHeap* mTonemapHeap;
    ID3D12RootSignature* mTonemapRootSignature;
    ID3D12PipelineState* mTonemapPipelineState;

    // Ray tracing capability probe (stage 0: detection only).
    // Resolved once after the device and command list exist. Every RT code path is
    // gated on mRaytracingSupported so the app keeps running on non-DXR hardware.
    void queryRaytracingSupport();
    void buildAccelerationStructures();

    TopLevelAS mTlas;
    // Instance IDs used by the per-instance shadow alpha-mask table (indexed in the shader
    // by InstanceID). The model is the only instance that uses alpha-tested geometry.
    UINT mModelInstanceId = 0;
    UINT mTlasInstanceCount = 0;
    // Kept so a resize can re-apply the alpha masks after the shadow passes recreate
    // their upload buffers.
    std::vector<UINT> mShadowInstanceAlphaMasks;

    // Stage 4: ray traced shadows. Owns its pipeline, visibility target and composite.
    RaytracingShadowPass mShadowPass;
    // A second resolve for the mirrored water camera, so the reflection target sees the
    // same ray-traced shadows as the main view. It has its own temporal history.
    RaytracingShadowPass mReflectionShadowPass;
    bool mRtShadowsEnabled = true;  // stage 4 ray traced shadows

    // Stage 6: main-view ray traced AO + one-bounce diffuse GI.
    RaytracingAOGIPass mAOGIPass;
    bool mRtAOGIEnabled = true;

    ID3D12Device5* mDevice5;                   // null when the device cannot do DXR
    ID3D12GraphicsCommandList4* mCommandList4; // null when the list cannot be upgraded
    D3D12_RAYTRACING_TIER mRaytracingTier;
    bool mRaytracingSupported;

    // Sync
    UINT mFrameIndex = 0;
    HANDLE mFenceEvent = nullptr;
    ID3D12Fence* mFence = nullptr;
    UINT64 mFenceValue = 0;
};
