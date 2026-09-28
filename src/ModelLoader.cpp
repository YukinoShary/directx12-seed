#include "ModelLoader.h"
#include <direct.h>
#include <io.h>
#include <vector>
#include <iostream>
#include <Model.h>

namespace DirectX12Seed
{
    namespace
    {
        bool FileExists(const std::wstring& path)
        {
            return _waccess(path.c_str(), 0) == 0;
        }

        std::wstring GetCurrentWorkingDirectory()
        {
            wchar_t buffer[1024] = {};
            if (_wgetcwd(buffer, 1024))
            {
                return buffer;
            }

            return L"";
        }

        std::wstring GetFilename(const std::wstring& path)
        {
            const size_t pos = path.find_last_of(L"\\/");
            return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
        }

        std::wstring ResolveModelPath(const std::wstring& filePath)
        {
            if (FileExists(filePath))
            {
                return filePath;
            }

            const std::wstring cwd = GetCurrentWorkingDirectory();
            const std::wstring filename = GetFilename(filePath);
            std::vector<std::wstring> candidates;

            if (!cwd.empty())
            {
                candidates.push_back(cwd + L"\\" + filePath);
                candidates.push_back(cwd + L"\\assets\\" + filename);
                candidates.push_back(cwd + L"\\..\\assets\\" + filename);
                candidates.push_back(cwd + L"\\..\\..\\assets\\" + filename);
            }

            for (const auto& candidate : candidates)
            {
                if (FileExists(candidate))
                {
                    return candidate;
                }
            }

            return filePath;
        }
    }

    ModelLoader::ModelLoader(ID3D12Device* device)
    {
        mGraphicsMemory = std::make_unique<DirectX::GraphicsMemory>(device);
    }

    ModelLoader::~ModelLoader()
    {
    }

    std::unique_ptr<DirectX::Model> ModelLoader::LoadModel(const std::wstring& filePath, ID3D12Device* device, DirectX::ResourceUploadBatch& resourceUpload)
    {
        try
        {
            const std::wstring resolvedPath = ResolveModelPath(filePath);
            auto model = DirectX::Model::CreateFromSDKMESH(device, resolvedPath.c_str(), DirectX::ModelLoader_Default);
            std::wcout << L"Successfully loaded model from: " << resolvedPath << std::endl;
            return model;
        }
        catch (std::exception& e)
        {
            std::wcerr << L"Failed to load SDKMESH model: " << filePath << L" (" << e.what() << L")" << std::endl;
            return nullptr;
        }
    }
}
