#pragma once

#include <d3d12.h>
#include <memory>
#include <string>
#include <CommonStates.h>
#include <Effects.h>
#include <EffectPipelineStateDescription.h>
#include <GraphicsMemory.h>
#include <Model.h>
#include <RenderTargetState.h>

class SdkMeshModel
{
public:
	bool LoadFromFile(ID3D12Device* device, ID3D12CommandQueue* commandQueue, const std::wstring& filePath, float yOffset = 0.0f);
	DirectX::Model* Get() const { return m_model.get(); }
	ID3D12DescriptorHeap* GetTextureHeap() const { return m_textureFactory ? m_textureFactory->Heap() : nullptr; }
	ID3D12DescriptorHeap* GetSamplerHeap() const { return m_commonStates ? m_commonStates->Heap() : nullptr; }
	float GetYOffset() const { return m_yOffset; }

private:
	std::unique_ptr<DirectX::Model> m_model;
	std::unique_ptr<DirectX::GraphicsMemory> m_graphicsMemory;
	std::unique_ptr<DirectX::CommonStates> m_commonStates;
	std::unique_ptr<DirectX::EffectTextureFactory> m_textureFactory;
	float m_yOffset = 0.0f;
};
