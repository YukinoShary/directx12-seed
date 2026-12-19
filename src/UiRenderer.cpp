#include "UiRenderer.h"

#include <Windows.h>
#include <d3dcompiler.h>

#include <ResourceUploadBatch.h>

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

using namespace DirectX;

namespace
{
constexpr UINT kForegroundWhiteCell = 95;   // ASCII 127 slot, never drawn as text

XMFLOAT4 CellUv(UINT cell)
{
    const float u0 = static_cast<float>((cell % 16u) * 10u) / 160.0f;
    const float v0 = static_cast<float>((cell / 16u) * 16u) / 128.0f;
    const float u1 = u0 + 10.0f / 160.0f;
    const float v1 = v0 + 16.0f / 128.0f;
    return XMFLOAT4(u0, v0, u1, v1);
}
} // namespace

bool UiRenderer::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue,
    const std::string& shaderDirectory)
{
    Release();

    if (!device || !queue)
    {
        return false;
    }

    if (!CreateFontTexture(device, queue))
    {
        return false;
    }

    // ---- font SRV ----
    {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
        heapDesc.NumDescriptors = 1;
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mSrvHeap))))
        {
            return false;
        }
        mDescriptorSize = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(mFontTexture.Get(), &srvDesc,
            mSrvHeap->GetCPUDescriptorHandleForHeapStart());
    }

    // ---- dynamic vertex buffer (upload heap, persistently mapped) ----
    {
        mVertexCapacity = 65536;
        D3D12_HEAP_PROPERTIES heapProps = {};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = static_cast<UINT64>(mVertexCapacity) * sizeof(Vertex);
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE,
                &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                IID_PPV_ARGS(&mVertexBuffer))))
        {
            return false;
        }

        D3D12_RANGE readRange = {0, 0};
        if (FAILED(mVertexBuffer->Map(0, &readRange,
                reinterpret_cast<void**>(&mMappedVertices))))
        {
            return false;
        }
    }

    if (!CreatePipeline(device, shaderDirectory))
    {
        return false;
    }

    mReady = true;
    return true;
}

void UiRenderer::Release()
{
    if (mVertexBuffer && mMappedVertices)
    {
        mVertexBuffer->Unmap(0, nullptr);
    }
    mMappedVertices = nullptr;
    mVertexCapacity = 0;
    mVertexCount = 0;
    mDrawVertexCount = 0;
    mInFrame = false;
    mReady = false;
    mPipelineState.Reset();
    mRootSignature.Reset();
    mSrvHeap.Reset();
    mFontTexture.Reset();
    mVertexBuffer.Reset();
}

bool UiRenderer::CreateFontTexture(ID3D12Device* device, ID3D12CommandQueue* queue)
{
    // Build a 16x8 cell atlas with GDI (Consolas). GDI gives us a real font without
    // shipping a .spritefont asset; the RGB channels are discarded and the luminance
    // becomes the glyph alpha.
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(kAtlasWidth);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(kAtlasHeight);   // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screenDc = GetDC(nullptr);
    HDC memoryDc = CreateCompatibleDC(screenDc);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memoryDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!memoryDc || !dib || !bits)
    {
        if (memoryDc) DeleteDC(memoryDc);
        if (screenDc) ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldBitmap = SelectObject(memoryDc, dib);
    RECT fullRect = {0, 0, static_cast<LONG>(kAtlasWidth), static_cast<LONG>(kAtlasHeight)};
    HBRUSH blackBrush = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(memoryDc, &fullRect, blackBrush);
    DeleteObject(blackBrush);
    SetBkMode(memoryDc, OPAQUE);
    SetBkColor(memoryDc, RGB(0, 0, 0));
    SetTextColor(memoryDc, RGB(255, 255, 255));

    HFONT font = CreateFontA(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        FIXED_PITCH | FF_MODERN, "Consolas");
    HGDIOBJ oldFont = SelectObject(memoryDc, font);

    for (UINT i = 0; i < 95u; ++i)
    {
        char ch = static_cast<char>(32u + i);
        const UINT col = i % kAtlasColumns;
        const UINT row = i / kAtlasColumns;
        RECT cell = {
            static_cast<LONG>(col * kCellTextWidth),
            static_cast<LONG>(row * kCellTextHeight),
            static_cast<LONG>((col + 1) * kCellTextWidth),
            static_cast<LONG>((row + 1) * kCellTextHeight)};
        DrawTextA(memoryDc, &ch, 1, &cell,
            DT_LEFT | DT_TOP | DT_NOPREFIX | DT_SINGLELINE);
    }
    GdiFlush();

    std::vector<unsigned char> pixels(static_cast<size_t>(kAtlasWidth) * kAtlasHeight * 4u);
    const unsigned char* source = static_cast<const unsigned char*>(bits);
    for (UINT y = 0; y < kAtlasHeight; ++y)
    {
        for (UINT x = 0; x < kAtlasWidth; ++x)
        {
            const size_t index = (static_cast<size_t>(y) * kAtlasWidth + x) * 4u;
            const unsigned char blue = source[index + 0];
            const unsigned char green = source[index + 1];
            const unsigned char red = source[index + 2];
            const unsigned char luminance = std::max(red, std::max(green, blue));
            pixels[index + 0] = 255;
            pixels[index + 1] = 255;
            pixels[index + 2] = 255;
            pixels[index + 3] = luminance;
        }
    }

    // Solid white cell for rectangles (no glyph is assigned to this slot).
    {
        const UINT col = kForegroundWhiteCell % kAtlasColumns;
        const UINT row = kForegroundWhiteCell / kAtlasColumns;
        for (UINT y = row * kCellTextHeight; y < (row + 1) * kCellTextHeight; ++y)
        {
            for (UINT x = col * kCellTextWidth; x < (col + 1) * kCellTextWidth; ++x)
            {
                const size_t index = (static_cast<size_t>(y) * kAtlasWidth + x) * 4u;
                pixels[index + 0] = 255;
                pixels[index + 1] = 255;
                pixels[index + 2] = 255;
                pixels[index + 3] = 255;
            }
        }
    }

    SelectObject(memoryDc, oldFont);
    DeleteObject(font);
    SelectObject(memoryDc, oldBitmap);
    DeleteObject(dib);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);

    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = kAtlasWidth;
    desc.Height = kAtlasHeight;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mFontTexture))))
    {
        return false;
    }

    DirectX::ResourceUploadBatch upload(device);
    upload.Begin();
    D3D12_SUBRESOURCE_DATA textureData = {};
    textureData.pData = pixels.data();
    textureData.RowPitch = kAtlasWidth * 4u;
    textureData.SlicePitch = textureData.RowPitch * kAtlasHeight;
    upload.Upload(mFontTexture.Get(), 0, &textureData, 1);
    upload.Transition(mFontTexture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto finished = upload.End(queue);
    finished.wait();
    return true;
}

bool UiRenderer::CreatePipeline(ID3D12Device* device, const std::string& shaderDirectory)
{
    const std::string shaderPath = shaderDirectory + "\\shaders\\ui.hlsl";

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errors = nullptr;
#if defined(_DEBUG)
    const UINT compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    const UINT compileFlags = 0;
#endif
    const std::wstring wideShaderPath(shaderPath.begin(), shaderPath.end());
    if (FAILED(D3DCompileFromFile(wideShaderPath.c_str(), nullptr, nullptr, "VSMain",
            "vs_5_0", compileFlags, 0, &vsBlob, &errors)) ||
        FAILED(D3DCompileFromFile(wideShaderPath.c_str(), nullptr, nullptr, "PSMain",
            "ps_5_0", compileFlags, 0, &psBlob, &errors)))
    {
        if (errors)
        {
            OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
            errors->Release();
        }
        if (vsBlob) vsBlob->Release();
        if (psBlob) psBlob->Release();
        return false;
    }

    D3D12_DESCRIPTOR_RANGE1 srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 1;
    srvRange.BaseShaderRegister = 0;
    srvRange.RegisterSpace = 0;
    srvRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER1 parameter = {};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameter.DescriptorTable.NumDescriptorRanges = 1;
    parameter.DescriptorTable.pDescriptorRanges = &srvRange;

    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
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
    rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    rsDesc.Desc_1_1.NumParameters = 1;
    rsDesc.Desc_1_1.pParameters = &parameter;
    rsDesc.Desc_1_1.NumStaticSamplers = 1;
    rsDesc.Desc_1_1.pStaticSamplers = &sampler;

    ID3DBlob* signature = nullptr;
    ID3DBlob* sigError = nullptr;
    if (FAILED(D3D12SerializeVersionedRootSignature(&rsDesc, &signature, &sigError)) ||
        FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(),
            signature->GetBufferSize(), IID_PPV_ARGS(&mRootSignature))))
    {
        if (sigError) sigError->Release();
        if (signature) signature->Release();
        vsBlob->Release();
        psBlob->Release();
        return false;
    }
    signature->Release();
    if (sigError) sigError->Release();

    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16,
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = mRootSignature.Get();
    psoDesc.InputLayout = {inputLayout, _countof(inputLayout)};
    psoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
    psoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
    psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    psoDesc.RasterizerState.FrontCounterClockwise = FALSE;
    psoDesc.RasterizerState.DepthClipEnable = TRUE;
    psoDesc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    psoDesc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    psoDesc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    psoDesc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    psoDesc.DepthStencilState.DepthEnable = FALSE;
    psoDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    psoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    psoDesc.DepthStencilState.StencilEnable = FALSE;
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    psoDesc.SampleDesc.Count = 1;

    const HRESULT hr = device->CreateGraphicsPipelineState(&psoDesc,
        IID_PPV_ARGS(&mPipelineState));
    vsBlob->Release();
    psBlob->Release();
    return SUCCEEDED(hr);
}

void UiRenderer::Begin(int width, int height)
{
    mWidth = width;
    mHeight = height;
    mVertexCount = 0;
    mDrawVertexCount = 0;
    mInFrame = true;
}

void UiRenderer::PushQuad(float x0, float y0, float x1, float y1,
    float u0, float v0, float u1, float v1,
    const DirectX::XMFLOAT4& color)
{
    if (!mInFrame || !mMappedVertices || mVertexCount + 6u > mVertexCapacity ||
        mWidth <= 0 || mHeight <= 0)
    {
        return;
    }

    const float nx0 = (x0 / static_cast<float>(mWidth)) * 2.0f - 1.0f;
    const float nx1 = (x1 / static_cast<float>(mWidth)) * 2.0f - 1.0f;
    const float ny0 = 1.0f - (y0 / static_cast<float>(mHeight)) * 2.0f;
    const float ny1 = 1.0f - (y1 / static_cast<float>(mHeight)) * 2.0f;

    Vertex* v = mMappedVertices + mVertexCount;
    v[0] = {{nx0, ny0}, {u0, v0}, color};
    v[1] = {{nx1, ny0}, {u1, v0}, color};
    v[2] = {{nx1, ny1}, {u1, v1}, color};
    v[3] = {{nx0, ny0}, {u0, v0}, color};
    v[4] = {{nx1, ny1}, {u1, v1}, color};
    v[5] = {{nx0, ny1}, {u0, v1}, color};
    mVertexCount += 6u;
}

void UiRenderer::AddRect(float x, float y, float width, float height,
    const DirectX::XMFLOAT4& color)
{
    const XMFLOAT4 uv = CellUv(kForegroundWhiteCell);
    PushQuad(x, y, x + width, y + height, uv.x, uv.y, uv.z, uv.w, color);
}

void UiRenderer::AddText(float x, float y, const char* text,
    const DirectX::XMFLOAT4& color)
{
    if (!text)
    {
        return;
    }

    float penX = x;
    for (const char* p = text; *p != '\0'; ++p)
    {
        unsigned char ch = static_cast<unsigned char>(*p);
        if (ch == '\n')
        {
            penX = x;
            y += kCellHeight;
            continue;
        }
        if (ch < 32u || ch > 126u)
        {
            ch = '?';
        }
        const UINT cell = static_cast<UINT>(ch - 32u);
        const XMFLOAT4 uv = CellUv(cell);
        PushQuad(penX, y, penX + kCellWidth, y + kCellHeight,
            uv.x, uv.y, uv.z, uv.w, color);
        penX += kCellWidth;
    }
}

float UiRenderer::GetTextWidth(const char* text) const
{
    if (!text)
    {
        return 0.0f;
    }
    return static_cast<float>(std::strlen(text)) * kCellWidth;
}

void UiRenderer::End()
{
    mDrawVertexCount = mInFrame ? mVertexCount : 0u;
    mInFrame = false;
}

void UiRenderer::Render(ID3D12GraphicsCommandList* commandList)
{
    if (!mReady || !commandList || mDrawVertexCount == 0u || !mSrvHeap)
    {
        return;
    }

    D3D12_VIEWPORT viewport = {};
    viewport.Width = static_cast<float>(mWidth);
    viewport.Height = static_cast<float>(mHeight);
    viewport.MaxDepth = 1.0f;
    D3D12_RECT scissor = {0, 0, static_cast<LONG>(mWidth), static_cast<LONG>(mHeight)};
    commandList->RSSetViewports(1, &viewport);
    commandList->RSSetScissorRects(1, &scissor);

    ID3D12DescriptorHeap* heaps[] = {mSrvHeap.Get()};
    commandList->SetDescriptorHeaps(_countof(heaps), heaps);
    commandList->SetGraphicsRootSignature(mRootSignature.Get());
    commandList->SetPipelineState(mPipelineState.Get());
    commandList->SetGraphicsRootDescriptorTable(
        0, mSrvHeap->GetGPUDescriptorHandleForHeapStart());

    D3D12_VERTEX_BUFFER_VIEW vbv = {};
    vbv.BufferLocation = mVertexBuffer->GetGPUVirtualAddress();
    vbv.SizeInBytes = mVertexCapacity * sizeof(Vertex);
    vbv.StrideInBytes = sizeof(Vertex);
    commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commandList->IASetVertexBuffers(0, 1, &vbv);
    commandList->DrawInstanced(mDrawVertexCount, 1, 0, 0);
}
