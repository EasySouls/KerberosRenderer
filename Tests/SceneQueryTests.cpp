#include "Scene/Components.hpp"
#include "Scene/Components/AIComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"

#include <algorithm>

#include <gtest/gtest.h>

import Kerberos;

namespace
{
	bool ContainsID(const std::vector<Kerberos::UUID>& ids, const Kerberos::UUID id)
	{
		return std::ranges::find(ids, id) != ids.end();
	}
}

TEST(SceneQueryTest, AppendsEntitiesByComponentAndTag)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity first = scene->CreateEntity("First");
	Kerberos::Entity second = scene->CreateEntity("Second");
	second.AddComponent<Kerberos::AITargetableComponent>();
	second.GetComponent<Kerberos::TagComponent>().Tag = "Target";

	std::vector<Kerberos::UUID> transformEntities;
	scene->AppendEntityIDsWith<Kerberos::TransformComponent>(transformEntities);
	EXPECT_EQ(transformEntities.size(), 2u);
	EXPECT_TRUE(ContainsID(transformEntities, first.GetUUID()));
	EXPECT_TRUE(ContainsID(transformEntities, second.GetUUID()));

	std::vector<Kerberos::UUID> targets;
	scene->AppendEntityIDsWith<Kerberos::AITargetableComponent>(targets);
	ASSERT_EQ(targets.size(), 1u);
	EXPECT_EQ(targets.front(), second.GetUUID());

	std::vector<Kerberos::UUID> tagged;
	scene->AppendEntityIDsWithTag("Target", tagged);
	ASSERT_EQ(tagged.size(), 1u);
	EXPECT_EQ(tagged.front(), second.GetUUID());
}

TEST(SceneQueryTest, ParentAndChildrenRoundTrip)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	const Kerberos::Entity parent = scene->CreateEntity("Parent");
	const Kerberos::Entity firstChild = scene->CreateEntity("FirstChild");
	const Kerberos::Entity secondChild = scene->CreateEntity("SecondChild");

	scene->SetParent(firstChild, parent, false);
	scene->SetParent(secondChild, parent, false);

	EXPECT_EQ(scene->GetParent(firstChild).GetUUID(), parent.GetUUID());

	const std::vector<Kerberos::Entity> children = scene->GetChildren(parent);
	ASSERT_EQ(children.size(), 2u);
	EXPECT_EQ(children[0].GetUUID(), firstChild.GetUUID());
	EXPECT_EQ(children[1].GetUUID(), secondChild.GetUUID());
}
