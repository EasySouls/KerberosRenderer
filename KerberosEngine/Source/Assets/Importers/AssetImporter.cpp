#include "AssetImporter.hpp"

#include "CubemapImporter.hpp"
#include "TextureImporter.hpp"
#include "AssimpModelImporter.hpp"
#include "MaterialImporter.hpp"
#include "MeshImporter.hpp"
#include "PrefabImporter.hpp"
#include "SoundImporter.hpp"
#include "AI/AIStateTreeAsset.hpp"
#include "Assets/Asset.hpp"
#include "Profiling/Profilers.hpp"
#include "Renderer/Threading/TaskPool.hpp"

#include <future>
#include <tuple>
#include <utility>

import Kerberos;

namespace Kerberos
{
	void AssetImporter::Init()
	{
		// Force the shared parsing pool to exist before workers are requested.
		std::ignore = TaskPool::Get();
	}

	Ref<Asset> AssetImporter::ImportAsset(const AssetHandle handle, const AssetMetadata& metadata)
	{
		KBR_TRACY_FUNCTION();

		switch (metadata.Type)
		{
			case AssetType::Texture2D:
				return TextureImporter::ImportTexture(handle, metadata);
			case AssetType::TextureCube:
				return CubemapImporter::ImportCubemap(handle, metadata);
			case AssetType::Material:
				return MaterialImporter::ImportMaterial(handle, metadata);
			case AssetType::Scene:
				break;
			case AssetType::Sound:
				return SoundImporter::ImportSound(handle, metadata);
			case AssetType::Mesh:
				return MeshImporter::ImportMesh(handle, metadata);
			case AssetType::Prefab:
				return PrefabImporter::ImportPrefab(handle, metadata);
			case AssetType::Animation:
				// TODO: Implement AnimationImporter
				Log::CoreWarn("Animation import not yet implemented");
				break;
            case AssetType::Skeleton:
                // TODO: Implement SkeletonImporter
                Log::CoreWarn("Skeleton import not yet implemented");
                break;
            case AssetType::SkinnedMesh:
                // TODO: Implement SkinnedMeshImporter
                Log::CoreWarn("SkinnedMesh import not yet implemented");
                break;
            case AssetType::AIStateTree:
                return AI::AIStateTreeAsset::Load(handle, metadata.Filepath);
            default:
                break;
        }

		KBRAssert("Unsupported asset type by AssetImporter!");
		return nullptr;
	}


	std::future<Ref<Asset>> AssetImporter::ImportAssetAsync(AssetHandle handle, const AssetMetadata& metadata) 
	{
		KBR_TRACY_FUNCTION();

		std::promise<Ref<Asset>> promise;
		std::future<Ref<Asset>> future = promise.get_future();

		TaskPool::Get().Submit(
			[promise = std::move(promise), handle, metadata]() mutable
			{
				try
				{
					promise.set_value(ImportAsset(handle, metadata));
				}
				catch (...)
				{
					promise.set_exception(std::current_exception());
				}
			});

		return future;
	}
}