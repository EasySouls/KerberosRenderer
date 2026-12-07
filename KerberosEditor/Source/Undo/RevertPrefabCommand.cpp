#include "RevertPrefabCommand.hpp"

#include "Scene/Components.hpp"
#include "Scene/Entity.hpp"
#include "Serialization/SceneSerializer.hpp"

#include <utility>

namespace Kerberos
{
	RevertPrefabCommand::RevertPrefabCommand(Ref<Scene> scene, const AssetHandle prefabAsset,
		const Entity& instance)
		: m_Scene(std::move(scene)),
		m_PrefabAsset(prefabAsset),
		m_InstanceID(instance ? instance.GetUUID() : UUID::Invalid())
	{
	}

	void RevertPrefabCommand::Execute()
	{
		if (!m_Scene || !m_PrefabAsset.IsValid() || !m_InstanceID.IsValid())
			return;

		const Entity instance = m_Scene->TryGetEntityByUUID(m_InstanceID);
		if (!instance)
			return;

		if (!m_HasSnapshot)
		{
			m_ParentID = instance.GetComponent<HierarchyComponent>().Parent;
			m_InstanceName = std::string(instance.GetName());

			const auto& transform = instance.GetComponent<TransformComponent>();
			m_Translation = transform.Translation;
			m_Rotation = transform.Rotation;

			m_OldSubtree = SceneSerializer::SerializeEntitySubtree(m_Scene, instance);
			m_HasSnapshot = true;
		}

		const Entity newRoot = m_Scene->InstantiatePrefab(m_PrefabAsset, m_InstanceName);
		if (!newRoot)
			return;

		if (m_ParentID.IsValid())
		{
			if (const Entity parent = m_Scene->TryGetEntityByUUID(m_ParentID))
				m_Scene->SetParent(newRoot, parent, false);
		}

		auto& transform = newRoot.GetComponent<TransformComponent>();
		transform.Translation = m_Translation;
		transform.Rotation = m_Rotation;
		m_Scene->MarkTransformDirty(newRoot);

		m_NewRootID = newRoot.GetUUID();
		m_Scene->DestroyEntity(instance);
	}

	void RevertPrefabCommand::Undo()
	{
		if (!m_Scene)
			return;

		if (m_NewRootID.IsValid())
		{
			if (const Entity newRoot = m_Scene->TryGetEntityByUUID(m_NewRootID))
				m_Scene->DestroyEntity(newRoot);
			m_NewRootID = UUID::Invalid();
		}

		if (m_OldSubtree.empty())
			return;

		const Entity restoredRoot =
			SceneSerializer::DeserializeEntitySubtree(m_Scene, m_OldSubtree);
		if (!restoredRoot)
			return;

		/// The captured subtree does not include its external parent's child
		/// list, so the restored root has to be reattached explicitly.
		if (m_ParentID.IsValid())
		{
			if (const Entity parent = m_Scene->TryGetEntityByUUID(m_ParentID))
				m_Scene->SetParent(restoredRoot, parent, false);
		}
	}
}
