
#include "Scene.hpp"
#include "Core/Core.hpp"
#include "Entity.hpp"
#include "Components.hpp"
#include "Components/PhysicsComponents.hpp"
#include "Components/AudioComponents.hpp"
#include "Components/ParticleComponents.hpp"
#include "Components/AnimationComponents.hpp"
#include "Components/AIComponents.hpp"
#include "Components/TerrainComponents.hpp"
#include "Application.hpp"
#include "Assets/AssetManager.hpp"
#include "Assets/Prefab.hpp"
#include "Renderer/Renderer.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Serialization/PrefabSerializer.hpp"
#include "Serialization/SceneSerializer.hpp"
#include "Physics/Jolt/Utils.hpp"
#include "Profiling/Profilers.hpp"

#include <glm/gtx/matrix_decompose.hpp>

#include <cmath>
#include <exception>
#include <utility>


import Kerberos;

#define USE_MAP_FOR_UUID 1

namespace Kerberos
{
	namespace
	{
		/// Rotate an authored light direction by the entity's world transform.
		/// Removing the scale from the basis keeps non-uniformly scaled entities
		/// from skewing the direction.
		glm::vec3 RotateLightDirection(const glm::mat4& worldTransform, const glm::vec3& direction)
		{
			if (glm::dot(direction, direction) < 1e-8f)
				return glm::vec3(0.0f, -1.0f, 0.0f);

			glm::mat3 basis(worldTransform);
			for (int column = 0; column < 3; ++column)
			{
				const float length = glm::length(basis[column]);
				if (length > 1e-6f)
					basis[column] /= length;
			}

			const glm::vec3 rotated = basis * direction;
			return glm::dot(rotated, rotated) > 1e-8f
				? glm::normalize(rotated)
				: glm::vec3(0.0f, -1.0f, 0.0f);
		}
	}

	Scene::Scene()
		: m_PhysicsSystem(new JoltPhysicsSystem())
		, m_AnimationRuntime(*this)
		, m_RagdollSystem(*this)
		, m_AISystem(*this)
        , m_AudioSystem(*this)
	{
		m_Registry = entt::basic_registry();
	}

	Scene::~Scene()
	{
		/// Stop scene-owned playback before the registry is destroyed. The
		/// application-wide AudioManager may already be gone during shutdown.
		m_AudioSystem.StopAll();

		/// Destroy all entities in the scene
		m_Registry.clear<entt::entity>();
	}

	void Scene::OnRuntimeStart()
	{
		KBR_TRACY_FUNCTION();

		m_IsRunning = true;
		m_IsGamePaused = false;

		m_UISystem.ResetTransientState(*this);

		m_PhysicsSystem->Initialize(shared_from_this());
		m_RagdollSystem.Reset();

		/// Start authored animation before scripts run so OnCreate can override it.
		StartAnimators();

		/// Resolve the initial animation pose and socket transforms before creating physics
		/// bodies, so socket-attached kinematic bodies start at the hand rather than at their
		/// authored local transform.
		CalculateEntityTransforms();
		m_AnimationRuntime.AdvanceClocks(0.0f, false);
		m_AnimationRuntime.EvaluatePose();

		/// Ragdoll proxies read the pose evaluated above, so they must be created before the
		/// first physics step.
		m_RagdollSystem.PreparePhysics(0.0f);

		m_PhysicsSystem->Update(0.0f); // Sync physics bodies with transforms before scripts run for the first time
		m_RagdollSystem.ReadPhysicsPose(0.0f);

		ScriptEngine::OnRuntimeStart(shared_from_this());

		/// Instantiate all scripts. Snapshot the entities first because a
		/// script's OnCreate may spawn prefabs that add new ScriptComponents.
		std::vector<Entity> scriptEntities;
		const auto scriptView = m_Registry.view<ScriptComponent>();
		scriptEntities.reserve(static_cast<size_t>(m_Registry.storage<ScriptComponent>().size()));
		for (const auto enttId : scriptView)
			scriptEntities.emplace_back(enttId, this);

		for (const Entity entity : scriptEntities)
			ScriptEngine::OnCreateEntity(entity);

		m_AISystem.OnStart();
	}

	void Scene::OnRuntimeStop()
	{
		m_IsRunning = false;
		m_IsGamePaused = false;

		m_AISystem.OnStop();

		StopAnimators();
		m_RagdollSystem.Cleanup();
		m_PhysicsSystem->Cleanup();

		ScriptEngine::OnRuntimeStop();

		m_AudioSystem.StopAll();
	}

	void Scene::OnSimulationStart()
	{
		m_PhysicsSystem->Initialize(shared_from_this());
		m_RagdollSystem.Reset();
		StartAnimators();
		m_AISystem.OnStart();
	}

	void Scene::OnSimulationStop()
	{
		m_AISystem.OnStop();
		StopAnimators();
		m_RagdollSystem.Cleanup();
		m_PhysicsSystem->Cleanup();

		m_AudioSystem.StopAll();
	}

	void Scene::StartAnimators()
	{
		const auto view = m_Registry.view<AnimatorComponent>();
		for (const auto entity : view)
		{
			auto& animator = view.get<AnimatorComponent>(entity);
			animator.CurrentTime = 0.0f;
			animator.IsPlaying = animator.PlayOnStart;
			animator.PendingCrossFadeClip = -1;
			animator.PendingCrossFadeDuration = 0.0f;
			animator.PendingCrossFadeRestart = true;
			animator.PlaybackRevision++;
		}
	}

	void Scene::StopAnimators()
	{
		const auto view = m_Registry.view<AnimatorComponent>();
		for (const auto entity : view)
		{
			auto& animator = view.get<AnimatorComponent>(entity);
			animator.CurrentTime = 0.0f;
			animator.IsPlaying = false;
			animator.PendingCrossFadeClip = -1;
			animator.PendingCrossFadeDuration = 0.0f;
			animator.PendingCrossFadeRestart = true;
			animator.PlaybackRevision++;
		}
	}

	void Scene::SetEditorPaused(const bool isPaused)
	{
		m_IsEditorPaused = isPaused;
	}

	void Scene::SetGamePaused(const bool isPaused)
	{
		m_IsGamePaused = isPaused;
	}

	void Scene::OnUpdateEditor(const float ts, const Camera& camera)
	{
		KBR_TRACY_FUNCTION();

	    CalculateEntityTransforms();

		m_AnimationRuntime.AdvanceClocks(ts, m_IsEditorPaused);
        m_AnimationRuntime.EvaluatePose();
        DispatchAnimationEvents();
        m_AnimationRuntime.FinalizePose(ts);

		// Preview the authored UI in Edit mode, interaction stays disabled.
		m_UISystem.Update(*this, { static_cast<float>(m_ViewportWidth), static_cast<float>(m_ViewportHeight) },
		                  camera.GetViewProjectionMatrix(), {}, false);

		m_AudioSystem.Update(&camera, ts, false);

		Render3DEditor(camera, ts);
	}

	void Scene::OnUpdateSimulation(const float ts, const Camera& camera)
	{
		KBR_TRACY_FUNCTION();

		CalculateEntityTransforms();

		m_AnimationRuntime.AdvanceClocks(ts, m_IsEditorPaused);
        m_AnimationRuntime.EvaluatePose();
        DispatchAnimationEvents();

		/// If the editor preview is paused, do not update the physics system, but still render the scene
		if (!m_IsEditorPaused)
		{
			m_AISystem.Update(ts);
			m_RagdollSystem.PreparePhysics(ts);
			m_PhysicsSystem->Update(ts);
			m_RagdollSystem.ReadPhysicsPose(ts);
		}

        m_AnimationRuntime.FinalizePose(ts);

		m_UISystem.Update(*this, { static_cast<float>(m_ViewportWidth), static_cast<float>(m_ViewportHeight) },
		                  camera.GetViewProjectionMatrix(), {}, false);

		m_AudioSystem.Update(&camera, ts, false);

		Render3DEditor(camera, ts);
	}

	void Scene::OnUpdateRuntime(const float ts)
	{
		KBR_TRACY_FUNCTION();

		CalculateEntityTransforms();

		const bool worldPaused = m_IsEditorPaused || m_IsGamePaused;

		m_AnimationRuntime.AdvanceClocks(ts, worldPaused);
        m_AnimationRuntime.EvaluatePose();
        DispatchAnimationEvents();

		const auto& [primaryCam, primaryCamTransform] = FindPrimaryCamera();

		// UI interaction runs before scripts so Clicked/IsHovered are visible this frame.
		// It runs outside the paused block so pause menus stay interactive.
		if (primaryCam != nullptr)
		{
			m_UISystem.Update(*this,
			                  { static_cast<float>(m_ViewportWidth), static_cast<float>(m_ViewportHeight) },
			                  primaryCam->GetViewProjectionMatrix(), m_UIInput, true);
		}

		if (!worldPaused)
		{
			UpdateScripts(ts);

			// Scripts may have started, stopped, or seeked an animation. Evaluate again so the
			// change is visible to physics and the renderer in this same frame. The runtime skips
			// this when clip/time/state did not change.
			m_AnimationRuntime.EvaluatePose();

			// A post-script clip/skeleton change can close an active duration window. Deliver the
			// resulting End events before physics so gameplay resources are released this frame.
			DispatchAnimationEvents();

			m_AISystem.Update(ts);

			// Ragdoll proxies follow the post-script animation pose, then physics runs, then the
			// simulated pose is blended back into the authoritative FinalPose before finalization.
			m_RagdollSystem.PreparePhysics(ts);
			m_PhysicsSystem->Update(ts);
			m_RagdollSystem.ReadPhysicsPose(ts);

			const std::vector<CollisionEvent> collisionEvents = m_PhysicsSystem->GetCollisionEvents();
			for (const CollisionEvent& event : collisionEvents)
			{
				const Entity entityA = GetEntityByUUID(event.EntityA);
				const Entity entityB = GetEntityByUUID(event.EntityB);

				ScriptEngine::OnCollision(entityA, event);
				ScriptEngine::OnCollision(entityB, event);
			}
		}
		else if (m_IsGamePaused)
		{
			/// Game pause keeps the pause menu responsive. Editor pause is a debug
			/// freeze and intentionally runs no scripts at all.
			UpdatePausedScripts(ts);
		}

		/// Audio keeps running in every state so pause/UI cues and fades finish.
		m_AudioSystem.Update(nullptr, ts, true);

        m_AnimationRuntime.FinalizePose(ts);

		const auto& [renderCam, renderCamTransform] = FindPrimaryCamera();

		if (renderCam == nullptr)
		{
			Log::CoreError("Cannot render the scene in play mode: no primary camera was found.");
			return;
		}

		if (m_Is3D)
			Render3DRuntime(renderCam, renderCamTransform, ts);
		else
			Render2DRuntime(renderCam, renderCamTransform, ts);
	}

	Entity Scene::CreateEntity(const std::string& name, const UUID parentId)
	{
		const auto enttId = m_Registry.create();
		Entity entity = { enttId, this };
		m_RootEntities.push_back(enttId);

		entity.AddComponent<TransformComponent>();
		const auto& idComp = entity.AddComponent<IDComponent>();

		auto& hierarchy = entity.AddComponent<HierarchyComponent>();
		if (parentId.IsValid())
		{
			hierarchy.Parent = parentId;
			const Entity parent = GetEntityByUUID(parentId);
			parent.GetComponent<HierarchyComponent>().Children.push_back(entity.GetUUID());
		}

		auto& tag = entity.AddComponent<TagComponent>();
		tag.Tag = name.empty() ? "Entity" : name;

		MarkTransformDirty(entity);

#if USE_MAP_FOR_UUID
		m_UUIDToEntityMap[idComp.ID] = entity;
#endif

		return entity;
	}

	Entity Scene::CreateEntityWithUUID(const std::string& name, const uint64_t uuid)
	{
		const auto enttId = m_Registry.create();
		Entity entity = { enttId, this };
		m_RootEntities.push_back(enttId);

		entity.AddComponent<TransformComponent>();
		entity.AddComponent<HierarchyComponent>();

		auto& idComp = entity.AddComponent<IDComponent>();
		idComp.ID = UUID(uuid);

		auto& tag = entity.AddComponent<TagComponent>();
		tag.Tag = name.empty() ? "Entity" : name;

		MarkTransformDirty(entity);

#if USE_MAP_FOR_UUID
		m_UUIDToEntityMap[idComp.ID] = entity;
#endif

		return entity;
	}

Entity Scene::InstantiatePrefab(const AssetHandle prefabHandle, const std::string& rootName)
{
	KBR_TRACY_FUNCTION();

	if (!prefabHandle.IsValid())
	{
		Log::CoreError("Cannot instantiate prefab with invalid handle.");
		return {};
	}

	if (AssetManager::GetAssetType(prefabHandle) != AssetType::Prefab)
	{
		Log::CoreError("Asset {} is not a prefab asset.", prefabHandle);
		return {};
	}

	const Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(prefabHandle);
	if (!prefab)
	{
		Log::CoreError("Failed to load prefab asset: {}", prefabHandle);
		return {};
	}

	return InstantiatePrefab(prefab, prefabHandle, rootName);
}

Entity Scene::InstantiatePrefab(const Ref<Prefab>& prefab, const std::string& rootName)
{
	if (!prefab)
		return {};

	return InstantiatePrefab(prefab, prefab->GetHandle(), rootName);
}

Entity Scene::InstantiatePrefab(const Ref<Prefab>& prefab, const AssetHandle prefabHandle,
                                const std::string& rootName)
{
	KBR_TRACY_FUNCTION();

	const std::string resolvedRootName = rootName.empty() ? prefab->GetName() : rootName;

	if (prefab->Format == PrefabFormat::Authored || !prefab->AuthoredYaml.empty())
	{
		std::string subtree;
		UUID rootID = UUID::Invalid();
		std::string error;
		if (!PrefabSerializer::BuildAuthoredInstance(*prefab, subtree, rootID, &error))
		{
			Log::CoreError("Failed to build authored prefab instance '{}': {}",
				prefab->GetName(), error);
			return {};
		}

		/// Deserialization only needs a non-owning scene handle for this call.
		const Ref<Scene> sceneRef(this, [](Scene*) {});
		Entity instanceRoot;
		try
		{
			instanceRoot = SceneSerializer::DeserializeEntitySubtree(sceneRef, subtree);
		}
		catch (const std::exception& e)
		{
			Log::CoreError("Failed to instantiate authored prefab '{}': {}",
				prefab->GetName(), e.what());
			return {};
		}

		if (!instanceRoot)
		{
			Log::CoreError("Failed to instantiate authored prefab '{}'.", prefab->GetName());
			return {};
		}

		/// Authored prefabs keep the root name they were saved with unless the
		/// caller explicitly requests a different instance name.
		if (!rootName.empty())
			instanceRoot.GetComponent<TagComponent>().Tag = rootName;

		if (instanceRoot.HasComponent<PrefabInstanceComponent>())
			instanceRoot.GetComponent<PrefabInstanceComponent>().PrefabAsset = prefabHandle;
		else
			instanceRoot.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent{ prefabHandle });

		MarkAllTransformsDirty();

		if (m_IsRunning)
		{
			std::vector<Entity> pendingScripts;
			std::vector<Entity> stack{ instanceRoot };
			while (!stack.empty())
			{
				const Entity current = stack.back();
				stack.pop_back();

				if (current.HasComponent<ScriptComponent>())
					pendingScripts.push_back(current);

				for (const Entity child : GetChildren(current))
					stack.push_back(child);
			}

			for (const Entity scripted : pendingScripts)
				ScriptEngine::OnCreateEntity(scripted);
		}

		return instanceRoot;
	}

	std::unordered_map<PrefabLocalIndex, Entity> entityMapping;
	std::unordered_map<UUID, PrefabLocalIndex> legacyIndices;

	for (PrefabLocalIndex i = 0; i < prefab->Entities.size(); ++i)
	{
		const PrefabEntityData& prefabEntity = prefab->Entities[i];
		const PrefabLocalIndex local = prefabEntity.LocalIndex == InvalidPrefabLocalIndex ? i : prefabEntity.LocalIndex;
		if (prefabEntity.ID.IsValid()) 
		{
		    legacyIndices[prefabEntity.ID] = local;
		}
		const Entity newEntity = CreateEntity(prefabEntity.Name.empty() ? prefabEntity.Tag : prefabEntity.Name);
		entityMapping[local] = newEntity;
		prefabEntity.ToEntity(newEntity);
	}

	for (size_t i = 0; i < prefab->Entities.size(); ++i)
	{
		const auto& prefabEntity = prefab->Entities[i];
		const auto local = prefabEntity.LocalIndex == InvalidPrefabLocalIndex ? static_cast<PrefabLocalIndex>(i) : prefabEntity.LocalIndex;
		Entity child = entityMapping[local];

		auto parentLocal = prefabEntity.ParentLocalIndex;
		if (parentLocal == InvalidPrefabLocalIndex && prefabEntity.Parent.IsValid() && legacyIndices.contains(prefabEntity.Parent))
		{
			parentLocal = legacyIndices[prefabEntity.Parent];
		}
		if (parentLocal != InvalidPrefabLocalIndex && entityMapping.contains(parentLocal))
		{
			SetParent(child, entityMapping[parentLocal], false);
		}

		if (child.HasComponent<SkeletonComponent>() && prefabEntity.Skin.has_value())
		{
			for (auto joint : prefabEntity.Skin->JointEntityIndices)
			{
				if (entityMapping.contains(joint)) 
				    child.GetComponent<SkeletonComponent>().JointEntities.push_back(entityMapping[joint].GetUUID());
			}
			for (const auto& jointId : prefabEntity.Skin->JointEntityIDs)
			{
				if (legacyIndices.contains(jointId)) 
				    child.GetComponent<SkeletonComponent>().JointEntities.push_back(entityMapping[legacyIndices[jointId]].GetUUID());
			}
		}
		if (child.HasComponent<SkinnedMeshComponent>() && prefabEntity.SkinnedMesh.has_value())
		{
			auto& skinnedMesh = child.GetComponent<SkinnedMeshComponent>();
			const auto localSkeleton = prefabEntity.SkinnedMesh->SkeletonEntityLocalIndex;
			if (localSkeleton != InvalidPrefabLocalIndex && entityMapping.contains(localSkeleton))
				skinnedMesh.SkeletonEntity = entityMapping[localSkeleton].GetUUID();
			else if (prefabEntity.SkinnedMesh->SkeletonEntityID.IsValid() && legacyIndices.contains(prefabEntity.SkinnedMesh->SkeletonEntityID))
				skinnedMesh.SkeletonEntity = entityMapping[legacyIndices[prefabEntity.SkinnedMesh->SkeletonEntityID]].GetUUID();
		}
		if (child.HasComponent<AnimatorComponent>() && prefabEntity.Animator.has_value())
		{
			auto& animator = child.GetComponent<AnimatorComponent>();
			const auto localSkeleton = prefabEntity.Animator->SkeletonEntityLocalIndex;
			if (localSkeleton != InvalidPrefabLocalIndex && entityMapping.contains(localSkeleton))
				animator.SkeletonEntity = entityMapping[localSkeleton].GetUUID();
			else if (prefabEntity.Animator->SkeletonEntityID.IsValid() && legacyIndices.contains(prefabEntity.Animator->SkeletonEntityID))
				animator.SkeletonEntity = entityMapping[legacyIndices[prefabEntity.Animator->SkeletonEntityID]].GetUUID();
		}
		if (child.HasComponent<RigidBody3DComponent>()) child.GetComponent<RigidBody3DComponent>().RuntimeBody = nullptr;
	}

	if (m_IsRunning)
	{
		/// Entities spawned while the scene is running do not go through
		/// OnRuntimeStart, so create their script instances and run OnCreate now.
		for (size_t i = 0; i < prefab->Entities.size(); ++i)
		{
			const auto& prefabEntity = prefab->Entities[i];
			const auto local = prefabEntity.LocalIndex == InvalidPrefabLocalIndex
				? static_cast<PrefabLocalIndex>(i)
				: prefabEntity.LocalIndex;

			const auto it = entityMapping.find(local);
			if (it == entityMapping.end() || !it->second)
				continue;

			if (it->second.HasComponent<ScriptComponent>())
				ScriptEngine::OnCreateEntity(it->second);
		}
	}

	PrefabLocalIndex rootLocal = prefab->RootLocalIndex;
	if (rootLocal == InvalidPrefabLocalIndex && legacyIndices.contains(prefab->RootEntityID))
	{
	    rootLocal = legacyIndices[prefab->RootEntityID];
	}
	Entity instanceRoot = entityMapping.contains(rootLocal) ? entityMapping[rootLocal] : Entity{};
	if (prefab->RequiresInstanceRoot)
	{
		instanceRoot = CreateEntity(resolvedRootName.empty() ? prefab->GetName() : resolvedRootName);
		instanceRoot.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent{ prefabHandle });
		for (size_t i = 0; i < prefab->Entities.size(); ++i)
		{
			const auto& prefabEntity = prefab->Entities[i];
			if (prefabEntity.ParentLocalIndex == InvalidPrefabLocalIndex)
			{
				const auto local = prefabEntity.LocalIndex == InvalidPrefabLocalIndex
					? static_cast<PrefabLocalIndex>(i)
					: prefabEntity.LocalIndex;
				if (entityMapping.contains(local))
					SetParent(entityMapping[local], instanceRoot, false);
			}
		}
		return instanceRoot;
	}
	if (instanceRoot)
	{
		// Rename the root to match the resolved name
		if (!resolvedRootName.empty())
			instanceRoot.GetComponent<TagComponent>().Tag = resolvedRootName;

		// Attach PrefabInstanceComponent to mark this as a prefab instance
		instanceRoot.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent{ prefabHandle });
	}

	return instanceRoot;
}

	void Scene::DestroyEntity(const Entity entity)
	{
		KBR_TRACY_FUNCTION();

		const entt::entity enttId = static_cast<entt::entity>(entity);
		if (const auto it = std::ranges::find(m_RootEntities, enttId); it != m_RootEntities.end())
		{
			m_RootEntities.erase(it);
		}

		/// Destroy all children entities. Snapshot the IDs first because
		/// DestroyEntity removes each child from this entity's list.
		const std::vector<UUID> childIDs = entity.GetComponent<HierarchyComponent>().Children;
		for (const UUID& childID : childIDs)
		{
			if (const Entity child = TryGetEntityByUUID(childID))
				DestroyEntity(child);
		}

		// If the entity has a parent, remove the entity from its parent's list of children
		const UUID parentUUID = entity.GetComponent<HierarchyComponent>().Parent;
		if (parentUUID.IsValid())
		{
			const Entity parent = GetEntityByUUID(parentUUID);
			auto& parentHierarchy = parent.GetComponent<HierarchyComponent>();
			parentHierarchy.Children.erase(std::ranges::remove(parentHierarchy.Children, entity.GetUUID()).begin(), parentHierarchy.Children.end());
		}

#if USE_MAP_FOR_UUID
		// Remove the entity from the UUID map before destroying it
		const UUID entityUUID = entity.GetComponent<IDComponent>().ID;
		m_UUIDToEntityMap.erase(entityUUID);
#endif

		m_AudioSystem.OnEntityDestroyed(enttId);
		m_Registry.destroy(enttId);
	}

	Entity Scene::DuplicateEntity(const Entity entity, const bool duplicateChildren)
	{
		KBR_TRACY_FUNCTION();

		const std::string name = entity.GetComponent<TagComponent>().Tag;
		const std::string newName = name + " Copy";

		Entity newEntity = CreateEntity(newName);

		newEntity.GetComponent<TransformComponent>() = entity.GetComponent<TransformComponent>();

		if (entity.HasComponent<SpriteRendererComponent>())
		{
			newEntity.AddComponent<SpriteRendererComponent>(entity.GetComponent<SpriteRendererComponent>());
		}
		if (entity.HasComponent<CameraComponent>())
		{
			newEntity.AddComponent<CameraComponent>(entity.GetComponent<CameraComponent>());
			auto& camera = newEntity.GetComponent<CameraComponent>();
			camera.Camera.SetViewportSize(m_ViewportWidth, m_ViewportHeight);
		}
		if (entity.HasComponent<ScriptComponent>())
		{
			newEntity.AddComponent<ScriptComponent>(entity.GetComponent<ScriptComponent>());

			ScriptEngine::CopyScriptFieldInitializers(entity, newEntity);
		}
		if (entity.HasComponent<NativeScriptComponent>())
		{
			/*auto& script = entity.GetComponent<NativeScriptComponent>();
			/// Instantiate the script instance, so that script.Instance is not nullptr,
			/// when calling script.Instantiate() in the new entity.
			script.Instantiate();

			auto& newScriptComp = newEntity.AddComponent<NativeScriptComponent>(script);
			newScriptComp.Instantiate = [&]() { newScriptComp.Instance = script.Instance; };
			newScriptComp.Destroy = [&]()
			{
				delete newScriptComp.Instance;
				newScriptComp.Instance = nullptr;
			};*/
		}
		if (entity.HasComponent<StaticMeshComponent>())
		{
			newEntity.AddComponent<StaticMeshComponent>(entity.GetComponent<StaticMeshComponent>());
		}
		if (entity.HasComponent<ModelComponent>())
		{
			newEntity.AddComponent<ModelComponent>(entity.GetComponent<ModelComponent>());
		}
		if (entity.HasComponent<RigidBody3DComponent>())
		{
			newEntity.AddComponent<RigidBody3DComponent>(entity.GetComponent<RigidBody3DComponent>());
			auto& rigidBody = newEntity.GetComponent<RigidBody3DComponent>();
			rigidBody.RuntimeBody = nullptr;
		}
		if (entity.HasComponent<BoxCollider3DComponent>())
		{
			newEntity.AddComponent<BoxCollider3DComponent>(entity.GetComponent<BoxCollider3DComponent>());
		}
		if (entity.HasComponent<SphereCollider3DComponent>())
		{
			newEntity.AddComponent<SphereCollider3DComponent>(entity.GetComponent<SphereCollider3DComponent>());
		}
		if (entity.HasComponent<CapsuleCollider3DComponent>())
		{
			newEntity.AddComponent<CapsuleCollider3DComponent>(entity.GetComponent<CapsuleCollider3DComponent>());
		}
		if (entity.HasComponent<MeshCollider3DComponent>())
		{
			newEntity.AddComponent<MeshCollider3DComponent>(entity.GetComponent<MeshCollider3DComponent>());
		}
		if (entity.HasComponent<DirectionalLightComponent>())
		{
			newEntity.AddComponent<DirectionalLightComponent>(entity.GetComponent<DirectionalLightComponent>());
		}
		if (entity.HasComponent<PointLightComponent>())
		{
			newEntity.AddComponent<PointLightComponent>(entity.GetComponent<PointLightComponent>());
		}
		if (entity.HasComponent<SpotLightComponent>())
		{
			newEntity.AddComponent<SpotLightComponent>(entity.GetComponent<SpotLightComponent>());
		}
		if (entity.HasComponent<EnvironmentComponent>())
		{
			newEntity.AddComponent<EnvironmentComponent>(entity.GetComponent<EnvironmentComponent>());
		}
		if (entity.HasComponent<TextComponent>())
		{
			newEntity.AddComponent<TextComponent>(entity.GetComponent<TextComponent>());
		}
		if (entity.HasComponent<AudioSource2DComponent>())
		{
			newEntity.AddComponent<AudioSource2DComponent>(entity.GetComponent<AudioSource2DComponent>());
			newEntity.GetComponent<AudioSource2DComponent>().IsPlaying = false;
		}
		if (entity.HasComponent<AudioSource3DComponent>())
		{
			newEntity.AddComponent<AudioSource3DComponent>(entity.GetComponent<AudioSource3DComponent>());
			newEntity.GetComponent<AudioSource3DComponent>().IsPlaying = false;
		}
		if (entity.HasComponent<AudioListenerComponent>())
		{
			newEntity.AddComponent<AudioListenerComponent>(entity.GetComponent<AudioListenerComponent>());
		}
		if (entity.HasComponent<JointComponent>())
		{
			newEntity.AddComponent<JointComponent>(entity.GetComponent<JointComponent>());
		}
		if (entity.HasComponent<SkeletonComponent>())
		{
			newEntity.AddComponent<SkeletonComponent>(entity.GetComponent<SkeletonComponent>());
		}
		if (entity.HasComponent<SkinnedMeshComponent>())
		{
			newEntity.AddComponent<SkinnedMeshComponent>(entity.GetComponent<SkinnedMeshComponent>());
		}
		if (entity.HasComponent<AnimatorComponent>())
		{
			newEntity.AddComponent<AnimatorComponent>(entity.GetComponent<AnimatorComponent>());
		}
		if (entity.HasComponent<RagdollComponent>())
		{
			newEntity.AddComponent<RagdollComponent>(entity.GetComponent<RagdollComponent>());
		}
        if (entity.HasComponent<GrassFieldComponent>())
        {
            newEntity.AddComponent<GrassFieldComponent>(entity.GetComponent<GrassFieldComponent>());
        }
        if (entity.HasComponent<GrassInteractorComponent>())
        {
            newEntity.AddComponent<GrassInteractorComponent>(entity.GetComponent<GrassInteractorComponent>());
        }
        if (entity.HasComponent<AIBlackboardComponent>())
        {
            newEntity.AddComponent<AIBlackboardComponent>(entity.GetComponent<AIBlackboardComponent>());
        }
        if (entity.HasComponent<AIStateMachineComponent>())
        {
            newEntity.AddComponent<AIStateMachineComponent>(entity.GetComponent<AIStateMachineComponent>());
        }
        if (entity.HasComponent<AIControllerComponent>())
        {
            newEntity.AddComponent<AIControllerComponent>(entity.GetComponent<AIControllerComponent>());
        }
        if (entity.HasComponent<AIPerceptionComponent>())
        {
            newEntity.AddComponent<AIPerceptionComponent>(entity.GetComponent<AIPerceptionComponent>());
        }
        if (entity.HasComponent<AITargetableComponent>())
        {
            newEntity.AddComponent<AITargetableComponent>(entity.GetComponent<AITargetableComponent>());
        }
	    if (entity.HasComponent<ParticleEmitterComponent>())
	    {
	        auto particleEmitter = entity.GetComponent<ParticleEmitterComponent>();
	        particleEmitter.spawnAccumulator = 0.0f;
	        particleEmitter.BurstCount = 0;
	        newEntity.AddComponent<ParticleEmitterComponent>(particleEmitter);
	    }

		if (duplicateChildren)
		{
			const auto children = GetChildren(entity);
			for (const auto& child : children)
			{
				const Entity duplicatedChild = DuplicateEntity(child, true);
				SetParent(duplicatedChild, newEntity, false);
			}
		}

		// The duplicated entity will have the same parent as the original entity
		const UUID originalParentUUID = entity.GetComponent<HierarchyComponent>().Parent;
		if (originalParentUUID.IsValid())
		{
			const Entity originalParent = GetEntityByUUID(originalParentUUID);
			SetParent(newEntity, originalParent, false);
		}

		return newEntity;
	}

	void Scene::CreateChild(const Entity entity)
	{
		const Entity child = CreateEntity("Unnamed");
		SetParent(child, entity);
	}

	Entity Scene::GetEntityByUUID(const UUID uuid) const
	{
		KBR_TRACY_FUNCTION();

#if USE_MAP_FOR_UUID

		return m_UUIDToEntityMap.at(uuid);
#else
		const auto view = m_Registry.view<IDComponent>();
		for (auto entity : view)
		{
			auto id = view.get<IDComponent>(entity).ID;
			if (id == uuid)
			{
				return { entity, this };
			}
		}

		return {};
#endif
	}

	bool Scene::IsEntityValid(const Entity& entity) const
	{
		return entity && m_Registry.valid(static_cast<entt::entity>(entity));
	}

	Entity Scene::TryGetEntityByUUID(const UUID uuid) const
	{
		KBR_TRACY_FUNCTION();

		if (!uuid.IsValid())
			return {};

#if USE_MAP_FOR_UUID

		const auto it = m_UUIDToEntityMap.find(uuid);
		return it != m_UUIDToEntityMap.end() ? it->second : Entity{};
#else
		const auto view = m_Registry.view<IDComponent>();
		for (auto entity : view)
		{
			auto id = view.get<IDComponent>(entity).ID;
			if (id == uuid)
			{
				return { entity, this };
			}
		}

		return {};
#endif
	}

	void Scene::SetParent(const Entity child, const Entity parent, [[maybe_unused]] bool keepWorldTransform)
	{
		KBR_TRACY_FUNCTION();

		RemoveParent(child);

		if (const auto it = std::ranges::find(m_RootEntities, static_cast<entt::entity>(child)); it != m_RootEntities.end())
		{
			m_RootEntities.erase(it);
		}

		auto& childHierarchy = child.GetComponent<HierarchyComponent>();
		auto& parentHierarchy = parent.GetComponent<HierarchyComponent>();

		childHierarchy.Parent = parent.GetUUID();
		parentHierarchy.Children.emplace_back(child.GetUUID());
		
		// Recalculate the child's transform and all its descendants based on new parent
		CalculateEntityTransform(child);
	}

	Entity Scene::GetParent(const Entity child) const
	{
		KBR_TRACY_FUNCTION();

		const auto& childHierarchy = child.GetComponent<HierarchyComponent>();
		if (childHierarchy.Parent.IsValid())
		{
			return GetEntityByUUID(childHierarchy.Parent);
		}
		return {};
	}

	void Scene::RemoveParent(const Entity child)
	{
		KBR_TRACY_FUNCTION();

		auto& childHierarchy = child.GetComponent<HierarchyComponent>();
		if (childHierarchy.Parent.IsValid())
		{
			auto& parentHierarchy = GetEntityByUUID(childHierarchy.Parent).GetComponent<HierarchyComponent>();
			const auto it = std::ranges::find(parentHierarchy.Children, child.GetUUID());
			if (it != parentHierarchy.Children.end())
			{
				parentHierarchy.Children.erase(it);
			}

			childHierarchy.Parent = UUID::Invalid();
			/// The child is a root entity now
			m_RootEntities.push_back(static_cast<entt::entity>(child));
			
			// Recalculate the child's transform and all its descendants since it's now a root entity
			CalculateEntityTransform(child);
		}
	}

	std::vector<Entity> Scene::GetChildren(const Entity parent) const
	{
		KBR_TRACY_FUNCTION();

		const auto& parentHierarchy = parent.GetComponent<HierarchyComponent>();

		std::vector<Entity> children;
		for (const UUID& childId : parentHierarchy.Children)
		{
			Entity entity = GetEntityByUUID(childId);
			children.push_back(entity);
		}
		return children;
	}

	std::span<const UUID> Scene::GetChildIDs(const Entity parent) const
	{
		return parent.GetComponent<HierarchyComponent>().Children;
	}

	void Scene::OnViewportResize(const uint32_t width, const uint32_t height)
	{
		KBR_TRACY_FUNCTION();

		m_ViewportHeight = height;
		m_ViewportWidth = width;

		if (m_ViewportWidth == 0 || m_ViewportHeight == 0)
		{
			return;
		}

		/// Resize the non-fixed aspect ratio cameras
		const auto view = m_Registry.view<CameraComponent>();
		for (const auto entity : view)
		{
			auto& cameraComponent = view.get<CameraComponent>(entity);
			if (!cameraComponent.FixedAspectRatio)
			{
				cameraComponent.Camera.SetViewportSize(width, height);
			}
		}

		Renderer::ResizeResources(width, height);
	}

	const PhysicsSystem& Scene::GetPhysicsSystem() const
	{
		KBRAssert(m_PhysicsSystem != nullptr, "Physics system is not initialized");
		return *m_PhysicsSystem;
	}

	PhysicsSystem& Scene::GetPhysicsSystem()
	{
		KBRAssert(m_PhysicsSystem != nullptr, "Physics system is not initialized");
		return *m_PhysicsSystem;
	}

    AnimationRuntime& Scene::GetAnimationRuntime()
    {
        return m_AnimationRuntime;
    }

    const AnimationRuntime& Scene::GetAnimationRuntime() const
    {
        return m_AnimationRuntime;
    }

    RagdollSystem& Scene::GetRagdollSystem()
    {
        return m_RagdollSystem;
    }

    const RagdollSystem& Scene::GetRagdollSystem() const
    {
        return m_RagdollSystem;
    }

    AISystem& Scene::GetAISystem()
    {
        return m_AISystem;
    }

    const AISystem& Scene::GetAISystem() const
    {
        return m_AISystem;
    }

    void Scene::DispatchAnimationEvents()
    {
        if (!m_IsRunning)
        {
            m_AnimationRuntime.ClearPendingDispatches();
            return;
        }

        for (const DispatchedAnimationEvent& event : m_AnimationRuntime.GetPendingDispatches())
        {
            if (!event.Clip || !event.Event)
                continue;

            const Entity entity = TryGetEntityByUUID(event.Entity);
            if (!entity)
                continue;

            ScriptEngine::OnAnimationEvent(entity, event);
        }

        m_AnimationRuntime.ClearPendingDispatches();
    }

    void Scene::CopyEntityRecursive(const Ref<Scene>& other, const entt::entity sourceEntity, const Ref<Scene>& newScene, const entt::entity parentNewEntity)
	{
		KBR_TRACY_FUNCTION();

		auto& sourceRegistry = other->m_Registry;

		const UUID sourceID = sourceRegistry.get<IDComponent>(sourceEntity).ID;
		const auto& tag = sourceRegistry.get<TagComponent>(sourceEntity).Tag;
		Entity newEntity = newScene->CreateEntityWithUUID(tag, sourceID);

		/// Copy all components

		newEntity.GetComponent<TransformComponent>() = sourceRegistry.get<TransformComponent>(sourceEntity);

		if (sourceRegistry.all_of<SpriteRendererComponent>(sourceEntity))
			newEntity.AddComponent<SpriteRendererComponent>(sourceRegistry.get<SpriteRendererComponent>(sourceEntity));
		if (sourceRegistry.all_of<CameraComponent>(sourceEntity))
		{
			auto& cameraComp = sourceRegistry.get<CameraComponent>(sourceEntity);
			newEntity.AddComponent<CameraComponent>(cameraComp);
			newEntity.GetComponent<CameraComponent>().Camera.SetViewportSize(newScene->m_ViewportWidth, newScene->m_ViewportHeight);
		}
		if (sourceRegistry.all_of<ScriptComponent>(sourceEntity))
		{
			newEntity.AddComponent<ScriptComponent>(sourceRegistry.get<ScriptComponent>(sourceEntity));
			ScriptEngine::CopyScriptFieldInitializers(Entity{ sourceEntity, other.get() }, newEntity);
		}
		if (sourceRegistry.all_of<StaticMeshComponent>(sourceEntity))
			newEntity.AddComponent<StaticMeshComponent>(sourceRegistry.get<StaticMeshComponent>(sourceEntity));
		if (sourceRegistry.all_of<ModelComponent>(sourceEntity))
			newEntity.AddComponent<ModelComponent>(sourceRegistry.get<ModelComponent>(sourceEntity));
		if (sourceRegistry.all_of<PrefabInstanceComponent>(sourceEntity))
			newEntity.AddComponent<PrefabInstanceComponent>(sourceRegistry.get<PrefabInstanceComponent>(sourceEntity));
		if (sourceRegistry.all_of<RigidBody3DComponent>(sourceEntity))
		{
			auto& rigidBodyComp = sourceRegistry.get<RigidBody3DComponent>(sourceEntity);
			newEntity.AddComponent<RigidBody3DComponent>(rigidBodyComp);
			newEntity.GetComponent<RigidBody3DComponent>().RuntimeBody = nullptr;
		}
		if (sourceRegistry.all_of<BoxCollider3DComponent>(sourceEntity))
		{
			auto collider = sourceRegistry.get<BoxCollider3DComponent>(sourceEntity);
			collider.RuntimeCollider = nullptr;
			newEntity.AddComponent<BoxCollider3DComponent>(collider);
		}
		if (sourceRegistry.all_of<SphereCollider3DComponent>(sourceEntity))
		{
			auto collider = sourceRegistry.get<SphereCollider3DComponent>(sourceEntity);
			collider.RuntimeCollider = nullptr;
			newEntity.AddComponent<SphereCollider3DComponent>(collider);
		}
		if (sourceRegistry.all_of<CapsuleCollider3DComponent>(sourceEntity))
		{
			auto collider = sourceRegistry.get<CapsuleCollider3DComponent>(sourceEntity);
			collider.RuntimeCollider = nullptr;
			newEntity.AddComponent<CapsuleCollider3DComponent>(collider);
		}
		if (sourceRegistry.all_of<MeshCollider3DComponent>(sourceEntity))
		{
			auto collider = sourceRegistry.get<MeshCollider3DComponent>(sourceEntity);
			collider.RuntimeCollider = nullptr;
			newEntity.AddComponent<MeshCollider3DComponent>(collider);
		}
		if (sourceRegistry.all_of<DirectionalLightComponent>(sourceEntity))
			newEntity.AddComponent<DirectionalLightComponent>(sourceRegistry.get<DirectionalLightComponent>(sourceEntity));
		if (sourceRegistry.all_of<PointLightComponent>(sourceEntity))
			newEntity.AddComponent<PointLightComponent>(sourceRegistry.get<PointLightComponent>(sourceEntity));
		if (sourceRegistry.all_of<SpotLightComponent>(sourceEntity))
			newEntity.AddComponent<SpotLightComponent>(sourceRegistry.get<SpotLightComponent>(sourceEntity));
		if (sourceRegistry.all_of<EnvironmentComponent>(sourceEntity))
			newEntity.AddComponent<EnvironmentComponent>(sourceRegistry.get<EnvironmentComponent>(sourceEntity));
		if (sourceRegistry.all_of<TextComponent>(sourceEntity))
			newEntity.AddComponent<TextComponent>(sourceRegistry.get<TextComponent>(sourceEntity));
		if (sourceRegistry.all_of<UICanvasComponent>(sourceEntity))
			newEntity.AddComponent<UICanvasComponent>(sourceRegistry.get<UICanvasComponent>(sourceEntity));
		if (sourceRegistry.all_of<UIElementComponent>(sourceEntity))
		{
			auto element = sourceRegistry.get<UIElementComponent>(sourceEntity);
			element.IsHovered = false;
			element.IsPressed = false;
			element.IsFocused = false;
			element.Clicked = false;
			element.InputBuffer.clear();
			element.CaretIndex = 0;
			newEntity.AddComponent<UIElementComponent>(std::move(element));
		}
		if (sourceRegistry.all_of<AudioSource2DComponent>(sourceEntity))
			newEntity.AddComponent<AudioSource2DComponent>(sourceRegistry.get<AudioSource2DComponent>(sourceEntity));
		if (sourceRegistry.all_of<AudioSource3DComponent>(sourceEntity))
			newEntity.AddComponent<AudioSource3DComponent>(sourceRegistry.get<AudioSource3DComponent>(sourceEntity));
		if (sourceRegistry.all_of<AudioListenerComponent>(sourceEntity))
			newEntity.AddComponent<AudioListenerComponent>(sourceRegistry.get<AudioListenerComponent>(sourceEntity));
		if (sourceRegistry.all_of<ParticleEmitterComponent>(sourceEntity))
		{
			auto particleEmitter = sourceRegistry.get<ParticleEmitterComponent>(sourceEntity);
			particleEmitter.spawnAccumulator = 0.0f;
			particleEmitter.BurstCount = 0;
			newEntity.AddComponent<ParticleEmitterComponent>(particleEmitter);
		}
		if (sourceRegistry.all_of<SkeletonComponent>(sourceEntity))
			newEntity.AddComponent<SkeletonComponent>(sourceRegistry.get<SkeletonComponent>(sourceEntity));
		if (sourceRegistry.all_of<SkinnedMeshComponent>(sourceEntity))
			newEntity.AddComponent<SkinnedMeshComponent>(sourceRegistry.get<SkinnedMeshComponent>(sourceEntity));
		if (sourceRegistry.all_of<AnimatorComponent>(sourceEntity))
		{
			auto animator = sourceRegistry.get<AnimatorComponent>(sourceEntity);
			animator.CurrentTime = 0.0f;
			animator.IsPlaying = animator.PlayOnStart;
			animator.PlaybackRevision = 0;
			animator.PendingCrossFadeClip = -1;
			animator.PendingCrossFadeDuration = 0.0f;
			animator.PendingCrossFadeRestart = true;
			animator.LoadedClips.clear();
			newEntity.AddComponent<AnimatorComponent>(animator);
		}
		if (sourceRegistry.all_of<RagdollComponent>(sourceEntity))
			newEntity.AddComponent<RagdollComponent>(sourceRegistry.get<RagdollComponent>(sourceEntity));
		if (sourceRegistry.all_of<GrassFieldComponent>(sourceEntity))
			newEntity.AddComponent<GrassFieldComponent>(sourceRegistry.get<GrassFieldComponent>(sourceEntity));
		if (sourceRegistry.all_of<GrassInteractorComponent>(sourceEntity))
			newEntity.AddComponent<GrassInteractorComponent>(sourceRegistry.get<GrassInteractorComponent>(sourceEntity));
		if (sourceRegistry.all_of<SocketComponent>(sourceEntity))
			newEntity.AddComponent<SocketComponent>(sourceRegistry.get<SocketComponent>(sourceEntity));
		if (sourceRegistry.all_of<JointComponent>(sourceEntity))
			newEntity.AddComponent<JointComponent>(sourceRegistry.get<JointComponent>(sourceEntity));

		if (sourceRegistry.all_of<AIBlackboardComponent>(sourceEntity))
            newEntity.AddComponent<AIBlackboardComponent>(sourceRegistry.get<AIBlackboardComponent>(sourceEntity));
        if (sourceRegistry.all_of<AIStateMachineComponent>(sourceEntity))
            newEntity.AddComponent<AIStateMachineComponent>(sourceRegistry.get<AIStateMachineComponent>(sourceEntity));
        if (sourceRegistry.all_of<AIControllerComponent>(sourceEntity))
            newEntity.AddComponent<AIControllerComponent>(sourceRegistry.get<AIControllerComponent>(sourceEntity));
        if (sourceRegistry.all_of<AIPerceptionComponent>(sourceEntity))
            newEntity.AddComponent<AIPerceptionComponent>(sourceRegistry.get<AIPerceptionComponent>(sourceEntity));
        if (sourceRegistry.all_of<AITargetableComponent>(sourceEntity))
            newEntity.AddComponent<AITargetableComponent>(sourceRegistry.get<AITargetableComponent>(sourceEntity));

		/// Set parent if this is a child entity
		if (parentNewEntity != entt::null)
			newScene->SetParent(newEntity, Entity{ parentNewEntity, newScene.get() });

		/// Recursively copy children in order
		if (sourceRegistry.all_of<HierarchyComponent>(sourceEntity))
		{
			const auto& sourceHierarchy = sourceRegistry.get<HierarchyComponent>(sourceEntity);
			for (const UUID& childSourceID : sourceHierarchy.Children)
			{
				Entity childSource = other->GetEntityByUUID(childSourceID);
				CopyEntityRecursive(other, static_cast<entt::entity>(childSource), newScene, static_cast<entt::entity>(newEntity));
			}
		}
	}

    std::pair<const SceneCamera*, glm::mat4> Scene::FindPrimaryCamera()
    {
	    const auto view = m_Registry.view<CameraComponent, TransformComponent>();
        for (const auto entity : view)
        {
            auto [cameraComp, transformComp] = view.get<CameraComponent, TransformComponent>(entity);
            if (cameraComp.IsPrimary)
            {
                cameraComp.Camera.SetViewMatrix(glm::inverse(transformComp.WorldTransform));
                const glm::mat4& cameraTransform = transformComp.WorldTransform;
                const SceneCamera* primaryCamera = &cameraComp.Camera;
                return { primaryCamera, cameraTransform };
            }
        }

		return { nullptr, glm::mat4(1.0f) };
    }

    Ref<Scene> Scene::Copy(const Ref<Scene>& other)
	{
		Ref<Scene> newScene = CreateRef<Scene>();

		newScene->SetName(other->m_Name);

		newScene->m_ViewportWidth = other->m_ViewportWidth;
		newScene->m_ViewportHeight = other->m_ViewportHeight;
		newScene->m_Is3D = other->m_Is3D;
		newScene->m_EnableShadowMapping = other->m_EnableShadowMapping;
		newScene->m_OnlyRenderShadowMapIfLightHasChanged = other->m_OnlyRenderShadowMapIfLightHasChanged;

		/// Copy root entities first preserving order, then recursively copy children
		for (const auto sourceRootEntity : other->m_RootEntities)
		{
			CopyEntityRecursive(other, sourceRootEntity, newScene, entt::null);
		}

		/// Copied TransformComponents keep the source's dirty flags, so mark the
		/// whole scene stale for the first update.
		newScene->MarkAllTransformsDirty();

		return newScene;
	}

    void Scene::AppendEntityIDsWithTag(std::string_view tag, std::vector<UUID>& outIDs) const
    {
        const auto view = m_Registry.view<TagComponent>();
        for (auto entity : view)
        {
            const auto& tagComp = view.get<TagComponent>(entity);
            if (tagComp.Tag == tag)
            {
                outIDs.push_back(m_Registry.get<IDComponent>(entity).ID);
            }
        }
    }

	void Scene::Render2DRuntime([[maybe_unused]] const SceneCamera* mainCamera, [[maybe_unused]] const glm::mat4& mainCameraTransform, [[maybe_unused]] const float dt)
	{
		//Renderer2D::BeginScene(*mainCamera, mainCameraTransform);

		const auto view = m_Registry.view<TransformComponent, SpriteRendererComponent>();
		for (const auto entity : view)
		{
			[[maybe_unused]] auto [transform, sprite] = view.get<TransformComponent, SpriteRendererComponent>(entity);

			//Renderer2D::DrawQuad(transform.WorldTransform, sprite.Color);
		}

		//Renderer2D::EndScene();
	}

	void Scene::Render3DRuntime(const SceneCamera* mainCamera, const glm::mat4& mainCameraTransform, const float dt)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(mainCamera != nullptr, "Cannot render the 3D scene without a primary camera");
		if (mainCamera == nullptr)
		{
			return;
		}

		Renderer::RenderSceneRuntime(shared_from_this(), *mainCamera, mainCameraTransform, dt);
	}

	void Scene::Render3DEditor(const Camera& camera, const float dt)
	{
#pragma region old_rendering_code
		//DirectionalLightComponent* dlc = nullptr;
		//const auto sunView = m_Registry.view<DirectionalLightComponent, TransformComponent>();
		//for (const auto entity : sunView)
		//{
		//	auto [light, transform] = sunView.get<DirectionalLightComponent, TransformComponent>(entity);
		//	if (light.IsEnabled)
		//	{
		//		dlc = &light;
		//		break;
		//	}
		//}

		//if (ShouldRenderShadows(dlc))
		//{
		//	/*ShadowMapSettings shadowSettings;
		//	shadowSettings.Resolution = 1024;
		//	shadowSettings.OrthoSize = 15.0f;
		//	shadowSettings.NearPlane = 1.0f;
		//	shadowSettings.FarPlane = 100.0f;
		//	shadowSettings.EnableShadows = true;

		//	Renderer3D::BeginShadowPass(dlc->Light, shadowSettings, m_ShadowMapFramebuffer);*/

		//	/// Render all shadow-casting meshes
		//	const auto meshView = m_Registry.view<StaticMeshComponent, TransformComponent>();
		//	for (auto entity : meshView)
		//	{
		//		auto& meshComp = meshView.get<StaticMeshComponent>(entity);
		//		auto& transformComp = meshView.get<TransformComponent>(entity);

		//		if (meshComp.StaticMesh && meshComp.MeshMaterial && meshComp.Visible)
		//		{
		//			/*Renderer3D::SubmitMesh(meshComp.StaticMesh, transformComp.WorldTransform,
		//								   meshComp.MeshMaterial, meshComp.MeshTexture, 1.0f,
		//								   static_cast<int>(entity), meshComp.CastShadows);*/
		//		}
		//	}

		//	dlc->NeedsUpdate = false;

		//	//Renderer3D::EndPass();
		//}

		//std::vector<PointLight> pointLights;
		//const auto pointLightView = m_Registry.view<PointLightComponent, TransformComponent>();
		//for (const auto entity : pointLightView)
		//{
		//	auto [light, transform] = pointLightView.get<PointLightComponent, TransformComponent>(entity);
		//	if (light.IsEnabled)
		//	{
		//		pointLights.push_back(light.Light);
		//	}
		//}

		//Ref<TextureCube> skyboxTexture = nullptr;
		//const auto skyboxView = m_Registry.view<EnvironmentComponent>();
		//for (const auto entity : skyboxView)
		//{
		//	const auto& skybox = skyboxView.get<EnvironmentComponent>(entity);
		//	if (skybox.IsSkyboxEnabled && skybox.SkyboxTexture)
		//	{
		//		skyboxTexture = AssetManager::GetAsset<TextureCube>(skybox.SkyboxTexture);
		//		break;
		//	}
		//}

		///*m_EditorFramebuffer->Bind();

		//RenderCommand::SetClearColor({ 0.1f, 0.1f, 0.1f, 1 });
		//RenderCommand::Clear();*/

		///// Clear our entity ID attachment to -1, so when rendering entities they fill that space with their entity ID,
		///// and empty spacces will have -1, signaling that there is no entity.
		///// Used for mouse picking.
		///*m_EditorFramebuffer->ClearAttachment(1, -1);

		//Renderer3D::BeginGeometryPass(camera, &dlc->Light, pointLights, skyboxTexture);*/

		//const auto view = m_Registry.view<TransformComponent, StaticMeshComponent>();
		//for (const auto entity : view)
		//{
		//	auto [transform, mesh] = view.get<TransformComponent, StaticMeshComponent>(entity);

		//	if (mesh.Visible)
		//	{
		//		//Renderer3D::SubmitMesh(mesh.StaticMesh, transform.WorldTransform, mesh.MeshMaterial, mesh.MeshTexture, 1.0f, static_cast<int>(entity), mesh.CastShadows);
		//	}
		//}

		////Renderer3D::EndPass();

		//const auto textView = m_Registry.view<TransformComponent, TextComponent>();
		//for (const auto entity : textView)
		//{
		//	auto [transform, text] = textView.get<TransformComponent, TextComponent>(entity);

		//	//Renderer3D::SubmitText(text.Text, text.Font, transform.WorldTransform, text.Color, text.FontSize, static_cast<int>(entity));
		//}

		////Renderer3D::EndScene();
#pragma endregion
		Renderer::RenderSceneEditor(shared_from_this(), camera, dt);
	}

	void Scene::UpdateScripts(float ts)
	{
		KBR_TRACY_FUNCTION();

		{
			KBR_TRACY_SCOPE("Scene::UpdateScripts - Native scripts update");

			m_Registry.view<NativeScriptComponent>().each([]([[maybe_unused]] auto entity, [[maybe_unused]] const NativeScriptComponent& script)
			{
				/*if (!script.Instance)
				{
					script.Instantiate();
					script.Instance->m_Entity = Entity{ entity, this };
					script.Instance->OnCreate();
				}

				script.Instance->OnUpdate(ts);*/
			});
		}

		{
			KBR_TRACY_SCOPE("Scene::UpdateScripts - C# scripts update");

			/// Snapshot first: scripts may instantiate prefabs during OnUpdate,
			/// which mutates the ScriptComponent storage.
			std::vector<Entity> scriptEntities;
			const auto scriptView = m_Registry.view<ScriptComponent>();
			scriptEntities.reserve(static_cast<size_t>(m_Registry.storage<ScriptComponent>().size()));
			for (const auto enttId : scriptView)
				scriptEntities.emplace_back(enttId, this);

			for (const Entity entity : scriptEntities)
				ScriptEngine::OnUpdateEntity(entity, ts);
		}
	}

	void Scene::UpdatePausedScripts(const float ts)
	{
		KBR_TRACY_FUNCTION();

		/// Snapshot first so pause scripts can still mutate the script storage
		/// (for example by spawning UI or toggling canvases) safely.
		std::vector<Entity> scriptEntities;
		const auto scriptView = m_Registry.view<ScriptComponent>();
		scriptEntities.reserve(static_cast<size_t>(m_Registry.storage<ScriptComponent>().size()));
		for (const auto enttId : scriptView)
			scriptEntities.emplace_back(enttId, this);

		for (const Entity entity : scriptEntities)
			ScriptEngine::OnPauseUpdateEntity(entity, ts);
	}

	void Scene::UpdateChildTransforms(const Entity parent, const glm::mat4& parentTransform)
	{
		auto& tsc = parent.GetComponent<TransformComponent>();
		const glm::mat4 localTransform = tsc.GetTransform();
		tsc.WorldTransform = parentTransform * localTransform;
		tsc.Dirty = false;

		if (parent.HasComponent<RigidBody3DComponent>())
		{
			auto& rigidBody = parent.GetComponent<RigidBody3DComponent>();
			
			/// The transform pass clears TransformComponent::Dirty before physics runs,
		    /// so physics needs its own transient marker. Static and kinematic bodies
		    /// follow the scene transform. Dynamic bodies are owned by the solver and
		    /// are read back by JoltPhysicsSystem::SyncTransforms.
			if (rigidBody.Type != RigidBody3DComponent::BodyType::Dynamic)
				rigidBody.NeedsTransformSync = true;
		}

		//tsc.Translation = Physics::ExtractTranslationFromMatrix(tsc.WorldTransform);

		for (const UUID childID : GetChildIDs(parent))
		{
			if (const Entity child = TryGetEntityByUUID(childID))
				UpdateChildTransforms(child, tsc.WorldTransform);
		}
	}

	bool Scene::ShouldRenderShadows(const DirectionalLightComponent* dlc) const
	{
		if (m_OnlyRenderShadowMapIfLightHasChanged)
		{
			return m_EnableShadowMapping && dlc && dlc->IsEnabled && dlc->CastShadows && dlc->NeedsUpdate;
		}
		return m_EnableShadowMapping && dlc && dlc->IsEnabled && dlc->CastShadows;
	}

	DirectionalLight Scene::GetSunlight() const 
	{
		// No sunlight by default. The renderer must be able to disable the sun
		// entirely instead of silently falling back to a white directional light.
		DirectionalLight sunlight{
			.Direction = glm::vec3(0.0f, -1.0f, 0.0f),
			.Intensity = 0.0f,
			.Color = glm::vec3(1.0f),
			.IsEnabled = false
		};

		const auto sunView = m_Registry.view<DirectionalLightComponent, TransformComponent>();
		bool found = false;
		for (const auto entity : sunView)
		{
			auto [light, transform] = sunView.get<DirectionalLightComponent, TransformComponent>(entity);
			if (light.IsEnabled)
			{
				if (found)
				{
					Kerberos::Log::CoreWarn("Multiple directional lights found in the scene. Using the first one found as sunlight.");
					break;
				}

				sunlight = light.Light;
				sunlight.Direction = RotateLightDirection(transform.WorldTransform, light.Light.Direction);

				if (!std::isfinite(sunlight.Intensity) || sunlight.Intensity < 0.0f)
				{
					Kerberos::Log::CoreWarn("Directional light has an invalid intensity ({}); using 0", sunlight.Intensity);
					sunlight.Intensity = 0.0f;
				}

				found = true;
			}
		}
		return sunlight;
	}

	Entity Scene::GetPrimaryCameraEntity()
	{
		const auto view = m_Registry.view<CameraComponent>();
		for (const auto entity : view)
		{
			const auto& camera = view.get<CameraComponent>(entity);
			if (camera.IsPrimary)
			{
				return Entity{ entity, this };
			}
		}

		return {};
	}

	void Scene::MarkTransformDirty(const Entity entity)
	{
		if (!entity || !entity.HasComponent<TransformComponent>())
			return;

		entity.GetComponent<TransformComponent>().Dirty = true;
		m_AnyTransformDirty = true;
	}

	void Scene::MarkAllTransformsDirty()
	{
		m_AnyTransformDirty = true;
		m_AllTransformsDirty = true;
	}

	void Scene::CalculateEntityTransforms()
	{
		KBR_TRACY_FUNCTION();

		if (!m_AllTransformsDirty && !m_AnyTransformDirty)
			return;

		const auto view = m_Registry.view<TransformComponent>();

		if (m_AllTransformsDirty)
		{
			/// Bulk invalidation (load/copy): recompute every root once. Children
			/// are handled by UpdateChildTransforms.
			for (const auto id : view)
			{
				const Entity entity{ id, this };
				const UUID parentUUID = entity.GetComponent<HierarchyComponent>().Parent;

				/// Only calculate the transforms of root entities, since the
				/// UpdateChildTransforms function will handle all the children
				if (!parentUUID.IsValid())
					UpdateChildTransforms(entity, glm::mat4(1.0f));
			}
		}
		else
		{
			for (const auto id : view)
			{
				if (!view.get<TransformComponent>(id).Dirty)
					continue;

				const Entity entity{ id, this };

				/// A dirty ancestor recomputes this entity's subtree, so leave it
				/// to that ancestor instead of recomputing the chain per entity.
				bool hasDirtyAncestor = false;
				for (UUID parentID = entity.GetComponent<HierarchyComponent>().Parent;
				     parentID.IsValid();)
				{
					const Entity parent = TryGetEntityByUUID(parentID);
					if (!parent)
						break;
					if (parent.GetComponent<TransformComponent>().Dirty)
					{
						hasDirtyAncestor = true;
						break;
					}
					parentID = parent.GetComponent<HierarchyComponent>().Parent;
				}

				if (hasDirtyAncestor)
					continue;

				const Entity parent = TryGetEntityByUUID(entity.GetComponent<HierarchyComponent>().Parent);
				const glm::mat4 parentTransform = parent
					? parent.GetComponent<TransformComponent>().WorldTransform
					: glm::mat4(1.0f);
				UpdateChildTransforms(entity, parentTransform);
			}
		}

		m_AnyTransformDirty = false;
		m_AllTransformsDirty = false;
	}

	void Scene::CalculateEntityTransform(const Entity& entity)
	{
		if (!entity || !entity.HasComponent<TransformComponent>())
			return;

		MarkTransformDirty(entity);

		/// Collect the ancestor chain (leaf first) and find the highest dirty
		/// node. A node's local change invalidates its whole subtree, so the
		/// subtree must be rebuilt from there. 
		/// Clean ancestors above it are already current.
		m_TransformChainScratch.clear();
		for (Entity current = entity; current;)
		{
			m_TransformChainScratch.push_back(static_cast<entt::entity>(current));

			const UUID parentID = current.GetComponent<HierarchyComponent>().Parent;
			if (!parentID.IsValid())
				break;

			current = TryGetEntityByUUID(parentID);
		}

		/// Walking from the root side, the first dirty entry is the highest one.
		/// The entity itself was just marked dirty, so this always terminates.
		size_t highestDirtyIndex = 0;
		for (size_t i = m_TransformChainScratch.size(); i > 0; --i)
		{
			const Entity node{ m_TransformChainScratch[i - 1], this };
			if (node.GetComponent<TransformComponent>().Dirty)
			{
				highestDirtyIndex = i - 1;
				break;
			}
		}

		const Entity top{ m_TransformChainScratch[highestDirtyIndex], this };
		const Entity topParent = TryGetEntityByUUID(top.GetComponent<HierarchyComponent>().Parent);
		const glm::mat4 parentTransform = topParent
			? topParent.GetComponent<TransformComponent>().WorldTransform
			: glm::mat4(1.0f);
		UpdateChildTransforms(top, parentTransform);
	}

	Entity Scene::FindEntityByName(const std::string_view name)
	{
		const auto view = m_Registry.view<TagComponent>();
		for (const auto entity : view)
		{
			const auto& tag = view.get<TagComponent>(entity);
			if (tag.Tag == name)
			{
				return Entity{ entity, this };
			}
		}
		return {};
	}

	Entity Scene::FindAnimatorEntityForSkeleton(const UUID skeletonEntity)
	{
		const auto view = m_Registry.view<AnimatorComponent>();
		for (const auto entity : view)
		{
			const auto& animator = view.get<AnimatorComponent>(entity);
			const UUID animatorUUID = m_Registry.get<IDComponent>(entity).ID;

			UUID target = animator.SkeletonEntity;
			if (!target.IsValid() && m_Registry.all_of<SkeletonComponent>(entity))
				target = animatorUUID;

			if (target == skeletonEntity)
				return Entity{ entity, this };
		}

		return {};
	}

#pragma region ComponentAddedSpecializations

	template <typename T>
	void Scene::OnComponentAdded(Entity /*entity*/, T& /*component*/)
	{
		static_assert(sizeof(T) == 0, "No template specialization found for this type");
	}

	template <>
	void Scene::OnComponentAdded<CameraComponent>([[maybe_unused]] Entity entity, CameraComponent& component)
	{
		component.Camera.SetViewportSize(m_ViewportWidth, m_ViewportHeight);
	}

	template <>
	void Scene::OnComponentAdded<IDComponent>(Entity, IDComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<TransformComponent>(Entity, TransformComponent&)
	{
	}

    template <>
	void Scene::OnComponentAdded<JointComponent>(Entity, JointComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<SkeletonComponent>(Entity, SkeletonComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<SkinnedMeshComponent>(Entity, SkinnedMeshComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<AnimatorComponent>(Entity, AnimatorComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<SocketComponent>(Entity, SocketComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<RagdollComponent>(Entity, RagdollComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<TagComponent>(Entity, TagComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<SpriteRendererComponent>(Entity, SpriteRendererComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<ScriptComponent>(Entity, ScriptComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<NativeScriptComponent>(Entity, NativeScriptComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<StaticMeshComponent>(Entity, StaticMeshComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<ModelComponent>(Entity, ModelComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<DirectionalLightComponent>(Entity, DirectionalLightComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<PointLightComponent>(Entity, PointLightComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<SpotLightComponent>(Entity, SpotLightComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<HierarchyComponent>(Entity, HierarchyComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<RigidBody3DComponent>(Entity, RigidBody3DComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<BoxCollider3DComponent>(const Entity entity, BoxCollider3DComponent&)
	{
		if (entity.HasComponent<RigidBody3DComponent>())
		{
			entity.GetComponent<RigidBody3DComponent>().IsDirty = true;
		}
	}

	template <>
	void Scene::OnComponentAdded<SphereCollider3DComponent>(const Entity entity, SphereCollider3DComponent&)
	{
		if (entity.HasComponent<RigidBody3DComponent>())
		{
			entity.GetComponent<RigidBody3DComponent>().IsDirty = true;
		}
	}

	template <>
	void Scene::OnComponentAdded<CapsuleCollider3DComponent>(const Entity entity, CapsuleCollider3DComponent&)
	{
		if (entity.HasComponent<RigidBody3DComponent>())
		{
			entity.GetComponent<RigidBody3DComponent>().IsDirty = true;
		}
	}

	template <>
	void Scene::OnComponentAdded<MeshCollider3DComponent>(const Entity entity, MeshCollider3DComponent& component)
	{
		const auto& smc = entity.GetComponent<StaticMeshComponent>();
		if (smc.StaticMesh == nullptr)
		{
			Kerberos::Log::CoreWarn("MeshCollider3DComponent on entity {} does not have a valid static mesh!", entity.GetComponent<TagComponent>().Tag);
			return;
		}

		component.Mesh = smc.StaticMesh;

		if (entity.HasComponent<RigidBody3DComponent>())
		{
			entity.GetComponent<RigidBody3DComponent>().IsDirty = true;
		}
	}

	template <>
	void Scene::OnComponentAdded<EnvironmentComponent>(Entity, EnvironmentComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<TextComponent>(Entity, TextComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<UICanvasComponent>(Entity, UICanvasComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<UIElementComponent>(Entity, UIElementComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<AudioSource3DComponent>(Entity, AudioSource3DComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<AudioSource2DComponent>(Entity, AudioSource2DComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<AudioListenerComponent>(Entity, AudioListenerComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<PrefabInstanceComponent>(Entity, PrefabInstanceComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<ParticleEmitterComponent>(Entity, ParticleEmitterComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<GrassFieldComponent>(Entity, GrassFieldComponent&)
	{
	}

	template <>
	void Scene::OnComponentAdded<GrassInteractorComponent>(Entity, GrassInteractorComponent&)
	{
	}

	template <> void Scene::OnComponentAdded<AIBlackboardComponent>(Entity, AIBlackboardComponent&) {}
    template <> void Scene::OnComponentAdded<AIStateMachineComponent>(Entity, AIStateMachineComponent&) {}
	template <> void Scene::OnComponentAdded<AIControllerComponent>(Entity, AIControllerComponent&) {}
    template <> void Scene::OnComponentAdded<AIPerceptionComponent>(Entity, AIPerceptionComponent&) {}
	template <> void Scene::OnComponentAdded<AITargetableComponent>(Entity, AITargetableComponent&) {}

#pragma endregion
}
