#include "SdkMeshModel.h"

#include <Windows.h>
#include <direct.h>
#include <io.h>
#include <iostream>
#include <ResourceUploadBatch.h>

namespace
{
	void LogMessage(const std::wstring& message)
	{
		std::wcerr << message << std::endl;
		OutputDebugStringW((message + L"\n").c_str());
	}

	void LogMessage(const std::string& message)
	{
		std::cerr << message << std::endl;
		OutputDebugStringA((message + "\n").c_str());
	}

	bool FileExists(const std::wstring& path)
	{
		return _waccess(path.c_str(), 0) == 0;
	}

	std::wstring GetCurrentDirectoryPath()
	{
		wchar_t buffer[1024] = {};
		if (_wgetcwd(buffer, 1024))
		{
			return buffer;
		}

		return L"";
	}

	std::wstring GetFileNameOnly(const std::wstring& path)
	{
		const size_t pos = path.find_last_of(L"\\/");
		return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
	}

	std::wstring GetDirectoryOnly(const std::wstring& path)
	{
		const size_t pos = path.find_last_of(L"\\/");
		return (pos == std::wstring::npos) ? L"" : path.substr(0, pos);
	}

	std::wstring GetBaseName(const std::wstring& path)
	{
		const size_t pos = path.find_last_of(L"\\/");
		return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
	}

	std::wstring GetExtensionLower(const std::wstring& fileName)
	{
		std::wstring ext;
		const size_t dot = fileName.find_last_of(L'.');
		if (dot != std::wstring::npos)
		{
			ext = fileName.substr(dot);
			for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
		}
		return ext;
	}

	std::wstring GetAsciiPrefix(const std::wstring& fileName)
	{
		const size_t dot = fileName.find_last_of(L'.');
		const std::wstring stem = (dot == std::wstring::npos) ? fileName : fileName.substr(0, dot);
		std::wstring prefix;
		for (wchar_t ch : stem)
		{
			if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'-')
			{
				prefix.push_back(static_cast<wchar_t>(towlower(ch)));
			}
			else
			{
				break;
			}
		}
		return prefix;
	}

	std::wstring NormalizeRelativePath(const std::wstring& path)
	{
		std::wstring normalized = path;
		for (auto& ch : normalized)
		{
			if (ch == L'/')
			{
				ch = L'\\';
			}
		}
		return normalized;
	}

	std::wstring JoinPath(const std::wstring& a, const std::wstring& b)
	{
		if (a.empty()) return b;
		if (b.empty()) return a;

		if (a.back() == L'\\' || a.back() == L'/')
			return a + b;

		return a + L"\\" + b;
	}

	bool DirectoryExists(const std::wstring& path)
	{
		const DWORD attrs = GetFileAttributesW(path.c_str());
		return attrs != INVALID_FILE_ATTRIBUTES &&
			((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
	}

	void EnsureDirectoryForFile(const std::wstring& filePath)
	{
		const size_t pos = filePath.find_last_of(L"\\/");
		if (pos == std::wstring::npos)
			return;

		const std::wstring dir = filePath.substr(0, pos);
		if (!dir.empty() && !DirectoryExists(dir))
		{
			_wmkdir(dir.c_str());
		}
	}

	bool FindTextureAliasInDirectory(const std::wstring& searchDir,
		const std::wstring& wantedExt,
		const std::wstring& wantedPrefix,
		std::wstring& outFullPath)
	{
		const std::wstring pattern = JoinPath(searchDir, L"*");
		WIN32_FIND_DATAW findData = {};
		HANDLE hFind = FindFirstFileW(pattern.c_str(), &findData);
		if (hFind == INVALID_HANDLE_VALUE)
			return false;

		do
		{
			if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
				continue;

			const std::wstring candName = findData.cFileName;
			const std::wstring candExt = GetExtensionLower(candName);
			if (!wantedExt.empty() && candExt != wantedExt)
				continue;

			const std::wstring candPrefix = GetAsciiPrefix(candName);
			if (!wantedPrefix.empty() && candPrefix != wantedPrefix)
				continue;

			outFullPath = JoinPath(searchDir, candName);
			FindClose(hFind);
			return true;
		} while (FindNextFileW(hFind, &findData));

		FindClose(hFind);
		return false;
	}

	bool IsValidDDSFile(const std::wstring& filePath)
	{
		FILE* fp = nullptr;
		if (_wfopen_s(&fp, filePath.c_str(), L"rb") != 0 || !fp)
			return false;

		unsigned char magic[4] = {};
		const size_t readCount = fread(magic, 1, 4, fp);
		fclose(fp);

		return readCount == 4 && magic[0] == 'D' && magic[1] == 'D' &&
			magic[2] == 'S' && magic[3] == ' ';
	}

	void EnsureReferencedTexturesAvailable(DirectX::Model& model, const std::wstring& textureDirectory)
	{
		if (textureDirectory.empty())
			return;

		const std::wstring texDir = JoinPath(textureDirectory, L"tex");
		if (!DirectoryExists(texDir))
			return;

		for (size_t i = 0; i < model.textureNames.size(); ++i)
		{
			const auto& texName = model.textureNames[i];
			if (texName.empty())
				continue;

			const std::wstring baseName = GetBaseName(texName);
			const std::wstring wantedExt = GetExtensionLower(baseName);
			const std::wstring wantedPrefix = GetAsciiPrefix(baseName);

			const std::wstring relative = NormalizeRelativePath(texName);
			const std::wstring target = JoinPath(textureDirectory, relative);
			if (wantedExt == L".dds")
			{
				const std::wstring ddsInTex = JoinPath(texDir, baseName);
				if (FileExists(ddsInTex))
				{
					const std::wstring rebased = L"tex\\" + baseName;
					if (_wcsicmp(texName.c_str(), rebased.c_str()) != 0)
					{
						model.textureNames[i] = rebased;
						LogMessage(L"[SdkMeshModel] Remapped DDS to tex path: " + texName + L" -> " + rebased);
					}
					continue;
				}
			}

			if (FileExists(target))
			{
				if (wantedExt == L".dds" && !IsValidDDSFile(target))
				{
					std::wstring aliasSource;
					if (FindTextureAliasInDirectory(texDir, L".dds", wantedPrefix, aliasSource))
					{
						CopyFileW(aliasSource.c_str(), target.c_str(), FALSE);
						LogMessage(L"[SdkMeshModel] Repaired invalid DDS alias: " + texName + L" <- " + aliasSource);
					}
				}

				if (wantedExt == L".tga")
				{
					const std::wstring ddsCandidate =
						JoinPath(texDir, GetAsciiPrefix(baseName) + L".dds");
					if (FileExists(ddsCandidate))
					{
						const std::wstring rebased = L"tex\\" + GetBaseName(ddsCandidate);
						model.textureNames[i] = rebased;
						LogMessage(L"[SdkMeshModel] Prefer DDS over TGA for stability: " + texName + L" -> " + rebased);
					}
				}

				if (wantedExt == L".dds")
				{
					std::wstring aliasSource;
					if (FindTextureAliasInDirectory(texDir, L"", wantedPrefix, aliasSource))
					{
						const std::wstring srcExt = GetExtensionLower(GetBaseName(aliasSource));
						if (srcExt != L".dds")
						{
							const std::wstring rebased = L"tex\\" + GetBaseName(aliasSource);
							model.textureNames[i] = rebased;
							LogMessage(L"[SdkMeshModel] Remapped stale DDS alias to real texture: " + texName + L" -> " + rebased);
						}
					}
				}
				continue;
			}

			EnsureDirectoryForFile(target);

			bool copied = false;

			const std::wstring directCandidate = JoinPath(texDir, baseName);
			if (FileExists(directCandidate))
			{
				copied = CopyFileW(directCandidate.c_str(), target.c_str(), FALSE) != FALSE;
				if (!copied)
				{
					SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
					copied = CopyFileW(directCandidate.c_str(), target.c_str(), FALSE) != FALSE;
				}
			}

			if (!copied)
			{
				std::wstring aliasSource;
				if (FindTextureAliasInDirectory(texDir, wantedExt, wantedPrefix, aliasSource))
				{
					copied = CopyFileW(aliasSource.c_str(), target.c_str(), FALSE) != FALSE;
				}

				if (!copied)
				{
					if (FindTextureAliasInDirectory(texDir, L"", wantedPrefix, aliasSource))
					{
						const std::wstring srcExt = GetExtensionLower(GetBaseName(aliasSource));
						if (!wantedExt.empty() && srcExt != wantedExt)
						{
							const std::wstring rebased = L"tex\\" + GetBaseName(aliasSource);
							model.textureNames[i] = rebased;
							copied = true;
							LogMessage(L"[SdkMeshModel] Remapped texture to real source format: " + texName + L" -> " + rebased);
						}
						else
						{
							copied = CopyFileW(aliasSource.c_str(), target.c_str(), FALSE) != FALSE;
						}
					}
				}
			}

			if (copied)
			{
				LogMessage(L"[SdkMeshModel] Resolved missing texture alias: " + texName + L" -> " + target);
			}
		}
	}

	std::wstring ResolveSdkMeshPath(const std::wstring& path)
	{
		if (FileExists(path))
		{
			return path;
		}

		const std::wstring cwd = GetCurrentDirectoryPath();
		if (cwd.empty())
		{
			return path;
		}

		const std::wstring fileName = GetFileNameOnly(path);
		const std::wstring candidates[] = {
			cwd + L"\\" + path,
			cwd + L"\\assets\\" + fileName,
			cwd + L"\\..\\assets\\" + fileName,
			cwd + L"\\..\\..\\assets\\" + fileName
		};

		for (const auto& candidate : candidates)
		{
			if (FileExists(candidate))
			{
				return candidate;
			}
		}

		return path;
	}
}

bool SdkMeshModel::LoadFromFile(ID3D12Device* device, ID3D12CommandQueue* commandQueue, const std::wstring& filePath, float yOffset,
	const std::vector<std::wstring>& extraTextures)
{
	m_yOffset = yOffset;

	if (!device || !commandQueue)
	{
		LogMessage(L"[SdkMeshModel] LoadFromFile failed at stage: ValidateInputs (device/commandQueue is null)");
		m_model.reset();
		return false;
	}

	const std::wstring resolvedPath = ResolveSdkMeshPath(filePath);
	LogMessage(L"[SdkMeshModel] Resolved SDKMESH path: " + resolvedPath);

	if (!FileExists(resolvedPath))
	{
		LogMessage(L"[SdkMeshModel] LoadFromFile failed at stage: ResolvePath (file not found)");
		m_model.reset();
		return false;
	}

	try
	{
		if (!m_graphicsMemory)
		{
			m_graphicsMemory = std::make_unique<DirectX::GraphicsMemory>(device);
		}

		if (!m_commonStates)
		{
			m_commonStates = std::make_unique<DirectX::CommonStates>(device);
		}

		m_model = DirectX::Model::CreateFromSDKMESH(device, resolvedPath.c_str(), DirectX::ModelLoader_Default);
		if (!m_model)
		{
			LogMessage(L"[SdkMeshModel] LoadFromFile failed at stage: CreateFromSDKMESH (returned null model)");
			return false;
		}

		for (size_t materialIndex = 0;
			materialIndex < m_model->materials.size();
			++materialIndex)
		{
			auto& material = m_model->materials[materialIndex];
			std::wstring textureName;
			if (material.diffuseTextureIndex >= 0 &&
				static_cast<size_t>(material.diffuseTextureIndex) < m_model->textureNames.size())
			{
				textureName = m_model->textureNames[
					static_cast<size_t>(material.diffuseTextureIndex)];
			}

			// fix the alpha material
			const bool alphaMaterial =
				material.name.find(L"Alpha") != std::wstring::npos ||
				material.name.find(L"alpha") != std::wstring::npos ||
				material.name.find(L"\u900F") != std::wstring::npos ||
				textureName.find(L"Alpha") != std::wstring::npos ||
				textureName.find(L"alpha") != std::wstring::npos;

			if (alphaMaterial && material.alphaValue >= 1.0f)
			{
				material.alphaValue = 0.25f;
				LogMessage(L"[SdkMeshModel] Recovered alpha material: " +
					material.name + L", texture=" + textureName);
			}
		}

		for (const auto& mesh : m_model->meshes)
		{
			if (!mesh)
				continue;

			DirectX::ModelMeshPart::Collection opaqueParts;
			for (auto& part : mesh->opaqueMeshParts)
			{
				if (part && part->materialIndex < m_model->materials.size() &&
					m_model->materials[part->materialIndex].alphaValue < 1.0f)
				{
					mesh->alphaMeshParts.emplace_back(std::move(part));
				}
				else
				{
					opaqueParts.emplace_back(std::move(part));
				}
			}
			mesh->opaqueMeshParts = std::move(opaqueParts);
		}

		size_t alphaMaterialCount = 0;
		for (const auto& mat : m_model->materials)
		{
			if (mat.alphaValue < 1.0f)
			{
				++alphaMaterialCount;
			}
		}

		size_t opaquePartCount = 0;
		size_t alphaPartCount = 0;
		for (const auto& mesh : m_model->meshes)
		{
			if (!mesh)
				continue;
			opaquePartCount += mesh->opaqueMeshParts.size();
			alphaPartCount += mesh->alphaMeshParts.size();
		}

		LogMessage(L"[SdkMeshModel] Material/part stats: materials="
			+ std::to_wstring(m_model->materials.size())
			+ L", alphaMaterials=" + std::to_wstring(alphaMaterialCount)
			+ L", opaqueParts=" + std::to_wstring(opaquePartCount)
			+ L", alphaParts=" + std::to_wstring(alphaPartCount));

		for (size_t meshIndex = 0; meshIndex < m_model->meshes.size(); ++meshIndex)
		{
			const auto& mesh = m_model->meshes[meshIndex];
			if (!mesh)
			{
				continue;
			}

			auto logPartLayout = [meshIndex](const auto& part)
			{
				if (!part || !part->vbDecl)
				{
					return;
				}

				LogMessage(std::string("[SdkMeshModel] mesh=") +
					std::to_string(meshIndex) + ", part=" +
					std::to_string(part->partIndex) + ", vertexStride=" +
					std::to_string(part->vertexStride));

				for (const auto& element : *part->vbDecl)
				{
					if (!element.SemanticName)
					{
						continue;
					}

					LogMessage(std::string("  semantic=") + element.SemanticName +
						", index=" + std::to_string(element.SemanticIndex) +
						", format=" +
						std::to_string(static_cast<int>(element.Format)) +
						", offset=" +
						std::to_string(element.AlignedByteOffset));
				}
			};

			for (const auto& part : mesh->opaqueMeshParts)
			{
				logPartLayout(part);
			}
			for (const auto& part : mesh->alphaMeshParts)
			{
				logPartLayout(part);
			}
		}

		try
		{
			DirectX::ResourceUploadBatch resourceUpload(device);
			resourceUpload.Begin();
			m_model->LoadStaticBuffers(device, resourceUpload, false);
            const std::wstring textureDirectory =
                GetDirectoryOnly(resolvedPath);
			EnsureReferencedTexturesAvailable(*m_model, textureDirectory);

			// One heap for everything: [model textures][extra textures (sphere maps)][AO maps].
			// D3D12 allows only one CBV_SRV_UAV heap to be bound, and descriptors in a
			// shader-visible heap cannot be copied out of, so they have to share the heap.
			const size_t textureCount = m_model->textureNames.size();

			// Baked AO: for every diffuse texture, look for a matching "<name>_AO.dds".
			// NOTE: the assets also ship "*AO.png" / "*HEAO.png" files, but those are NOT
			// ambient occlusion -- they are colour masks (green/blue/black), so they are
			// deliberately not used here.
			std::vector<std::wstring> aoFiles(textureCount);
			size_t aoCount = 0;
			for (size_t i = 0; i < textureCount; ++i)
			{
				const std::wstring base = textureDirectory + L"\\" + GetAsciiPrefix(GetBaseName(m_model->textureNames[i]));
				for (const wchar_t* suffix : { L"_AO.dds" })
				{
					const std::wstring candidate = base + suffix;
					if (FileExists(candidate))
					{
						aoFiles[i] = GetBaseName(candidate);
						++aoCount;
						break;
					}
				}
			}

			const size_t aoBase = textureCount + extraTextures.size();
			m_aoDescriptorBase = static_cast<UINT>(aoBase);
			m_aoTextureIndex.assign(textureCount, -1);

			m_textureFactory = std::make_unique<DirectX::EffectTextureFactory>(
				device,
				resourceUpload,
				textureCount + extraTextures.size() + aoCount + 1,
				D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
			if (!textureDirectory.empty())
			{
				m_textureFactory->SetDirectory(textureDirectory.c_str());
			}
			m_model->LoadTextures(*m_textureFactory, 0);
			for (size_t i = 0; i < extraTextures.size(); ++i)
			{
				m_textureFactory->CreateTexture(extraTextures[i].c_str(),
					static_cast<int>(textureCount + i));
			}

			UINT aoSlot = 0;
			for (size_t i = 0; i < textureCount; ++i)
			{
				if (aoFiles[i].empty())
				{
					continue;
				}
				m_textureFactory->CreateTexture(aoFiles[i].c_str(),
					static_cast<int>(aoBase + aoSlot));
				m_aoTextureIndex[i] = static_cast<int>(aoSlot);
				++aoSlot;
			}
			auto uploadFinished = resourceUpload.End(commandQueue);
			uploadFinished.wait();

			// The buffers captured earlier are the transient upload ones: DirectXTK swaps in
			// dedicated committed buffers during LoadStaticBuffers, so the GPU addresses have
			// to be re-collected now that the real ones exist.
			// Stage 1 (ray tracing): describe every drawable subset with the GPU addresses
			// of the geometry an acceleration structure needs. This has to run after the
			// upload: LoadStaticBuffers replaces the transient upload buffers with committed
			// ones and clears the shared upload handles, so only staticVertexBuffer /
			// staticIndexBuffer hold the addresses the GPU actually reads.
			m_subsetGeometries.clear();
			UINT64 totalSubsetIndices = 0;
			UINT subsetsWithBadIndexCount = 0;

			for (const auto& mesh : m_model->meshes)
			{
				if (!mesh)
				{
					continue;
				}

				auto collectSubset = [&](const DirectX::ModelMeshPart::Collection& parts, bool isAlphaPart)
				{
					for (const auto& part : parts)
					{
						if (!part || !part->staticVertexBuffer || !part->staticIndexBuffer)
						{
							continue;
						}

						SubsetGeometry subset = {};
						subset.vertexBuffer = part->staticVertexBuffer.Get();
						subset.indexBuffer = part->staticIndexBuffer.Get();
						subset.vertexAddress = part->staticVertexBuffer->GetGPUVirtualAddress();
						subset.indexAddress = part->staticIndexBuffer->GetGPUVirtualAddress();
						subset.vertexStride = part->vertexStride;
						subset.vertexCount = part->vertexStride
							? static_cast<UINT>(part->vertexBufferSize / part->vertexStride)
							: 0;
						subset.vertexOffset = static_cast<UINT>(part->vertexOffset);
						subset.startIndex = part->startIndex;
						subset.indexCount = part->indexCount;
						subset.indexFormat = part->indexFormat;
						subset.materialId = part->materialIndex;
						subset.isAlpha = isAlphaPart;

						// DXR always reads an index range as a triangle list, so a subset that
						// is not a whole number of triangles would silently produce triangles
						// spanning neighbouring subsets.
						if (subset.indexCount % 3 != 0)
						{
							++subsetsWithBadIndexCount;
						}

						totalSubsetIndices += subset.indexCount;
						m_subsetGeometries.push_back(subset);
					}
				};

				collectSubset(mesh->opaqueMeshParts, false);
				collectSubset(mesh->alphaMeshParts, true);
			}

			UINT alphaSubsetCount = 0;
			for (const auto& subset : m_subsetGeometries)
			{
				if (subset.isAlpha)
				{
					++alphaSubsetCount;
				}
			}

			LogMessage(L"[SdkMeshModel] Ray tracing subsets=" + std::to_wstring(m_subsetGeometries.size())
				+ L", triangles=" + std::to_wstring(totalSubsetIndices / 3)
				+ L", alphaSubsets=" + std::to_wstring(alphaSubsetCount));

			if (subsetsWithBadIndexCount > 0)
			{
				LogMessage(L"[SdkMeshModel] WARNING: " + std::to_wstring(subsetsWithBadIndexCount)
					+ L" subset(s) have an index count that is not a multiple of 3; ray tracing geometry would be wrong");
			}
		}
		catch (const std::exception& e)
		{
			LogMessage(std::string("[SdkMeshModel] LoadFromFile failed at stage: UploadStaticBuffers - ") + e.what());
			m_model.reset();
			m_textureFactory.reset();
			return false;
		}
		catch (...)
		{
			LogMessage(L"[SdkMeshModel] LoadFromFile failed at stage: UploadStaticBuffers (unknown exception)");
			m_model.reset();
			m_textureFactory.reset();
			return false;
		}

		return true;
	}
	catch (const std::exception& e)
	{
		LogMessage(std::string("[SdkMeshModel] LoadFromFile failed at stage: CreateFromSDKMESH - ") + e.what());
		m_model.reset();
		m_textureFactory.reset();
		return false;
	}
	catch (...)
	{
		LogMessage(L"[SdkMeshModel] LoadFromFile failed at stage: CreateFromSDKMESH (unknown exception)");
		m_model.reset();
		m_textureFactory.reset();
		return false;
	}
}
