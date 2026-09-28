#pragma once
#include <string>
#include <memory>
#include <d3d12.h>
#include <Model.h>
#include <ResourceUploadBatch.h>
#include <GraphicsMemory.h>

namespace DirectX12Seed
{
    class ModelLoader
    {
    public:
        ModelLoader(ID3D12Device* device);
        ~ModelLoader();

        std::unique_ptr<DirectX::Model> LoadModel(const std::wstring& filePath, ID3D12Device* device, DirectX::ResourceUploadBatch& resourceUpload);

    private:
        std::unique_ptr<DirectX::GraphicsMemory> mGraphicsMemory;
    };
}
