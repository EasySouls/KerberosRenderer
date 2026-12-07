#pragma once

#include "Assets/AssetMetadata.hpp"
#include "Assets/Prefab.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace Kerberos
{
	class Entity;
	class Scene;

	class PrefabSerializer
	{
	public:
		static bool SerializePrefab(const Ref<Prefab>& prefab, const std::filesystem::path& filepath);
		static Ref<Prefab> DeserializePrefab(const std::filesystem::path& filepath);

		/// Serializes an entity subtree as an authored prefab document. The root
		/// entity's external parent is cleared, generated/instance markers are
		/// stripped, and the source prefab (if any) is recorded as BasePrefab.
		static bool SerializePrefabFromEntity(const Ref<Scene>& scene, const Entity& entity,
			const std::filesystem::path& filepath, const std::string& name = {},
			AssetHandle basePrefab = AssetHandle::Invalid());

		/// Validates an authored prefab document without importing it.
		static bool ValidatePrefab(const std::filesystem::path& filepath, std::string* error = nullptr);

		/// Builds a self-contained scene subtree blob for an authored prefab.
		/// Entity UUIDs and internal entity references are remapped to fresh
		/// values; external references are preserved.
		static bool BuildAuthoredInstance(const Prefab& prefab, std::string& outSubtree,
			UUID& outRootID, std::string* error = nullptr);
	};
}
