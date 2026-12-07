#pragma once

#include "IAssetImporter.hpp"

#include <string_view>

namespace Kerberos
{
	/**
	 * Validates authored .kbrprefab documents and copies them into the cache so
	 * every consumer loads the imported artifact through a registry LibraryPath.
	 * Native glTF prefab artifacts are produced by GLTFPipelineImporter and are
	 * never source inputs to this importer.
	 */
	class PrefabPipelineImporter final : public IAssetImporter
	{
	public:
		PrefabPipelineImporter() = default;

		bool SupportsExtension(std::string_view extension) const override;
		ImportResult Import(const ImportContext& context) override;
		ImporterType Type() const override;
		uint32_t Version() const override;
		AssetType SourceAssetType() const override;
	};
}
