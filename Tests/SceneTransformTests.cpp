#include "Scene/Components.hpp"
#include "Scene/Components/PhysicsComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"

#include <gtest/gtest.h>

import Kerberos;

namespace {

using Kerberos::CreateRef;
using Kerberos::Entity;
using Kerberos::Ref;
using Kerberos::Scene;
using Kerberos::TransformComponent;

Entity MakeEntity(const Ref<Scene>& scene, const char* name, const glm::vec3& translation)
{
	const Entity entity = scene->CreateEntity(name);
	entity.GetComponent<TransformComponent>().Translation = translation;
	return entity;
}

glm::vec3 WorldPosition(const Entity& entity)
{
	return glm::vec3(entity.GetComponent<TransformComponent>().WorldTransform[3]);
}

bool IsDirty(const Entity& entity)
{
	return entity.GetComponent<TransformComponent>().Dirty;
}

}

TEST(SceneTransformTest, RecomputesChildWorldFromParent)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity parent = MakeEntity(scene, "Parent", glm::vec3(1.0f, 0.0f, 0.0f));
	const Entity child = MakeEntity(scene, "Child", glm::vec3(0.0f, 2.0f, 0.0f));

	scene->SetParent(child, parent, false);
	scene->CalculateEntityTransforms();

	const glm::vec3 world = WorldPosition(child);
	EXPECT_FLOAT_EQ(world.x, 1.0f);
	EXPECT_FLOAT_EQ(world.y, 2.0f);
	EXPECT_FLOAT_EQ(world.z, 0.0f);
	EXPECT_FALSE(IsDirty(child));
	EXPECT_FALSE(IsDirty(parent));
}

TEST(SceneTransformTest, DirtyChildUpdatesWithoutRebuildingSiblings)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity parent = MakeEntity(scene, "Parent", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity first = MakeEntity(scene, "First", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity second = MakeEntity(scene, "Second", glm::vec3(0.0f, 0.0f, 0.0f));

	scene->SetParent(first, parent, false);
	scene->SetParent(second, parent, false);
	scene->CalculateEntityTransforms();

	first.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
	scene->MarkTransformDirty(first);
	EXPECT_TRUE(IsDirty(first));

	scene->CalculateEntityTransforms();

	EXPECT_FLOAT_EQ(WorldPosition(first).y, 3.0f);
	EXPECT_FLOAT_EQ(WorldPosition(second).y, 0.0f);
	EXPECT_FALSE(IsDirty(first));
	EXPECT_FALSE(IsDirty(second));
}

TEST(SceneTransformTest, DirtyAncestorRefreshesChainOnceForImmediateUpdate)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity root = MakeEntity(scene, "Root", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity middle = MakeEntity(scene, "Middle", glm::vec3(1.0f, 0.0f, 0.0f));
	const Entity leaf = MakeEntity(scene, "Leaf", glm::vec3(0.0f, 0.0f, 1.0f));

	scene->SetParent(middle, root, false);
	scene->SetParent(leaf, middle, false);
	scene->CalculateEntityTransforms();

	// Change an ancestor without recalculating, then request an immediate
	// update for the leaf. The leaf must observe the new root position.
	root.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
	scene->MarkTransformDirty(root);

	scene->CalculateEntityTransform(leaf);

	const glm::vec3 world = WorldPosition(leaf);
	EXPECT_FLOAT_EQ(world.x, 11.0f);
	EXPECT_FLOAT_EQ(world.z, 1.0f);
	EXPECT_FALSE(IsDirty(root));
	EXPECT_FALSE(IsDirty(middle));
	EXPECT_FALSE(IsDirty(leaf));
}

TEST(SceneTransformTest, ImmediateUpdateFromDirtyAncestorRefreshesWholeSubtree)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity root = MakeEntity(scene, "Root", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity middle = MakeEntity(scene, "Middle", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity first = MakeEntity(scene, "First", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity second = MakeEntity(scene, "Second", glm::vec3(0.0f, 0.0f, 0.0f));

	scene->SetParent(middle, root, false);
	scene->SetParent(first, middle, false);
	scene->SetParent(second, middle, false);
	scene->CalculateEntityTransforms();

	middle.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 5.0f, 0.0f);
	scene->MarkTransformDirty(middle);

	// Requesting an update for one child must refresh the dirty ancestor's whole
	// subtree, including its other children.
	scene->CalculateEntityTransform(first);

	EXPECT_FLOAT_EQ(WorldPosition(first).y, 5.0f);
	EXPECT_FLOAT_EQ(WorldPosition(second).y, 5.0f);
	EXPECT_FALSE(IsDirty(middle));
	EXPECT_FALSE(IsDirty(second));
}

TEST(SceneTransformTest, ReparentingRecomputesSubtree)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity firstParent = MakeEntity(scene, "FirstParent", glm::vec3(1.0f, 0.0f, 0.0f));
	const Entity secondParent = MakeEntity(scene, "SecondParent", glm::vec3(5.0f, 0.0f, 0.0f));
	const Entity child = MakeEntity(scene, "Child", glm::vec3(0.0f, 1.0f, 0.0f));

	scene->SetParent(child, firstParent, false);
	scene->CalculateEntityTransforms();
	EXPECT_FLOAT_EQ(WorldPosition(child).x, 1.0f);

	scene->SetParent(child, secondParent, false);
	scene->CalculateEntityTransforms();
	EXPECT_FLOAT_EQ(WorldPosition(child).x, 5.0f);
}

TEST(SceneTransformTest, MarkAllTransformsDirtyPicksUpDirectWrites)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity parent = MakeEntity(scene, "Parent", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity child = MakeEntity(scene, "Child", glm::vec3(0.0f, 0.0f, 0.0f));
	scene->SetParent(child, parent, false);
	scene->CalculateEntityTransforms();

	// Simulates a bulk edit that writes component fields directly.
	parent.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.0f);
	scene->MarkAllTransformsDirty();
	scene->CalculateEntityTransforms();

	EXPECT_FLOAT_EQ(WorldPosition(child).y, 4.0f);
}

TEST(SceneTransformTest, DestroyingDirtyEntityIsSafe)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity parent = MakeEntity(scene, "Parent", glm::vec3(0.0f, 0.0f, 0.0f));
	const Entity child = MakeEntity(scene, "Child", glm::vec3(0.0f, 0.0f, 0.0f));
	scene->SetParent(child, parent, false);

	scene->MarkTransformDirty(child);
	scene->DestroyEntity(child);
	EXPECT_NO_THROW(scene->CalculateEntityTransforms());
}

TEST(SceneTransformTest, TransformPassMarksNonDynamicBodiesForPhysicsSync)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	Entity staticEntity = MakeEntity(scene, "Static", glm::vec3(0.0f));
	Entity kinematicEntity = MakeEntity(scene, "Kinematic", glm::vec3(0.0f));
	Entity dynamicEntity = MakeEntity(scene, "Dynamic", glm::vec3(0.0f));

	auto& staticBody = staticEntity.AddComponent<Kerberos::RigidBody3DComponent>();
	staticBody.Type = Kerberos::RigidBody3DComponent::BodyType::Static;
	staticBody.NeedsTransformSync = false;

	auto& kinematicBody = kinematicEntity.AddComponent<Kerberos::RigidBody3DComponent>();
	kinematicBody.Type = Kerberos::RigidBody3DComponent::BodyType::Kinematic;
	kinematicBody.NeedsTransformSync = false;

	auto& dynamicBody = dynamicEntity.AddComponent<Kerberos::RigidBody3DComponent>();
	dynamicBody.Type = Kerberos::RigidBody3DComponent::BodyType::Dynamic;
	dynamicBody.NeedsTransformSync = false;

	scene->MarkAllTransformsDirty();
	scene->CalculateEntityTransforms();

	EXPECT_TRUE(staticBody.NeedsTransformSync);
	EXPECT_TRUE(kinematicBody.NeedsTransformSync);
	EXPECT_FALSE(dynamicBody.NeedsTransformSync);
}

TEST(SceneTransformTest, ParentMovementMarksChildBodiesForPhysicsSync)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	Entity parent = MakeEntity(scene, "Parent", glm::vec3(0.0f));
	Entity child = MakeEntity(scene, "Child", glm::vec3(1.0f, 0.0f, 0.0f));

	auto& parentBody = parent.AddComponent<Kerberos::RigidBody3DComponent>();
	parentBody.Type = Kerberos::RigidBody3DComponent::BodyType::Kinematic;
	parentBody.NeedsTransformSync = false;

	auto& childBody = child.AddComponent<Kerberos::RigidBody3DComponent>();
	childBody.Type = Kerberos::RigidBody3DComponent::BodyType::Kinematic;
	childBody.NeedsTransformSync = false;

	scene->SetParent(child, parent, false);
	scene->CalculateEntityTransforms();

	parentBody.NeedsTransformSync = false;
	childBody.NeedsTransformSync = false;

	parent.GetComponent<TransformComponent>().Translation = glm::vec3(5.0f, 0.0f, 0.0f);
	scene->CalculateEntityTransform(parent);

	EXPECT_TRUE(parentBody.NeedsTransformSync);
	EXPECT_TRUE(childBody.NeedsTransformSync);
}

TEST(SceneTransformTest, SceneCopyRecomputesWorldTransforms)
{
	const Ref<Scene> scene = CreateRef<Scene>();
	const Entity parent = MakeEntity(scene, "Parent", glm::vec3(2.0f, 0.0f, 0.0f));
	const Entity child = MakeEntity(scene, "Child", glm::vec3(0.0f, 3.0f, 0.0f));
	scene->SetParent(child, parent, false);
	scene->CalculateEntityTransforms();

	const Ref<Scene> copy = Scene::Copy(scene);
	copy->CalculateEntityTransforms();

	// Find the copied child by traversing the copied hierarchy.
	const Entity copiedParent = copy->FindEntityByName("Parent");
	ASSERT_TRUE(copiedParent);
	const Entity copiedChild = copy->FindEntityByName("Child");
	ASSERT_TRUE(copiedChild);

	EXPECT_FLOAT_EQ(WorldPosition(copiedChild).x, 2.0f);
	EXPECT_FLOAT_EQ(WorldPosition(copiedChild).y, 3.0f);
}
