#pragma once

#include "ICommand.hpp"

#include "Assets/Asset.hpp"
#include "Core/Core.hpp"
#include "Scene/Scene.hpp"

#include <glm/glm.hpp>

#include <string>

namespace Kerberos
{
	class Entity;

	/// Replaces a prefab instance with a fresh copy of its source asset while
	/// preserving placement. The old subtree is snapshotted so undo can restore
	/// the exact authored instance.
	class RevertPrefabCommand final : public ICommand
	{
	public:
		RevertPrefabCommand(Ref<Scene> scene, AssetHandle prefabAsset, const Entity& instance);

		void Execute() override;
		void Undo() override;

		const std::string& GetName() const override { return m_CommandName; }

	private:
		Ref<Scene> m_Scene;
		AssetHandle m_PrefabAsset;
		UUID m_InstanceID = UUID::Invalid();
		std::string m_CommandName{ "Revert Prefab" };

		bool m_HasSnapshot = false;
		std::string m_OldSubtree;
		UUID m_ParentID = UUID::Invalid();
		std::string m_InstanceName;
		glm::vec3 m_Translation{ 0.0f };
		glm::vec3 m_Rotation{ 0.0f };

		UUID m_NewRootID = UUID::Invalid();
	};
}
