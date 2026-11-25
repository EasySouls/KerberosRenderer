#include "Scene/Components/PhysicsComponents.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"

#include <gtest/gtest.h>

import Kerberos;

namespace
{
	Kerberos::Entity CreateBoxEntity(const Kerberos::Ref<Kerberos::Scene>& scene, const char* name,
	                                 const glm::vec3& position)
	{
		Kerberos::Entity entity = scene->CreateEntity(name);
		entity.GetComponent<Kerberos::TransformComponent>().Translation = position;

		auto& rigidBody = entity.AddComponent<Kerberos::RigidBody3DComponent>();
		rigidBody.Type = Kerberos::RigidBody3DComponent::BodyType::Static;

		auto& collider = entity.AddComponent<Kerberos::BoxCollider3DComponent>();
		collider.Size = glm::vec3(1.0f);

		return entity;
	}
}

TEST(PhysicsQueryTest, OverlapBoxAndSphereFindEntities)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();

	const Kerberos::Entity centerCube = CreateBoxEntity(scene, "Center", glm::vec3(0.0f));
	const Kerberos::Entity farCube = CreateBoxEntity(scene, "Far", glm::vec3(10.0f, 0.0f, 0.0f));

	scene->CalculateEntityTransforms();
	scene->OnSimulationStart();
	scene->GetPhysicsSystem().Update(0.0f);

	const std::vector<Kerberos::OverlapHit> boxHits =
		scene->GetPhysicsSystem().OverlapBox(
			glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

	ASSERT_FALSE(boxHits.empty());
	EXPECT_EQ(boxHits.front().EntityID, centerCube.GetUUID());
	EXPECT_EQ(boxHits.size(), 1u);

	const std::vector<Kerberos::OverlapHit> sphereHits =
		scene->GetPhysicsSystem().OverlapSphere(glm::vec3(10.0f, 0.0f, 0.0f), 2.0f);

	ASSERT_FALSE(sphereHits.empty());
	EXPECT_EQ(sphereHits.front().EntityID, farCube.GetUUID());

	const std::vector<Kerberos::OverlapHit> emptyHits =
		scene->GetPhysicsSystem().OverlapSphere(glm::vec3(0.0f), 0.0f);
	EXPECT_TRUE(emptyHits.empty());

	scene->OnSimulationStop();
}

TEST(PhysicsQueryTest, TransformSyncMovesBodiesWithoutRebuild)
{
	const Kerberos::Ref<Kerberos::Scene> scene = Kerberos::CreateRef<Kerberos::Scene>();
	Kerberos::Entity kinematic = CreateBoxEntity(scene, "Kinematic", glm::vec3(0.0f));
	Kerberos::Entity staticBody = CreateBoxEntity(scene, "Static", glm::vec3(10.0f, 0.0f, 0.0f));

	kinematic.GetComponent<Kerberos::RigidBody3DComponent>().Type =
		Kerberos::RigidBody3DComponent::BodyType::Kinematic;
	staticBody.GetComponent<Kerberos::RigidBody3DComponent>().Type =
		Kerberos::RigidBody3DComponent::BodyType::Static;

	scene->CalculateEntityTransforms();
	scene->OnSimulationStart();
	scene->GetPhysicsSystem().Update(0.0f);

	void* kinematicRuntimeBody = kinematic.GetComponent<Kerberos::RigidBody3DComponent>().RuntimeBody;
	void* staticRuntimeBody = staticBody.GetComponent<Kerberos::RigidBody3DComponent>().RuntimeBody;
	ASSERT_NE(kinematicRuntimeBody, nullptr);
	ASSERT_NE(staticRuntimeBody, nullptr);

	kinematic.GetComponent<Kerberos::TransformComponent>().Translation =
		glm::vec3(5.0f, 0.0f, 0.0f);
	scene->CalculateEntityTransform(kinematic);

	staticBody.GetComponent<Kerberos::TransformComponent>().Translation =
		glm::vec3(15.0f, 0.0f, 0.0f);
	scene->CalculateEntityTransform(staticBody);

	scene->GetPhysicsSystem().Update(1.0f / 60.0f);

	const auto& kinematicBody = kinematic.GetComponent<Kerberos::RigidBody3DComponent>();
	const auto& staticBodyComponent = staticBody.GetComponent<Kerberos::RigidBody3DComponent>();

	EXPECT_EQ(kinematicBody.RuntimeBody, kinematicRuntimeBody);
	EXPECT_EQ(staticBodyComponent.RuntimeBody, staticRuntimeBody);
	EXPECT_FALSE(kinematicBody.IsDirty);
	EXPECT_FALSE(staticBodyComponent.IsDirty);
	EXPECT_FALSE(kinematicBody.NeedsTransformSync);
	EXPECT_FALSE(staticBodyComponent.NeedsTransformSync);

	const std::vector<Kerberos::OverlapHit> kinematicHits =
		scene->GetPhysicsSystem().OverlapSphere(glm::vec3(5.0f, 0.0f, 0.0f), 1.0f);
	const std::vector<Kerberos::OverlapHit> staticHits =
		scene->GetPhysicsSystem().OverlapSphere(glm::vec3(15.0f, 0.0f, 0.0f), 1.0f);

	ASSERT_FALSE(kinematicHits.empty());
	ASSERT_FALSE(staticHits.empty());
	EXPECT_EQ(kinematicHits.front().EntityID, kinematic.GetUUID());
	EXPECT_EQ(staticHits.front().EntityID, staticBody.GetUUID());

	scene->OnSimulationStop();
}
