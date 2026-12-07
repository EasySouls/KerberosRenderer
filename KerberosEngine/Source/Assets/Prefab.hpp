#pragma once

#include "Assets/Formats/PrefabAsset.hpp"

namespace Kerberos
{
	using PrefabEntityData = PrefabEntityTemplate;

	enum class PrefabFormat : uint8_t
	{
		/// Imported from a native source such as glTF.
		Native = 0,
		/// Authored in the editor as a scene-style entity subtree document.
		Authored
	};

	class Prefab : public Asset
	{
	public:
        static constexpr AssetType Type = AssetType::Prefab;
		AssetType GetType() override { return Type; }

		const std::string& GetName() const { return Name; }
		void SetName(const std::string& name) { Name = name; }

		std::string Name;
		PrefabLocalIndex RootLocalIndex = InvalidPrefabLocalIndex;
		UUID RootEntityID = UUID::Invalid(); // legacy prefab reference
		std::vector<PrefabEntityData> Entities;

		/// Authored prefabs keep the complete entity subtree as scene-style YAML.
		/// Native prefabs keep using Entities above.
		PrefabFormat Format = PrefabFormat::Native;
		std::string AuthoredYaml;
		AssetHandle BasePrefab = AssetHandle::Invalid();

		// TODO: Only for compatibility
		bool RequiresInstanceRoot = false;
	};
}
