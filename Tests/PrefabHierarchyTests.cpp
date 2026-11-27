#include "Assets/Prefab.hpp"
#include "Scene/Components.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

import Kerberos;

namespace
{
	Kerberos::Ref<Kerberos::Prefab> MakeCharacterPrefab()
	{
		Kerberos::Ref<Kerberos::Prefab> prefab = Kerberos::CreateRef<Kerberos::Prefab>();
		prefab->Name = "Character";
		prefab->RequiresInstanceRoot = true;

		Kerberos::PrefabEntityData body;
		body.LocalIndex = 0;
		body.Name = "Body";
		prefab->Entities.push_back(body);

		Kerberos::PrefabEntityData hips;
		hips.LocalIndex = 1;
		hips.Name = "Hips";
		hips.ParentLocalIndex = 0;
		prefab->Entities.push_back(hips);

		Kerberos::PrefabEntityData spine;
		spine.LocalIndex = 2;
		spine.Name = "Spine";
		spine.ParentLocalIndex = 1;
		prefab->Entities.push_back(spine);

		return prefab;
	}
}

TEST(PrefabHierarchyTest, SyntheticInstanceRootGroupsPrefabNodes)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Ref<Kerberos::Prefab> prefab = MakeCharacterPrefab();
	const Kerberos::UUID prefabHandle(0xC0FFEE);
	prefab->GetHandle() = prefabHandle;

	const Kerberos::Entity instanceRoot = scene->InstantiatePrefab(prefab, "SpawnedCharacter");
	ASSERT_TRUE(instanceRoot);
	EXPECT_EQ(instanceRoot.GetName(), "SpawnedCharacter");
	ASSERT_TRUE(instanceRoot.HasComponent<Kerberos::PrefabInstanceComponent>());
	EXPECT_EQ(instanceRoot.GetComponent<Kerberos::PrefabInstanceComponent>().PrefabAsset, prefabHandle);

	const std::vector<Kerberos::Entity> topLevel = scene->GetChildren(instanceRoot);
	ASSERT_EQ(topLevel.size(), 1u);
	EXPECT_EQ(topLevel[0].GetName(), "Body");
	EXPECT_EQ(scene->GetParent(topLevel[0]).GetUUID(), instanceRoot.GetUUID());

	const std::vector<Kerberos::Entity> bodyChildren = scene->GetChildren(topLevel[0]);
	ASSERT_EQ(bodyChildren.size(), 1u);
	EXPECT_EQ(bodyChildren[0].GetName(), "Hips");
	EXPECT_EQ(scene->GetParent(bodyChildren[0]).GetUUID(), topLevel[0].GetUUID());

	const std::vector<Kerberos::Entity> hipsChildren = scene->GetChildren(bodyChildren[0]);
	ASSERT_EQ(hipsChildren.size(), 1u);
	EXPECT_EQ(hipsChildren[0].GetName(), "Spine");
	EXPECT_EQ(scene->GetParent(hipsChildren[0]).GetUUID(), bodyChildren[0].GetUUID());
}

TEST(PrefabHierarchyTest, RootIsReturnedWhenInstanceRootIsNotRequired)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Ref<Kerberos::Prefab> prefab = MakeCharacterPrefab();
	prefab->RequiresInstanceRoot = false;
	prefab->RootLocalIndex = 0;
	const Kerberos::UUID prefabHandle(0x1234);
	prefab->GetHandle() = prefabHandle;

	const Kerberos::Entity root = scene->InstantiatePrefab(prefab, "RenamedRoot");
	ASSERT_TRUE(root);
	EXPECT_EQ(root.GetName(), "RenamedRoot");
	ASSERT_TRUE(root.HasComponent<Kerberos::PrefabInstanceComponent>());
	EXPECT_EQ(root.GetComponent<Kerberos::PrefabInstanceComponent>().PrefabAsset, prefabHandle);

	const std::vector<Kerberos::Entity> children = scene->GetChildren(root);
	ASSERT_EQ(children.size(), 1u);
	EXPECT_EQ(children[0].GetName(), "Hips");
	EXPECT_EQ(scene->GetParent(children[0]).GetUUID(), root.GetUUID());
}

TEST(PrefabHierarchyTest, NullPrefabReturnsInvalidEntity)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity entity = scene->InstantiatePrefab(Kerberos::Ref<Kerberos::Prefab>{}, "Missing");
	EXPECT_FALSE(entity);
}
