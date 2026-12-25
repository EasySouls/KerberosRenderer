#pragma once

#include "Components.hpp"
#include "AnimationRuntime.hpp"
#include "RagdollSystem.hpp"
#include "Camera/EditorCamera.hpp"
#include "Camera/SceneCamera.hpp"
#include "Core/UUID.hpp"
#include "Physics/Jolt/JoltPhysicsSystem.hpp"
#include "Assets/Asset.hpp"
#include "AI/AISystem.hpp"
#include "UI/UISystem.hpp"
#include "Audio/AudioSystem.hpp"

#include <entt/single_include/entt/entt.hpp>
#include <span>
#include <string_view>
#include <memory>
#include <utility>

namespace Kerberos
{
	class Entity;
	class HierarchyPanel;
	class Prefab;

	class Scene final : public std::enable_shared_from_this<Scene>, public Asset
	{
    public:
        Scene();
		~Scene() override;

        Scene(const Scene& other) = delete;
        Scene(Scene&& other) noexcept = delete;
        Scene& operator=(const Scene& other) = delete;
        Scene& operator=(Scene&& other) noexcept = delete;

		void OnRuntimeStart();
		void OnRuntimeStop();
		void OnSimulationStart();
		void OnSimulationStop();

		/// Editor-only debugging pause (toolbar). It freezes the editor/simulate
		/// preview and, in Play, the runtime world. It is never driven by gameplay.
		void SetEditorPaused(bool isPaused);
		bool IsEditorPaused() const { return m_IsEditorPaused; }

		/// Runtime gameplay pause (like a game pause menu).
		void SetGamePaused(bool isPaused);
		bool IsGamePaused() const { return m_IsGamePaused; }

		/// True when the world is frozen by either pause source.
		bool IsPaused() const { return m_IsEditorPaused || m_IsGamePaused; }
		bool IsRunning() const { return m_IsRunning; }

		void OnUpdateEditor(float ts, const Camera& camera);
		void OnUpdateSimulation(float ts, const Camera& camera);
		void OnUpdateRuntime(float ts);

		/**
		 * @brief Create an entity in the scene and assigns it a transform component
		 *
		 * @return Entity The entity created
		 */
		Entity CreateEntity(const std::string& name = std::string(), UUID parentId = UUID::Invalid());

		Entity CreateEntityWithUUID(const std::string& name, uint64_t uuid);

		/**
		 * @brief Destroy an entity in the scene
		 *
		 * @param entity The entity to destroy
		 */
		void DestroyEntity(Entity entity);

		/**
		 * @brief Duplicates an entity in the scene
		 *
		 * It new entity gets the associated assets, so if the assets are modified, the duplicated entity will reflect those changes.
		 *
		 * @param entity The entity to duplicate
		 * @param duplicateChildren If true, duplicates the children of the entity as well
		 * @return Entity The duplicated entity
		 */
		Entity DuplicateEntity(Entity entity, bool duplicateChildren);

		void CreateChild(Entity entity);

		Entity InstantiatePrefab(AssetHandle prefabHandle, const std::string& rootName = std::string());

		/**
		 * @brief Instantiates an already-loaded prefab synchronously.
		 *
		 * The returned entity is the synthetic instance root when
		 * Prefab::RequiresInstanceRoot is true, otherwise it is the prefab's
		 * root node. Authored prefabs use their saved root node directly. Its
		 * PrefabInstanceComponent records the prefab's handle (which may be
		 * invalid for in-memory prefabs created outside the asset manager).
		 */
		Entity InstantiatePrefab(const Ref<Prefab>& prefab, const std::string& rootName = std::string());

		Entity GetEntityByUUID(UUID uuid) const;

		/// Returns an invalid entity when the UUID is not present in the scene.
		/// Prefer this over GetEntityByUUID for references that may be stale.
		Entity TryGetEntityByUUID(UUID uuid) const;

		/// Returns true while the entity handle still refers to a live entity.
		/// Safe to call on handles that may have been destroyed.
		bool IsEntityValid(const Entity& entity) const;

		void SetParent(Entity child, Entity parent, bool keepWorldTransform = true);
		Entity GetParent(Entity child) const;
		void RemoveParent(Entity child);
		std::vector<Entity> GetChildren(Entity parent) const;

		/// Direct view of the child UUID list without allocating. The span is
		/// invalidated by any hierarchy mutation (SetParent, RemoveParent,
		/// destroy, create, deserialization). 
		/// Resolve each ID with TryGetEntityByUUID.
		// Stale IDs are skipped.
		std::span<const UUID> GetChildIDs(Entity parent) const;

		const std::vector<entt::entity>& GetRootEntities() const { return m_RootEntities; }

		void OnViewportResize(uint32_t width, uint32_t height);

		/// Starts every animator according to its authored PlayOnStart flag and resets its time.
		void StartAnimators();
		/// Stops every animator and returns it to the beginning of its clip.
		void StopAnimators();

		void SetIs3D(const bool is3D) { m_Is3D = is3D; }
		void SetEnableShadowMapping(const bool enable) { m_EnableShadowMapping = enable; }

		DirectionalLight GetSunlight() const;

		Entity GetPrimaryCameraEntity();
		void CalculateEntityTransforms();
		void CalculateEntityTransform(const Entity& entity);

		/// Flags an entity whose local TRS changed. The transform pass then
		/// recomputes it and its descendants once per frame.
		void MarkTransformDirty(Entity entity);

		/// Flags every transform as stale. Use for bulk edits, scene load, and
		/// scene copy, where tracking individual entities is not practical.
		void MarkAllTransformsDirty();

		Entity FindEntityByName(std::string_view name);

		/// Finds the animator that drives a skeleton entity. Checks the skeleton entity itself and
		/// then animators that explicitly reference it through SkeletonEntity.
		Entity FindAnimatorEntityForSkeleton(UUID skeletonEntity);

		bool& GetOnlyRenderShadowMapIfLightHasChanged() { return m_OnlyRenderShadowMapIfLightHasChanged; }

		const PhysicsSystem& GetPhysicsSystem() const;
		PhysicsSystem& GetPhysicsSystem();

		AnimationRuntime& GetAnimationRuntime();
		const AnimationRuntime& GetAnimationRuntime() const;

		RagdollSystem& GetRagdollSystem();
		const RagdollSystem& GetRagdollSystem() const;

		UISystem& GetUISystem() { return m_UISystem; }
		const UISystem& GetUISystem() const { return m_UISystem; }

		AudioSystem& GetAudioSystem() { return m_AudioSystem; }
		const AudioSystem& GetAudioSystem() const { return m_AudioSystem; }

		/// Per-frame host input snapshot for the game UI (Play/Simulate/Edit).
		void SetUIInput(const UIInputState& input) { m_UIInput = input; }
		const UIInputState& GetUIInput() const { return m_UIInput; }

		/// True while a modal UI canvas or a focused text field wants pointer/keyboard input.
		bool IsUIInputCaptured() const { return m_UISystem.IsInputCaptured(); }

		AISystem& GetAISystem();
        const AISystem& GetAISystem() const;

		/// Dispatches events collected by the animation runtime. No-op outside Play mode.
		void DispatchAnimationEvents();

		void SetName(const std::string& name) { m_Name = name; }
		const std::string& GetName() const { return m_Name; }

		/// Creates a deep copy that preserves UUIDs and authored component data
		/// while resetting transient runtime state.
		static Ref<Scene> Copy(const Ref<Scene>& other);

		const entt::registry& GetRegistry() const { return m_Registry; }

		static constexpr AssetType Type = AssetType::Scene;

		AssetType GetType() override
		{
            return Type;
		}
	    
	    template<typename... Components>
	    void AppendEntityIDsWith(std::vector<UUID>& outIDs) const
		{
		    const auto view = m_Registry.view<Components...>();
		    for (auto entity : view)
		            outIDs.push_back(m_Registry.get<IDComponent>(entity).ID);
		}
	    
	    void AppendEntityIDsWithTag(std::string_view tag, std::vector<UUID>& outIDs) const;

	private:
		template<typename T>
		void OnComponentAdded(Entity entity, T& component);

		Entity InstantiatePrefab(const Ref<Prefab>& prefab, AssetHandle prefabHandle,
		                         const std::string& rootName);

		void Render2DRuntime(const SceneCamera* mainCamera, const glm::mat4& mainCameraTransform, float dt);
		void Render3DRuntime(const SceneCamera* mainCamera, const glm::mat4& mainCameraTransform, float dt);
		void Render3DEditor(const Camera& camera, float dt);

		void UpdateScripts(float ts);
		void UpdatePausedScripts(float ts);

		void UpdateChildTransforms(Entity parent, const glm::mat4& parentTransform);

		bool ShouldRenderShadows(const DirectionalLightComponent* dlc) const;

		static void CopyEntityRecursive(const Ref<Scene>& other, entt::entity sourceEntity, const Ref<Scene>& newScene, entt::entity parentNewEntity);

		std::pair<const SceneCamera*, glm::mat4> FindPrimaryCamera();

		template<typename Component>
		static void CopyComponent(entt::registry&, entt::registry&)
		{

		}

	private:
		std::string m_Name = "Untitled Scene";

		entt::registry m_Registry;

		uint32_t m_ViewportWidth = 0;
		uint32_t m_ViewportHeight = 0;

		bool m_IsEditorPaused = false;
		bool m_IsGamePaused = false;
		bool m_IsRunning = false;

		bool m_Is3D = true;
		bool m_EnableShadowMapping = true;
		bool m_OnlyRenderShadowMapIfLightHasChanged = false;

		std::unordered_map<UUID, Entity> m_UUIDToEntityMap;

		std::vector<entt::entity> m_RootEntities;

		bool m_AnyTransformDirty = true;
		bool m_AllTransformsDirty = true;

		/// Scratch ancestor chain for CalculateEntityTransform (leaf first, then
		/// reversed to root first). Must not be used reentrantly.
		std::vector<entt::entity> m_TransformChainScratch;

		JoltPhysicsSystem* m_PhysicsSystem;
        AnimationRuntime m_AnimationRuntime;
		RagdollSystem m_RagdollSystem;
        AISystem m_AISystem;
        UISystem m_UISystem;
        AudioSystem m_AudioSystem;
        UIInputState m_UIInput{};

		friend class Entity;
		friend class Renderer;
		friend class AnimationRuntime;
		friend class RagdollSystem;
		friend class JoltPhysicsSystem;
		friend class HierarchyPanel;
		friend class SceneSerializer;
		friend class RayTracingSceneCache;
		friend class ParticleSystem;
        friend class AnimationSystem;
        friend class SkinningSystem;
        friend class AISystem;
        friend class UISystem;
        friend class AudioSystem;
	};
}
