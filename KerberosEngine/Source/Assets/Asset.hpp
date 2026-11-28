#pragma once

#include "Core/Core.hpp"
#include "Core/UUID.hpp"

#include <string_view>

namespace Kerberos {

using AssetHandle = UUID;

enum class AssetType : uint8_t
{
	Texture2D = 0,
	TextureCube,
	Material,
	Mesh,
	Scene,
	Sound,
	Prefab,
	Skeleton,
	SkinnedMesh,
	Animation,
	AIStateTree,

	Count
};

class Asset
{
public:
	virtual ~Asset() = default;

	virtual AssetType GetType() = 0;

	AssetHandle GetHandle() const { return m_Handle; }
	AssetHandle& GetHandle() { return m_Handle; }

protected:
	/**
	* Automatically generated UUID
	*/
	AssetHandle m_Handle{};
};

AssetType AssetTypeFromString(std::string_view typeStr);
std::string_view AssetTypeToString(AssetType type);

/**
 * Asset types whose data is loaded directly from the authored source instead
 * of an imported cache artifact. Standalone pipeline importers emit no cache
 * payload for these types, so editor asset validity and loading must resolve
 * the source file. Packaged runtime loading still requires cache artifacts.
 */
constexpr bool IsSourceBackedAssetType(const AssetType type) noexcept
{
	return type == AssetType::Sound || type == AssetType::TextureCube;
}

}
