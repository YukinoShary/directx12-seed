#pragma once

// Small immediate-mode 2D overlay used by the spotlight control panel.
// It only draws screen-space coloured quads and ASCII text (from a GDI-built glyph atlas);
// it is not a general UI framework.
//
// Usage per frame:
//   Begin(width, height);
//   AddRect(...); AddText(...);
//   End();
//   ... render the scene ...
//   Render(commandList);   // after tonemap, into the back buffer

#include <d3d12.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <string>

class UiRenderer
{
public:
	static constexpr float kCellWidth = 10.0f;
	static constexpr float kCellHeight = 16.0f;

	bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue,
		const std::string& shaderDirectory);
	void Release();

	void Begin(int width, int height);
	void AddRect(float x, float y, float width, float height,
		const DirectX::XMFLOAT4& color);
	void AddText(float x, float y, const char* text,
		const DirectX::XMFLOAT4& color);
	float GetTextWidth(const char* text) const;
	float GetCellHeight() const { return kCellHeight; }
	void End();

	void Render(ID3D12GraphicsCommandList* commandList);

private:
	struct Vertex
	{
		DirectX::XMFLOAT2 position;
		DirectX::XMFLOAT2 uv;
		DirectX::XMFLOAT4 color;
	};

	bool CreateFontTexture(ID3D12Device* device, ID3D12CommandQueue* queue);
	bool CreatePipeline(ID3D12Device* device, const std::string& shaderDirectory);
	void PushQuad(float x0, float y0, float x1, float y1,
		float u0, float v0, float u1, float v1,
		const DirectX::XMFLOAT4& color);

	Microsoft::WRL::ComPtr<ID3D12RootSignature> mRootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> mPipelineState;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mSrvHeap;
	Microsoft::WRL::ComPtr<ID3D12Resource> mFontTexture;
	Microsoft::WRL::ComPtr<ID3D12Resource> mVertexBuffer;

	Vertex* mMappedVertices = nullptr;
	UINT mVertexCapacity = 0;
	UINT mVertexCount = 0;
	UINT mDrawVertexCount = 0;
	int mWidth = 0;
	int mHeight = 0;
	bool mInFrame = false;
	bool mReady = false;

	UINT mDescriptorSize = 0;
	// Atlas layout: 16 columns x 8 rows of 10x16 cells. Cell 95 is a solid white cell
	// used for untextured rectangles.
	static constexpr UINT kAtlasColumns = 16;
	static constexpr UINT kAtlasRows = 8;
	static constexpr UINT kCellTextWidth = 10;
	static constexpr UINT kCellTextHeight = 16;
	static constexpr UINT kAtlasWidth = kAtlasColumns * kCellTextWidth;
	static constexpr UINT kAtlasHeight = kAtlasRows * kCellTextHeight;
};
