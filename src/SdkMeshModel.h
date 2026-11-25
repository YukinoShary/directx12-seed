#pragma once

#include <d3d12.h>
#include <memory>
#include <string>
#include <vector>
#include <CommonStates.h>
#include <Effects.h>
#include <EffectPipelineStateDescription.h>
#include <GraphicsMemory.h>
#include <Model.h>
#include <RenderTargetState.h>

class SdkMeshModel
{
public:
	bool LoadFromFile(ID3D12Device* device, ID3D12CommandQueue* commandQueue, const std::wstring& filePath, float yOffset = 0.0f,
		const std::vector<std::wstring>& extraTextures = {});
	DirectX::Model* Get() const { return m_model.get(); }
	ID3D12DescriptorHeap* GetTextureHeap() const { return m_textureFactory ? m_textureFactory->Heap() : nullptr; }
	ID3D12DescriptorHeap* GetSamplerHeap() const { return m_commonStates ? m_commonStates->Heap() : nullptr; }
	float GetYOffset() const { return m_yOffset; }

	// Extra textures (e.g. MMD sphere maps) are appended to the model's texture heap.
	DirectX::EffectTextureFactory* GetTextureFactory() const { return m_textureFactory.get(); }
	size_t GetModelTextureCount() const { return m_model ? m_model->textureNames.size() : 0; }
	D3D12_GPU_DESCRIPTOR_HANDLE GetGpuTextureHandle(size_t index) const
	{
		if (!m_textureFactory)
		{
			D3D12_GPU_DESCRIPTOR_HANDLE empty = {};
			return empty;
		}
		return m_textureFactory->GetGpuDescriptorHandle(index);
	}

	// Baked AO map for a diffuse texture index; empty handle when there is none.
	D3D12_GPU_DESCRIPTOR_HANDLE GetAoHandleForTexture(size_t diffuseTextureIndex) const
	{
		D3D12_GPU_DESCRIPTOR_HANDLE empty = {};
		if (!m_textureFactory || diffuseTextureIndex >= m_aoTextureIndex.size())
		{
			return empty;
		}
		const int slot = m_aoTextureIndex[diffuseTextureIndex];
		if (slot < 0)
		{
			return empty;
		}
		return m_textureFactory->GetGpuDescriptorHandle(m_aoDescriptorBase + static_cast<size_t>(slot));
	}

private:
	std::unique_ptr<DirectX::Model> m_model;
	std::unique_ptr<DirectX::GraphicsMemory> m_graphicsMemory;
	std::unique_ptr<DirectX::CommonStates> m_commonStates;
	std::unique_ptr<DirectX::EffectTextureFactory> m_textureFactory;
	UINT m_aoDescriptorBase = 0;
	std::vector<int> m_aoTextureIndex;
	float m_yOffset = 0.0f;
};
