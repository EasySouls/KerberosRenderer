#pragma once

#include "Assets/Asset.hpp"
#include "Assets/AssetRegistry.hpp"

#include <filesystem>
#include <span>
#include <string_view>

namespace Kerberos {

/**
 * Engine-bundled assets that ship with the editor instead of a user project.
 *
 * Bundled primitive meshes are stored as native `.kbrmesh` artifacts in the
 * engine cache and registered with `AssetSourceRoot::Engine`, so project
 * registries reference them without copying any files into the project.
 * Handles are fixed constants and must never change: scenes serialize them.
 */
class BuiltinAssets
{
public:
	struct MeshDefinition
	{
		AssetHandle Handle;
		std::string_view Name;
		/// Engine-cache-relative path of the native mesh artifact.
		std::string_view LibraryPath;
	};

	/// Returns the stable definitions of every bundled primitive mesh.
	static std::span<const MeshDefinition> GetMeshDefinitions();

	/// Resolves a bundled mesh handle by name (for example "Cube").
	static AssetHandle GetMeshHandle(std::string_view name);

	/**
	 * Ensures the bundled mesh artifacts exist in the engine cache and that
	 * the registry contains their Engine-root entries. Missing or outdated
	 * artifacts are regenerated from the procedural definitions.
	 *
	 * @return true when an artifact was written or a registry entry changed.
	 */
	static bool EnsureRegistered(AssetRegistry& registry, const std::filesystem::path& engineCacheRoot);
};

}
