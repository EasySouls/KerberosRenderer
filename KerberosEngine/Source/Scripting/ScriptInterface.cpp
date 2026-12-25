
#include "ScriptInterface.hpp"

#include "Application.hpp"
#include "Input/InputSystem.hpp"
#include "Input/KeyCodes.hpp"
#include "Scene/Scene.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Scripting/ScriptInstance.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "Scene/Components/PhysicsComponents.hpp"
#include "Scene/Components/AudioComponents.hpp"
#include "Scene/Components/ParticleComponents.hpp"
#include "Scene/Components/AIComponents.hpp"
#include "AI/AIKeys.hpp"
#include "AI/AIStateTreeRegistry.hpp"
#include "Assets/AssetManager.hpp"
#include "Profiling/Profilers.hpp"
#include "Renderer/Renderer.hpp"

#include <algorithm>
#include <exception>

#include <glm/glm.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/Body.h>

#include <memory>


import Kerberos;

namespace Kerberos
{
	/// Structure matching the layout expected by C# SetNativeCallbacks.
	/// Each entry is a function pointer to a native callback.
	struct NativeCallbackTable
	{
		void* NativeLog;
		void* Entity_HasComponent;
		void* Entity_AddComponent;
		void* Entity_FindEntityByName;
		void* Entity_Instantiate;
		void* Entity_InstantiatePrefab;
	    void* Entity_GetParent;
	    void* Entity_GetChildren;
	    void* Entity_FindChildByName;
	    void* Entity_GetName;
	    void* Entity_SetName;

		void* TransformComponent_GetTranslation;
		void* TransformComponent_SetTranslation;
		void* TransformComponent_GetRotation;
		void* TransformComponent_SetRotation;
		void* TransformComponent_GetScale;
		void* TransformComponent_SetScale;

		void* StaticMeshComponent_GetMesh;
		void* StaticMeshComponent_SetMesh;

		void* Rigidbody3DComponent_GetVelocity;
		void* Rigidbody3DComponent_SetVelocity;
		void* Rigidbody3DComponent_ApplyImpulse;
		void* Rigidbody3DComponent_ApplyImpulseAtPoint;

		void* TextComponent_SetText;
		void* TextComponent_GetText;
		void* TextComponent_SetColor;
		void* TextComponent_GetColor;
		void* TextComponent_SetFontSize;
		void* TextComponent_GetFontSize;
		void* TextComponent_SetFontPath;
		void* TextComponent_GetFontPath;

		void* Input_IsKeyDown;
	    void* Input_IsKeyPressed;
	    void* Input_IsKeyReleased;
		void* Input_IsMouseButtonDown;
	    void* Input_IsMouseButtonPressed;
	    void* Input_IsMouseButtonReleased;
	    void* Input_GetMousePosition;
	    void* Input_GetMouseDelta;
	    void* Input_GetMouseScrollDelta;
	    void* Input_SetCursorLocked;
	    void* Input_IsCursorLocked;

		void* AudioSource2DComponent_Play;
		void* AudioSource2DComponent_Stop;
		void* AudioSource2DComponent_SetVolume;
		void* AudioSource2DComponent_GetVolume;
		void* AudioSource2DComponent_SetLooping;
		void* AudioSource2DComponent_IsLooping;

		void* AudioSource3DComponent_Play;
		void* AudioSource3DComponent_Stop;
		void* AudioSource3DComponent_SetVolume;
		void* AudioSource3DComponent_GetVolume;
		void* AudioSource3DComponent_SetLooping;
		void* AudioSource3DComponent_IsLooping;

		void* Physics_Raycast;
		void* Physics_OverlapBox;
		void* Physics_OverlapBoxForEntity;
		void* Physics_OverlapSphere;
		void* Physics_OverlapSphereForEntity;
	    
		void* AnimatorComponent_Play;
		void* AnimatorComponent_PlayByName;
		void* AnimatorComponent_Stop;
		void* AnimatorComponent_Pause;
		void* AnimatorComponent_GetTime;
		void* AnimatorComponent_SetTime;
		void* AnimatorComponent_GetSpeed;
		void* AnimatorComponent_SetSpeed;
		void* AnimatorComponent_IsPlaying;
		void* AnimatorComponent_SetPlaying;
		void* AnimatorComponent_IsLooping;
		void* AnimatorComponent_SetLooping;
		void* AnimatorComponent_GetPlayOnStart;
		void* AnimatorComponent_SetPlayOnStart;
		void* AnimatorComponent_GetActiveClip;
		void* AnimatorComponent_SetActiveClip;
		void* AnimatorComponent_GetClipCount;
		void* AnimatorComponent_GetClipDuration;
		void* AnimatorComponent_CrossFade;
		void* AnimatorComponent_CrossFadeByName;

		void* Socket_Attach;
		void* Socket_Detach;

		void* RagdollComponent_EnableRagdoll;
		void* RagdollComponent_DisableRagdoll;
		void* RagdollComponent_IsRagdoll;
		void* RagdollComponent_GetState;
		void* RagdollComponent_GetWeight;
		void* RagdollComponent_GetBlendDuration;
		void* RagdollComponent_SetBlendDuration;
		void* RagdollComponent_GetStartInRagdoll;
		void* RagdollComponent_SetStartInRagdoll;
		void* RagdollComponent_GetJointRadiusScale;
		void* RagdollComponent_SetJointRadiusScale;

		void* Rigidbody3DComponent_GetBodyType;
		void* Rigidbody3DComponent_SetBodyType;
		void* Rigidbody3DComponent_GetMass;
		void* Rigidbody3DComponent_SetMass;
		void* Rigidbody3DComponent_GetAngularVelocity;
		void* Rigidbody3DComponent_SetAngularVelocity;
		void* Rigidbody3DComponent_GetUseGravity;
		void* Rigidbody3DComponent_SetUseGravity;
		void* Rigidbody3DComponent_GetFriction;
		void* Rigidbody3DComponent_SetFriction;
		void* Rigidbody3DComponent_GetRestitution;
		void* Rigidbody3DComponent_SetRestitution;

		void* BoxCollider3DComponent_GetSize;
		void* BoxCollider3DComponent_SetSize;
		void* BoxCollider3DComponent_GetOffset;
		void* BoxCollider3DComponent_SetOffset;
		void* BoxCollider3DComponent_GetIsTrigger;
		void* BoxCollider3DComponent_SetIsTrigger;
		void* BoxCollider3DComponent_GetEnabled;
		void* BoxCollider3DComponent_SetEnabled;

		void* SphereCollider3DComponent_GetRadius;
		void* SphereCollider3DComponent_SetRadius;
		void* SphereCollider3DComponent_GetOffset;
		void* SphereCollider3DComponent_SetOffset;
		void* SphereCollider3DComponent_GetIsTrigger;
		void* SphereCollider3DComponent_SetIsTrigger;
		void* SphereCollider3DComponent_GetEnabled;
		void* SphereCollider3DComponent_SetEnabled;

		void* CapsuleCollider3DComponent_GetRadius;
		void* CapsuleCollider3DComponent_SetRadius;
		void* CapsuleCollider3DComponent_GetHeight;
		void* CapsuleCollider3DComponent_SetHeight;
		void* CapsuleCollider3DComponent_GetOffset;
		void* CapsuleCollider3DComponent_SetOffset;
		void* CapsuleCollider3DComponent_GetIsTrigger;
		void* CapsuleCollider3DComponent_SetIsTrigger;
		void* CapsuleCollider3DComponent_GetEnabled;
		void* CapsuleCollider3DComponent_SetEnabled;

		void* MeshCollider3DComponent_GetMesh;
		void* MeshCollider3DComponent_SetMesh;
		void* MeshCollider3DComponent_GetOffset;
		void* MeshCollider3DComponent_SetOffset;
		void* MeshCollider3DComponent_GetIsTrigger;
		void* MeshCollider3DComponent_SetIsTrigger;
		void* MeshCollider3DComponent_GetEnabled;
		void* MeshCollider3DComponent_SetEnabled;

		void* AI_RegisterStateTree;
		void* AI_UnregisterStateTree;
		void* AI_StateTreeExists;

		void* AIBlackboard_HasKey;
		void* AIBlackboard_RemoveKey;
		void* AIBlackboard_Clear;
		void* AIBlackboard_GetFloat;
		void* AIBlackboard_SetFloat;
		void* AIBlackboard_GetInt;
		void* AIBlackboard_SetInt;
		void* AIBlackboard_GetBool;
		void* AIBlackboard_SetBool;
		void* AIBlackboard_GetVec3;
		void* AIBlackboard_SetVec3;
		void* AIBlackboard_GetEntity;
		void* AIBlackboard_SetEntity;
		void* AIBlackboard_GetString;
		void* AIBlackboard_SetString;

		void* AIStateMachine_GetTreeName;
		void* AIStateMachine_SetTreeName;
		void* AIStateMachine_GetCurrentState;
		void* AIStateMachine_GetPreviousState;
		void* AIStateMachine_GetTimeInState;
		void* AIStateMachine_RequestState;
		void* AIStateMachine_ResetRuntime;

		void* AIController_GetDesiredVelocity;
		void* AIController_SetDesiredVelocity;
		void* AIController_GetLookAtTarget;
		void* AIController_SetLookAtTarget;
		void* AIController_GetWantsToAttack;
		void* AIController_SetWantsToAttack;
		void* AIController_GetEnabled;
		void* AIController_SetEnabled;

		void* AIPerception_GetSightRadius;
		void* AIPerception_SetSightRadius;
		void* AIPerception_GetLoseRadius;
		void* AIPerception_SetLoseRadius;
		void* AIPerception_GetFieldOfView;
		void* AIPerception_SetFieldOfView;
		void* AIPerception_GetEyeHeight;
		void* AIPerception_SetEyeHeight;
		void* AIPerception_GetInterval;
		void* AIPerception_SetInterval;
		void* AIPerception_GetRequireLineOfSight;
		void* AIPerception_SetRequireLineOfSight;
		void* AIPerception_GetFactionId;
		void* AIPerception_SetFactionId;

		void* AITargetable_GetFactionId;
		void* AITargetable_SetFactionId;

		// Game UI
		void* UI_IsInputCaptured;
		void* UIElement_SetText;
		void* UIElement_GetText;
		void* UIElement_SetValue;
		void* UIElement_GetValue;
		void* UIElement_SetVisible;
		void* UIElement_GetVisible;
		void* UIElement_GetClicked;
		void* UIElement_GetIsHovered;
		void* UIElement_SetIsOn;
		void* UIElement_GetIsOn;
		void* UIElement_GetInputText;
		void* UICanvas_SetVisible;
		void* UICanvas_GetVisible;
		void* UICanvas_SetBlockSceneInput;
		void* UICanvas_GetBlockSceneInput;

		// Graphics settings facade
		void* Graphics_IsRayTracingSupported;
		void* Graphics_GetRayQueryShadows;
		void* Graphics_SetRayQueryShadows;
		void* Graphics_GetRayQuerySoftShadows;
		void* Graphics_SetRayQuerySoftShadows;
		void* Graphics_GetRayQueryAmbientOcclusion;
		void* Graphics_SetRayQueryAmbientOcclusion;
		void* Graphics_GetGtao;
		void* Graphics_SetGtao;
		void* Graphics_GetPointShadows;
		void* Graphics_SetPointShadows;
		void* Graphics_GetPcf;
		void* Graphics_SetPcf;
		void* Graphics_GetExposureCompensation;
		void* Graphics_SetExposureCompensation;
		void* Graphics_GetAntiAliasing;
		void* Graphics_SetAntiAliasing;

		void* Scene_GetAllEntities;
		void* Scene_QueryEntities;
		void* Scene_QueryEntitiesByTag;
		void* Entity_IsValid;

		void* Entity_InstantiatePrefabNamed;
		void* PrefabInstanceComponent_GetPrefabAsset;

		void* Game_SetPaused;
		void* Game_IsPaused;
		void* Audio_PlaySound;
		void* ParticleEmitterComponent_SetActive;
		void* ParticleEmitterComponent_GetActive;
		void* ParticleEmitterComponent_SetSpawnRate;
		void* ParticleEmitterComponent_GetSpawnRate;
		void* ParticleEmitterComponent_Burst;

		// Appended audio callbacks. Keep in sync with InternalCalls.cs ReadNext order.
		void* AudioSource2DComponent_IsPlaying;
		void* AudioSource2DComponent_SetPitch;
		void* AudioSource2DComponent_GetPitch;
		void* AudioSource2DComponent_SetPlayOnStart;
		void* AudioSource2DComponent_GetPlayOnStart;

		void* AudioSource3DComponent_IsPlaying;
		void* AudioSource3DComponent_SetPitch;
		void* AudioSource3DComponent_GetPitch;
		void* AudioSource3DComponent_SetPlayOnStart;
		void* AudioSource3DComponent_GetPlayOnStart;
		void* AudioSource3DComponent_SetMinDistance;
		void* AudioSource3DComponent_GetMinDistance;
		void* AudioSource3DComponent_SetMaxDistance;
		void* AudioSource3DComponent_GetMaxDistance;

		void* Audio_StopSound;
		void* Audio_PlaySound3D;
	};

	/// Component type name to HasComponent check mapping
	static std::unordered_map<std::string, std::function<bool(Entity)>> s_EntityHasComponentFunctions{};

    using EntityQueryFn = std::function<void(Scene&, std::vector<UUID>&)>;
    static std::unordered_map<std::string, EntityQueryFn> s_EntityQueryFunctions{};

	// ====================================================================
	// Native callback implementations (called from C# via function pointers)
	// ====================================================================

	static void NativeLog(const char* message)
	{
		if (message)
			Log::CoreInfo("C# Log: {0}", message);
	}

	static uint8_t Entity_HasComponent(const uint64_t entityID, const char* componentTypeName)
	{
		KBR_TRACY_FUNCTION();

		if (!componentTypeName)
			return 0;

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->GetEntityByUUID(UUID(entityID));
			const std::string typeName(componentTypeName);

			if (s_EntityHasComponentFunctions.contains(typeName))
				return s_EntityHasComponentFunctions.at(typeName)(entity) ? 1 : 0;
		}
		return 0;
	}

	static auto AddComponentTypeByName(const std::string& qualifiedTypeName) -> std::function<void(Entity)>
	{
		KBR_TRACY_FUNCTION();

		const std::string typeName = qualifiedTypeName.substr(qualifiedTypeName.find_last_of('.') + 1);

		if (typeName == "SpriteRendererComponent")
			return [](Entity entity) { return entity.AddComponent<SpriteRendererComponent>(); };
		if (typeName == "CameraComponent")
			return [](Entity entity) { return entity.AddComponent<CameraComponent>(); };
		if (typeName == "StaticMeshComponent")
			return [](Entity entity) { return entity.AddComponent<StaticMeshComponent>(); };
		if (typeName == "DirectionalLightComponent")
			return [](Entity entity) { return entity.AddComponent<DirectionalLightComponent>(); };
		if (typeName == "PointLightComponent")
			return [](Entity entity) { return entity.AddComponent<PointLightComponent>(); };
		if (typeName == "SpotLightComponent")
			return [](Entity entity) { return entity.AddComponent<SpotLightComponent>(); };
		if (typeName == "EnvironmentComponent")
			return [](Entity entity) { return entity.AddComponent<EnvironmentComponent>(); };
		if (typeName == "TextComponent")
			return [](Entity entity) { return entity.AddComponent<TextComponent>(); };
		if (typeName == "UICanvasComponent")
			return [](Entity entity) { return entity.AddComponent<UICanvasComponent>(); };
		if (typeName == "UIElementComponent")
			return [](Entity entity) { return entity.AddComponent<UIElementComponent>(); };
		if (typeName == "RigidBody3DComponent")
			return [](Entity entity) { return entity.AddComponent<RigidBody3DComponent>(); };
		if (typeName == "BoxCollider3DComponent")
			return [](Entity entity) { return entity.AddComponent<BoxCollider3DComponent>(); };
		if (typeName == "SphereCollider3DComponent")
			return [](Entity entity) { return entity.AddComponent<SphereCollider3DComponent>(); };
		if (typeName == "CapsuleCollider3DComponent")
			return [](Entity entity) { return entity.AddComponent<CapsuleCollider3DComponent>(); };
		if (typeName == "MeshCollider3DComponent")
			return [](Entity entity) { return entity.AddComponent<MeshCollider3DComponent>(); };
		if (typeName == "AudioSource2DComponent")
			return [](Entity entity) { return entity.AddComponent<AudioSource2DComponent>(); };
		if (typeName == "AudioSource3DComponent")
			return [](Entity entity) { return entity.AddComponent<AudioSource3DComponent>(); };
		if (typeName == "AudioListenerComponent")
			return [](Entity entity) { return entity.AddComponent<AudioListenerComponent>(); };
		if (typeName == "AnimatorComponent")
			return [](Entity entity) { return entity.AddComponent<AnimatorComponent>(); };
		if (typeName == "SocketComponent")
			return [](Entity entity) { return entity.AddComponent<SocketComponent>(); };
		if (typeName == "RagdollComponent")
			return [](Entity entity) { return entity.AddComponent<RagdollComponent>(); };
		if (typeName == "AIBlackboardComponent")
			return [](Entity entity) { return entity.AddComponent<AIBlackboardComponent>(); };
		if (typeName == "AIStateMachineComponent")
			return [](Entity entity) { return entity.AddComponent<AIStateMachineComponent>(); };
		if (typeName == "AIControllerComponent")
			return [](Entity entity) { return entity.AddComponent<AIControllerComponent>(); };
		if (typeName == "AIPerceptionComponent")
			return [](Entity entity) { return entity.AddComponent<AIPerceptionComponent>(); };
		if (typeName == "AITargetableComponent")
			return [](Entity entity) { return entity.AddComponent<AITargetableComponent>(); };

		KBRAssert(false, "Unknown component type: {0}", typeName);
		return nullptr;
	}

    /// String return buffer (managed side will read from this pointer)
    static std::string s_StringReturnBuffer;

	static void Entity_AddComponent(const uint64_t entityID, const char* componentTypeName)
	{
		KBR_TRACY_FUNCTION();

		if (!componentTypeName)
			return;

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->GetEntityByUUID(UUID(entityID));
			const std::string typeName(componentTypeName);

			if (const auto addComponentFunc = AddComponentTypeByName(typeName))
			{
				addComponentFunc(entity);
			}
		}
	}

	static uint64_t Entity_FindEntityByName(const char* name)
	{
		KBR_TRACY_FUNCTION();

		if (!name)
			return UUID::Invalid();

		const std::string nameStr(name);

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			if (const Entity entity = scene->FindEntityByName(nameStr))
			{
				return entity.GetUUID();
			}
		}
		return UUID::Invalid();
	}

	static uint64_t Entity_Instantiate(const char* name)
	{
		KBR_TRACY_FUNCTION();

		const std::string nameStr = name ? std::string(name) : "Entity";
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->CreateEntity(nameStr);
			return entity.GetUUID();
		}
		return UUID::Invalid();
	}

	static uint64_t Entity_InstantiatePrefab(const uint64_t prefabHandle)
	{
		KBR_TRACY_FUNCTION();

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->InstantiatePrefab(AssetHandle(prefabHandle));
			if (!entity)
				return UUID::Invalid();

			return entity.GetUUID();
		}
		return UUID::Invalid();
	}

	static uint64_t Entity_InstantiatePrefabNamed(const uint64_t prefabHandle, const char* rootName)
	{
		KBR_TRACY_FUNCTION();

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->InstantiatePrefab(
				AssetHandle(prefabHandle), rootName ? std::string(rootName) : std::string{});
			if (!entity)
				return UUID::Invalid();

			return entity.GetUUID();
		}
		return UUID::Invalid();
	}

	static uint64_t PrefabInstanceComponent_GetPrefabAsset(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<PrefabInstanceComponent>())
				return entity.GetComponent<PrefabInstanceComponent>().PrefabAsset;
		}
		return UUID::Invalid();
	}

    static uint8_t Entity_IsValid(const uint64_t entityID)
    {
        KBR_TRACY_FUNCTION();

        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
            return scene->IsEntityValid(scene->TryGetEntityByUUID(UUID(entityID))) ? 1 : 0;

        return 0;
    }

    static uint64_t Entity_GetParent(const uint64_t entityID)
    {
        KBR_TRACY_FUNCTION();

        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
        {
            const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
            if (entity && entity.HasComponent<HierarchyComponent>())
                return entity.GetComponent<HierarchyComponent>().Parent;

            return UUID::Invalid();
        }
        return UUID::Invalid();
    }

    static int32_t Entity_GetChildren(const uint64_t entityID, uint64_t* outChildren, const int32_t maxChildren)
    {
        KBR_TRACY_FUNCTION();

        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
        {
            const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
            if (!entity || !entity.HasComponent<HierarchyComponent>())
                return 0;

            const auto& children = entity.GetComponent<HierarchyComponent>().Children;
            const int32_t total = static_cast<int32_t>(children.size());
            if (outChildren && maxChildren > 0)
            {
                const int32_t count = std::min(total, maxChildren);
                for (int32_t i = 0; i < count; ++i)
                    outChildren[i] = children[static_cast<size_t>(i)];
            }
            return total;
        }
        return 0;
    }

    static uint64_t Entity_FindChildByName(const uint64_t entityID, const char* name, const uint8_t recursive)
    {
        KBR_TRACY_FUNCTION();

        if (!name)
            return UUID::Invalid();

        const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
        if (!scene)
            return UUID::Invalid();

        const Entity root = scene->TryGetEntityByUUID(UUID(entityID));
        if (!root)
            return UUID::Invalid();

        const std::string nameStr(name);
        std::function<UUID(const Entity&)> findChild = [&](const Entity& parent) -> UUID
        {
            for (const UUID childID : scene->GetChildIDs(parent))
            {
                const Entity child = scene->TryGetEntityByUUID(childID);
                if (!child)
                    continue;

                if (child.GetName() == nameStr)
                    return childID;

                if (recursive)
                {
                    if (const UUID found = findChild(child); found.IsValid())
                        return found;
                }
            }
            return UUID::Invalid();
        };

        return findChild(root);
    }

    static const char* Entity_GetName(const uint64_t entityID)
    {
        KBR_TRACY_FUNCTION();

        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
        {
            const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
            if (!entity || !entity.HasComponent<TagComponent>())
                return nullptr;

            s_StringReturnBuffer = entity.GetComponent<TagComponent>().Tag;
            return s_StringReturnBuffer.c_str();
        }
        return nullptr;
    }

    static void Entity_SetName(const uint64_t entityID, const char* name)
    {
        KBR_TRACY_FUNCTION();

        if (!name)
            return;

        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
        {
            const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
            if (!entity || !entity.HasComponent<TagComponent>())
                return;

            entity.GetComponent<TagComponent>().Tag = std::string(name);
        }
    }

    static int32_t CopyEntityIDsToBuffer(const std::vector<UUID>& ids, uint64_t* outEntities,
                                         const int32_t maxEntities)
    {
        const int32_t total = static_cast<int32_t>(ids.size());
        if (!outEntities || maxEntities <= 0)
            return total;

        const int32_t count = std::min(total, maxEntities);
        for (int32_t i = 0; i < count; ++i)
            outEntities[i] = ids[static_cast<size_t>(i)];
        return total;
    }

    static int32_t Scene_GetAllEntities(uint64_t* outEntities, const int32_t maxEntities)
    {
        KBR_TRACY_FUNCTION();

        std::vector<UUID> ids;
        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
            scene->AppendEntityIDsWith<IDComponent>(ids);

        return CopyEntityIDsToBuffer(ids, outEntities, maxEntities);
    }

    static int32_t Scene_QueryEntities(const char* componentTypeName, uint64_t* outEntities,
                                       const int32_t maxEntities)
    {
        KBR_TRACY_FUNCTION();

        std::vector<UUID> ids;
        if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
        {
            if (!componentTypeName || componentTypeName[0] == '\0')
            {
                scene->AppendEntityIDsWith<IDComponent>(ids);
            }
            else
            {
                const auto it = s_EntityQueryFunctions.find(componentTypeName);
                if (it != s_EntityQueryFunctions.end())
                    it->second(*scene, ids);
                else
                    Log::CoreWarn("C# entity query: unknown component type '{}'", componentTypeName);
            }
        }

        return CopyEntityIDsToBuffer(ids, outEntities, maxEntities);
    }

    static int32_t Scene_QueryEntitiesByTag(const char* tag, uint64_t* outEntities,
                                            const int32_t maxEntities)
    {
        KBR_TRACY_FUNCTION();

        std::vector<UUID> ids;
        if (tag)
        {
            if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
                scene->AppendEntityIDsWithTag(tag, ids);
        }

        return CopyEntityIDsToBuffer(ids, outEntities, maxEntities);
    }

	static void TransformComponent_GetTranslation(const uint64_t entityID, glm::vec3* outTranslation)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		if (outTranslation)
		{
			const glm::vec3 translation = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TransformComponent>().Translation;
			*outTranslation = translation;
		}
	}

	static void TransformComponent_SetTranslation(const uint64_t entityID, const glm::vec3* translation)
	{
		KBR_TRACY_FUNCTION();

		if (translation)
		{
			const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
			const auto& ownedScene = scene.lock();
			if (!ownedScene)
			{
				Kerberos::Log::CoreError("Failed to set translation for entity ID: {}. Scene context is not valid.", entityID);
				return;
			}

			const Entity entity = ownedScene->GetEntityByUUID(UUID(entityID));
			glm::vec3& currentTranslation = entity.GetComponent<TransformComponent>().Translation;
			if (currentTranslation == *translation)
				return;

			currentTranslation = *translation;
			if (entity.HasComponent<RigidBody3DComponent>())
			{
                entity.GetComponent<RigidBody3DComponent>().NeedsTransformSync = true;
			}
			ownedScene->CalculateEntityTransform(entity);
		}
	}

	static void TransformComponent_GetRotation(const uint64_t entityID, glm::vec3* outRotation)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		if (outRotation)
		{
			const glm::vec3 rotation = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TransformComponent>().Rotation;
			*outRotation = rotation;
		}
	}

	static void TransformComponent_SetRotation(const uint64_t entityID, const glm::vec3* rotation)
	{
		KBR_TRACY_FUNCTION();

		if (rotation)
		{
			const WeakRef<Scene>& scene = ScriptEngine::GetSceneContext();
			const auto& ownedScene = scene.lock();
			if (!ownedScene)
			{
				Kerberos::Log::CoreError("Failed to set rotation for entity ID: {}. Scene context is not valid.", entityID);
				return;
			}

			const Entity entity = ownedScene->GetEntityByUUID(UUID(entityID));
			glm::vec3& currentRotation = entity.GetComponent<TransformComponent>().Rotation;
			if (currentRotation == *rotation)
				return;

			currentRotation = *rotation;
			if (entity.HasComponent<RigidBody3DComponent>())
				entity.GetComponent<RigidBody3DComponent>().NeedsTransformSync = true;
			ownedScene->CalculateEntityTransform(entity);
		}
	}

	static void TransformComponent_GetScale(const uint64_t entityID, glm::vec3* outScale)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		if (outScale)
		{
			const glm::vec3 scale = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TransformComponent>().Scale;
			*outScale = scale;
		}
	}

	static void TransformComponent_SetScale(const uint64_t entityID, const glm::vec3* scale)
	{
		KBR_TRACY_FUNCTION();

		if (scale)
		{
			const WeakRef<Scene>& scene = ScriptEngine::GetSceneContext();
			const auto& ownedScene = scene.lock();
			if (!ownedScene)
			{
				Kerberos::Log::CoreError("Failed to set scale for entity ID: {}. Scene context is not valid.", entityID);
				return;
			}

			const Entity entity = ownedScene->GetEntityByUUID(UUID(entityID));
			glm::vec3& currentScale = entity.GetComponent<TransformComponent>().Scale;
			if (currentScale == *scale)
				return;

			currentScale = *scale;

			/// Collider shapes are authored in local shape space and do not consume
			/// TransformComponent.Scale yet, so scaling does not need a body rebuild.
			ownedScene->CalculateEntityTransform(entity);
		}
	}

	static void StaticMeshComponent_GetMesh(const uint64_t entityID, uint64_t* outMesh)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Ref<Scene> currentScene = scene.lock();
		const Entity entity = currentScene->GetEntityByUUID(UUID(entityID));

		KBRAssert(entity.HasComponent<StaticMeshComponent>(), "Entity doesn't have a StaticMeshComponent.");

		const StaticMeshComponent& staticMeshComponent = entity.GetComponent<StaticMeshComponent>();
		*outMesh = staticMeshComponent.StaticMesh->GetHandle();
	}

	static void StaticMeshComponent_SetMesh(const uint64_t entityID, const uint64_t meshRef)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Ref<Scene> currentScene = scene.lock();
		const Entity entity = currentScene->GetEntityByUUID(UUID(entityID));

		KBRAssert(entity.HasComponent<StaticMeshComponent>(), "Entity doesn't have a StaticMeshComponent.");
		// TODO: when using asset handles for assets, simply set it, maybe check if correct

		StaticMeshComponent& staticMeshComponent = entity.GetComponent<StaticMeshComponent>();
		const Ref<Mesh> mesh = AssetManager::AsAsset<Mesh>(AssetHandle(meshRef));
		if (!mesh)
		{
			Kerberos::Log::CoreWarn("Failed to set static mesh for entity ID: {}, mesh asset ID: {}", entityID, meshRef);
		}
		staticMeshComponent.StaticMesh = mesh;
	}

	static void Rigidbody3DComponent_GetVelocity(const uint64_t entityID, glm::vec3* outVelocity)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		if (outVelocity)
		{
			const glm::vec3 velocity = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<RigidBody3DComponent>().Velocity;
			*outVelocity = velocity;
		}
	}

	static void Rigidbody3DComponent_SetVelocity(const uint64_t entityID, const glm::vec3* velocity)
	{
		KBR_TRACY_FUNCTION();

		if (velocity)
		{
			const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
			const Ref<Scene> currentScene = scene.lock();
			if (!currentScene)
			{
				Kerberos::Log::CoreError("Failed to set rigidbody velocity for entity ID: {}. Scene context is not valid.", entityID);
				return;
			}

			const Entity entity = currentScene->GetEntityByUUID(UUID(entityID));
			RigidBody3DComponent& rb = entity.GetComponent<RigidBody3DComponent>();
			glm::vec3& currentVelocity = rb.Velocity;
			currentVelocity = *velocity;

			if (rb.RuntimeBody)
			{
				const JPH::Body* body = static_cast<JPH::Body*>(rb.RuntimeBody);
				const uint32_t bodyIdValue = body->GetID().GetIndexAndSequenceNumber();
				currentScene->GetPhysicsSystem().SetLinearVelocity(bodyIdValue, *velocity);
			}
		}
	}

	static void Rigidbody3DComponent_ApplyImpulse(const uint64_t entityID, const glm::vec3* force)
	{
		KBR_TRACY_FUNCTION();

		if (force)
		{
			const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
			const Ref<Scene> currentScene = scene.lock();
			const Entity entity = currentScene->GetEntityByUUID(UUID(entityID));

			KBRAssert(entity.HasComponent<RigidBody3DComponent>(), "Entity doesn't have a Rigidbody3DComponent.");

			const RigidBody3DComponent& rb3d = entity.GetComponent<RigidBody3DComponent>();
			KBRAssert(rb3d.RuntimeBody != nullptr, "Rigidbody3DComponent doesn't have a runtime body.");

			const JPH::Body* body = static_cast<JPH::Body*>(rb3d.RuntimeBody);
			const JPH::BodyID& bodyId = body->GetID();
			const uint32_t bodyIdValue = bodyId.GetIndexAndSequenceNumber();

			const PhysicsSystem& physicsSystem = currentScene->GetPhysicsSystem();
			physicsSystem.AddImpulse(bodyIdValue, *force);
		}
	}

	static void Rigidbody3DComponent_ApplyImpulseAtPoint(const uint64_t entityID, const glm::vec3* force, const glm::vec3* inPoint)
	{
		KBR_TRACY_FUNCTION();

		if (force)
		{
			const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
			const Ref<Scene> currentScene = scene.lock();
			const Entity entity = currentScene->GetEntityByUUID(UUID(entityID));

			KBRAssert(entity.HasComponent<RigidBody3DComponent>(), "Entity doesn't have a Rigidbody3DComponent.");

			const RigidBody3DComponent& rb3D = entity.GetComponent<RigidBody3DComponent>();
			KBRAssert(rb3D.RuntimeBody != nullptr, "Rigidbody3DComponent doesn't have a runtime body.");

			const JPH::Body* body = static_cast<JPH::Body*>(rb3D.RuntimeBody);
			const JPH::BodyID& bodyId = body->GetID();
			const uint32_t bodyIdValue = bodyId.GetIndexAndSequenceNumber();

			const PhysicsSystem& physicsSystem = currentScene->GetPhysicsSystem();
			physicsSystem.AddImpulse(bodyIdValue, *force, *inPoint);
		}
	}

	// ====================================================================
	// Animation
	// ====================================================================

	static AnimatorComponent* GetAnimatorComponent(const uint64_t entityID)
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return nullptr;

		const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (!entity || !entity.HasComponent<AnimatorComponent>())
			return nullptr;

		return &entity.GetComponent<AnimatorComponent>();
	}

	static Ref<AnimationClip> ResolveAnimatorClip(const AnimatorComponent& animator, const int32_t clipIndex)
	{
		if (clipIndex < 0 || static_cast<size_t>(clipIndex) >= animator.AnimationClips.size())
			return nullptr;

		const size_t index = static_cast<size_t>(clipIndex);
		if (index < animator.LoadedClips.size() && animator.LoadedClips[index])
			return animator.LoadedClips[index];

		const AssetHandle handle = animator.AnimationClips[index];
		return handle.IsValid() ? AssetManager::AsAsset<AnimationClip>(handle) : nullptr;
	}

	static void ClearPendingCrossFade(AnimatorComponent& animator)
	{
		animator.PendingCrossFadeClip = -1;
		animator.PendingCrossFadeDuration = 0.0f;
		animator.PendingCrossFadeRestart = true;
	}

	static void AnimatorComponent_Play(const uint64_t entityID, const int32_t clipIndex)
	{
		KBR_TRACY_FUNCTION();

		AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
		{
			Log::CoreWarn("AnimatorComponent_Play: entity {} has no animator", entityID);
			return;
		}

		ClearPendingCrossFade(*animator);

		bool timeReset = false;

		if (clipIndex >= 0)
		{
			if (static_cast<size_t>(clipIndex) >= animator->AnimationClips.size())
			{
				Log::CoreWarn("AnimatorComponent_Play: clip index {} is out of range on entity {}",
				              clipIndex, entityID);
				return;
			}

			animator->ActiveClip = clipIndex;
			animator->CurrentTime = 0.0f;
			timeReset = true;
		}
		else if (animator->ActiveClip < 0 && !animator->AnimationClips.empty())
		{
			animator->ActiveClip = 0;
			animator->CurrentTime = 0.0f;
			timeReset = true;
		}

		if (timeReset)
			animator->PlaybackRevision++;

		animator->IsPlaying = true;
	}

	static void AnimatorComponent_PlayByName(const uint64_t entityID, const char* clipName)
	{
		KBR_TRACY_FUNCTION();

		if (!clipName)
			return;

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
		{
			Log::CoreWarn("AnimatorComponent_PlayByName: entity {} has no animator", entityID);
			return;
		}

		for (size_t clipIndex = 0; clipIndex < animator->AnimationClips.size(); ++clipIndex)
		{
			const Ref<AnimationClip> clip = ResolveAnimatorClip(*animator, static_cast<int32_t>(clipIndex));
			if (clip && clip->GetName() == clipName)
			{
				AnimatorComponent_Play(entityID, static_cast<int32_t>(clipIndex));
				return;
			}
		}

		Log::CoreWarn("AnimatorComponent_PlayByName: clip '{}' was not found on entity {}", clipName, entityID);
	}

	static void AnimatorComponent_Stop(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		if (AnimatorComponent* animator = GetAnimatorComponent(entityID))
		{
			ClearPendingCrossFade(*animator);
			animator->IsPlaying = false;
			animator->CurrentTime = 0.0f;
            animator->PlaybackRevision++;
		}
	}

	static void AnimatorComponent_Pause(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		if (AnimatorComponent* animator = GetAnimatorComponent(entityID))
			animator->IsPlaying = false;
	}

	static float AnimatorComponent_GetTime(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator ? animator->CurrentTime : 0.0f;
	}

	static void AnimatorComponent_SetTime(const uint64_t entityID, const float time)
	{
        KBR_TRACY_FUNCTION();

		AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator || !std::isfinite(time))
			return;

		animator->CurrentTime = std::max(0.0f, time);

		if (const Ref<AnimationClip> clip = ResolveAnimatorClip(*animator, animator->ActiveClip);
			clip && clip->GetDuration() > 0.0f)
		{
			animator->CurrentTime = std::min(animator->CurrentTime, clip->GetDuration());
		}

		animator->PlaybackRevision++;
	}

	static float AnimatorComponent_GetSpeed(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator ? animator->PlaybackSpeed : 1.0f;
	}

	static void AnimatorComponent_SetSpeed(const uint64_t entityID, const float speed)
	{
        KBR_TRACY_FUNCTION();

		AnimatorComponent* animator = GetAnimatorComponent(entityID);
        if (animator && std::isfinite(speed))
			animator->PlaybackSpeed = speed;
	}

	static uint8_t AnimatorComponent_IsPlaying(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator && animator->IsPlaying ? 1 : 0;
	}

	static void AnimatorComponent_SetPlaying(const uint64_t entityID, const uint8_t playing)
	{
        KBR_TRACY_FUNCTION();

		if (AnimatorComponent* animator = GetAnimatorComponent(entityID))
			animator->IsPlaying = playing != 0;
	}

	static uint8_t AnimatorComponent_IsLooping(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator && animator->IsLooping ? 1 : 0;
	}

	static void AnimatorComponent_SetLooping(const uint64_t entityID, const uint8_t looping)
	{
        KBR_TRACY_FUNCTION();

		if (AnimatorComponent* animator = GetAnimatorComponent(entityID))
			animator->IsLooping = looping != 0;
	}

	static uint8_t AnimatorComponent_GetPlayOnStart(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator && animator->PlayOnStart ? 1 : 0;
	}

	static void AnimatorComponent_SetPlayOnStart(const uint64_t entityID, const uint8_t playOnStart)
	{
        KBR_TRACY_FUNCTION();

		if (AnimatorComponent* animator = GetAnimatorComponent(entityID))
			animator->PlayOnStart = playOnStart != 0;
	}

	static int32_t AnimatorComponent_GetActiveClip(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator ? animator->ActiveClip : -1;
	}

	static void AnimatorComponent_SetActiveClip(const uint64_t entityID, const int32_t clipIndex)
	{
        KBR_TRACY_FUNCTION();

		AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
			return;

		if (clipIndex < -1 || static_cast<size_t>(clipIndex) >= animator->AnimationClips.size())
		{
			Log::CoreWarn("AnimatorComponent_SetActiveClip: clip index {} is out of range on entity {}",
			              clipIndex, entityID);
			return;
		}

		ClearPendingCrossFade(*animator);
		animator->ActiveClip = clipIndex;
		animator->CurrentTime = 0.0f;
        animator->PlaybackRevision++;
	}

	static void AnimatorComponent_CrossFade(const uint64_t entityID, const int32_t clipIndex,
	                                         const float duration, const uint8_t restart)
	{
		KBR_TRACY_FUNCTION();

		AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
		{
			Log::CoreWarn("AnimatorComponent_CrossFade: entity {} has no animator", entityID);
			return;
		}

		if (clipIndex < 0 || static_cast<size_t>(clipIndex) >= animator->AnimationClips.size())
		{
			Log::CoreWarn("AnimatorComponent_CrossFade: clip index {} is out of range on entity {}",
			              clipIndex, entityID);
			return;
		}

		animator->PendingCrossFadeClip = clipIndex;
		animator->PendingCrossFadeDuration =
			std::isfinite(duration) ? std::max(0.0f, duration) : 0.0f;
		animator->PendingCrossFadeRestart = restart != 0;

		// Keep the authored playback state in sync with the request. The runtime consumes the
		// pending fields on the next clock advance or pose evaluation.
		animator->ActiveClip = clipIndex;
		if (restart != 0)
			animator->CurrentTime = 0.0f;
		animator->IsPlaying = true;
		animator->PlaybackRevision++;
	}

	static void AnimatorComponent_CrossFadeByName(const uint64_t entityID, const char* clipName,
	                                               const float duration, const uint8_t restart)
	{
		KBR_TRACY_FUNCTION();

		if (!clipName)
			return;

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
		{
			Log::CoreWarn("AnimatorComponent_CrossFadeByName: entity {} has no animator", entityID);
			return;
		}

		for (size_t clipIndex = 0; clipIndex < animator->AnimationClips.size(); ++clipIndex)
		{
			const Ref<AnimationClip> clip = ResolveAnimatorClip(*animator, static_cast<int32_t>(clipIndex));
			if (clip && clip->GetName() == clipName)
			{
				AnimatorComponent_CrossFade(entityID, static_cast<int32_t>(clipIndex), duration, restart);
				return;
			}
		}

		Log::CoreWarn("AnimatorComponent_CrossFadeByName: clip '{}' was not found on entity {}",
		              clipName, entityID);
	}

	static int32_t AnimatorComponent_GetClipCount(const uint64_t entityID)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		return animator ? static_cast<int32_t>(animator->AnimationClips.size()) : 0;
	}

	static float AnimatorComponent_GetClipDuration(const uint64_t entityID, const int32_t clipIndex)
	{
        KBR_TRACY_FUNCTION();

		const AnimatorComponent* animator = GetAnimatorComponent(entityID);
		if (!animator)
			return 0.0f;

		const Ref<AnimationClip> clip = ResolveAnimatorClip(*animator, clipIndex);
		return clip ? clip->GetDuration() : 0.0f;
	}

	static void Socket_Attach(const uint64_t entityID, const uint64_t skeletonEntityID, const char* jointName,
	                          const glm::vec3* localTranslation, const glm::vec3* localRotation,
	                          const glm::vec3* localScale)
	{
		KBR_TRACY_FUNCTION();

		if (!jointName || jointName[0] == '\0')
		{
			Log::CoreWarn("Socket_Attach: entity {} was given an empty joint name", entityID);
			return;
		}

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return;

		Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		const Entity skeletonEntity = scene->TryGetEntityByUUID(UUID(skeletonEntityID));
		if (!entity || !skeletonEntity || !skeletonEntity.HasComponent<SkeletonComponent>())
		{
			Log::CoreWarn("Socket_Attach: entity {} or skeleton entity {} is invalid", entityID, skeletonEntityID);
			return;
		}

		const SkeletonComponent& skeletonComponent = skeletonEntity.GetComponent<SkeletonComponent>();
		if (skeletonComponent.Skeleton && skeletonComponent.Skeleton->GetJointIndex(jointName) < 0)
		{
			Log::CoreWarn("Socket_Attach: skeleton entity {} has no joint named '{}'", skeletonEntityID, jointName);
			return;
		}

		SocketComponent& socket = entity.HasComponent<SocketComponent>()
			? entity.GetComponent<SocketComponent>()
			: entity.AddComponent<SocketComponent>();

		socket.SkeletonEntity = UUID(skeletonEntityID);
		socket.JointName = jointName;
		socket.LocalTranslation = localTranslation ? *localTranslation : glm::vec3(0.0f);
		socket.LocalRotation = localRotation ? *localRotation : glm::vec3(0.0f);
		socket.LocalScale = localScale ? *localScale : glm::vec3(1.0f);
	}

	static void Socket_Detach(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return;

		Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (entity && entity.HasComponent<SocketComponent>())
		{
			entity.RemoveComponent<SocketComponent>();

			// Restore the authored hierarchy transform instead of leaving the last socket world
			// transform until the next frame's transform pass.
			scene->CalculateEntityTransform(entity);
		}
	}

	static RagdollComponent* GetRagdollComponent(const uint64_t entityID)
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return nullptr;

		const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (!entity || !entity.HasComponent<RagdollComponent>())
			return nullptr;

		return &entity.GetComponent<RagdollComponent>();
	}

	static RagdollSystem* GetRagdollSystem()
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		return scene ? &scene->GetRagdollSystem() : nullptr;
	}

	static void RagdollComponent_EnableRagdoll(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();
		if (RagdollSystem* ragdoll = GetRagdollSystem())
			ragdoll->EnableRagdoll(UUID(entityID));
	}

	static void RagdollComponent_DisableRagdoll(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();
		if (RagdollSystem* ragdoll = GetRagdollSystem())
			ragdoll->DisableRagdoll(UUID(entityID));
	}

	static uint8_t RagdollComponent_IsRagdoll(const uint64_t entityID)
	{
		const RagdollSystem* ragdoll = GetRagdollSystem();
		return ragdoll && ragdoll->IsRagdoll(UUID(entityID)) ? 1 : 0;
	}

	static int32_t RagdollComponent_GetState(const uint64_t entityID)
	{
		const RagdollSystem* ragdoll = GetRagdollSystem();
		return ragdoll ? static_cast<int32_t>(ragdoll->GetState(UUID(entityID))) : 0;
	}

	static float RagdollComponent_GetWeight(const uint64_t entityID)
	{
		const RagdollSystem* ragdoll = GetRagdollSystem();
		return ragdoll ? ragdoll->GetBlendWeight(UUID(entityID)) : 0.0f;
	}

	static float RagdollComponent_GetBlendDuration(const uint64_t entityID)
	{
		const RagdollComponent* ragdoll = GetRagdollComponent(entityID);
		return ragdoll ? ragdoll->BlendDuration : 0.0f;
	}

	static void RagdollComponent_SetBlendDuration(const uint64_t entityID, const float duration)
	{
		RagdollComponent* ragdoll = GetRagdollComponent(entityID);
		if (ragdoll && std::isfinite(duration))
			ragdoll->BlendDuration = std::max(0.0f, duration);
	}

	static uint8_t RagdollComponent_GetStartInRagdoll(const uint64_t entityID)
	{
		const RagdollComponent* ragdoll = GetRagdollComponent(entityID);
		return ragdoll && ragdoll->StartInRagdoll ? 1 : 0;
	}

	static void RagdollComponent_SetStartInRagdoll(const uint64_t entityID, const uint8_t startInRagdoll)
	{
        if (RagdollComponent* ragdoll = GetRagdollComponent(entityID))
			ragdoll->StartInRagdoll = startInRagdoll != 0;
	}

	static float RagdollComponent_GetJointRadiusScale(const uint64_t entityID)
	{
		const RagdollComponent* ragdoll = GetRagdollComponent(entityID);
		return ragdoll ? ragdoll->JointRadiusScale : 1.0f;
	}

	static void RagdollComponent_SetJointRadiusScale(const uint64_t entityID, const float scale)
	{
		RagdollComponent* ragdoll = GetRagdollComponent(entityID);
		if (ragdoll && std::isfinite(scale))
			ragdoll->JointRadiusScale = std::max(0.01f, scale);
	}

	template<typename T>
	static T* GetPhysicsComponent(const uint64_t entityID)
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return nullptr;

		const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (!entity || !entity.HasComponent<T>())
			return nullptr;

		return &entity.GetComponent<T>();
	}

	static void MarkPhysicsBodyDirty(const uint64_t entityID)
	{
		if (RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID))
			rigidBody->IsDirty = true;
	}

	static void Rigidbody3DComponent_SetBodyType(const uint64_t entityID, const int32_t bodyType)
	{
		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody || bodyType < 0 ||
			bodyType > static_cast<int32_t>(RigidBody3DComponent::BodyType::Kinematic))
		{
			return;
		}

		rigidBody->Type = static_cast<RigidBody3DComponent::BodyType>(bodyType);
		rigidBody->IsDirty = true;
	}

	static int32_t Rigidbody3DComponent_GetBodyType(const uint64_t entityID)
	{
		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		return rigidBody ? static_cast<int32_t>(rigidBody->Type) : 0;
	}

	static void Rigidbody3DComponent_SetMass(const uint64_t entityID, const float mass)
	{
		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody || !std::isfinite(mass) || mass <= 0.0f)
			return;

		rigidBody->Mass = mass;
		rigidBody->IsDirty = true;
	}

	static float Rigidbody3DComponent_GetMass(const uint64_t entityID)
	{
		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		return rigidBody ? rigidBody->Mass : 0.0f;
	}

	static void Rigidbody3DComponent_SetAngularVelocity(const uint64_t entityID, const glm::vec3* velocity)
	{
		if (!velocity)
			return;

		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody)
			return;

		rigidBody->AngularVelocity = *velocity;

		if (rigidBody->RuntimeBody)
		{
			if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
			{
				const JPH::Body* body = static_cast<JPH::Body*>(rigidBody->RuntimeBody);
				scene->GetPhysicsSystem().SetAngularVelocity(body->GetID().GetIndexAndSequenceNumber(), *velocity);
			}
		}
	}

	static void Rigidbody3DComponent_GetAngularVelocity(const uint64_t entityID, glm::vec3* outVelocity)
	{
		if (!outVelocity)
			return;

		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		*outVelocity = rigidBody ? rigidBody->AngularVelocity : glm::vec3(0.0f);
	}

	static void Rigidbody3DComponent_SetUseGravity(const uint64_t entityID, const uint8_t useGravity)
	{
		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody)
			return;

		rigidBody->UseGravity = useGravity != 0;
		rigidBody->IsDirty = true;
	}

	static uint8_t Rigidbody3DComponent_GetUseGravity(const uint64_t entityID)
	{
		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		return rigidBody && rigidBody->UseGravity ? 1 : 0;
	}

	static void Rigidbody3DComponent_SetFriction(const uint64_t entityID, const float friction)
	{
		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody || !std::isfinite(friction))
			return;

		rigidBody->Friction = std::clamp(friction, 0.0f, 1.0f);
		rigidBody->IsDirty = true;
	}

	static float Rigidbody3DComponent_GetFriction(const uint64_t entityID)
	{
		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		return rigidBody ? rigidBody->Friction : 0.0f;
	}

	static void Rigidbody3DComponent_SetRestitution(const uint64_t entityID, const float restitution)
	{
		RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		if (!rigidBody || !std::isfinite(restitution))
			return;

		rigidBody->Restitution = std::clamp(restitution, 0.0f, 1.0f);
		rigidBody->IsDirty = true;
	}

	static float Rigidbody3DComponent_GetRestitution(const uint64_t entityID)
	{
		const RigidBody3DComponent* rigidBody = GetPhysicsComponent<RigidBody3DComponent>(entityID);
		return rigidBody ? rigidBody->Restitution : 0.0f;
	}

	static void BoxCollider3DComponent_SetSize(const uint64_t entityID, const glm::vec3* size)
	{
		if (BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID))
		{
			collider->Size = *size;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static void BoxCollider3DComponent_GetSize(const uint64_t entityID, glm::vec3* outSize)
	{
		if (!outSize) return;
		const BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID);
		*outSize = collider ? collider->Size : glm::vec3(1.0f);
	}

	static void BoxCollider3DComponent_SetOffset(const uint64_t entityID, const glm::vec3* offset)
	{
		if (BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID))
		{
			collider->Offset = *offset;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static void BoxCollider3DComponent_GetOffset(const uint64_t entityID, glm::vec3* outOffset)
	{
		if (!outOffset) return;
		const BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID);
		*outOffset = collider ? collider->Offset : glm::vec3(0.0f);
	}

	static void BoxCollider3DComponent_SetIsTrigger(const uint64_t entityID, const uint8_t isTrigger)
	{
		if (BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID))
		{
			collider->IsTrigger = isTrigger != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t BoxCollider3DComponent_GetIsTrigger(const uint64_t entityID)
	{
		const BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID);
		return collider && collider->IsTrigger ? 1 : 0;
	}

	static void BoxCollider3DComponent_SetEnabled(const uint64_t entityID, const uint8_t enabled)
	{
		if (BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID))
		{
			collider->Enabled = enabled != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t BoxCollider3DComponent_GetEnabled(const uint64_t entityID)
	{
		const BoxCollider3DComponent* collider = GetPhysicsComponent<BoxCollider3DComponent>(entityID);
		return collider && collider->Enabled ? 1 : 0;
	}

	static void SphereCollider3DComponent_SetRadius(const uint64_t entityID, const float radius)
	{
		if (SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID))
		{
			collider->Radius = radius;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static float SphereCollider3DComponent_GetRadius(const uint64_t entityID)
	{
		const SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID);
		return collider ? collider->Radius : 0.0f;
	}

	static void SphereCollider3DComponent_SetOffset(const uint64_t entityID, const glm::vec3* offset)
	{
		if (SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID))
		{
			collider->Offset = *offset;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static void SphereCollider3DComponent_GetOffset(const uint64_t entityID, glm::vec3* outOffset)
	{
		if (!outOffset) return;
		const SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID);
		*outOffset = collider ? collider->Offset : glm::vec3(0.0f);
	}

	static void SphereCollider3DComponent_SetIsTrigger(const uint64_t entityID, const uint8_t isTrigger)
	{
		if (SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID))
		{
			collider->IsTrigger = isTrigger != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t SphereCollider3DComponent_GetIsTrigger(const uint64_t entityID)
	{
		const SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID);
		return collider && collider->IsTrigger ? 1 : 0;
	}

	static void SphereCollider3DComponent_SetEnabled(const uint64_t entityID, const uint8_t enabled)
	{
		if (SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID))
		{
			collider->Enabled = enabled != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t SphereCollider3DComponent_GetEnabled(const uint64_t entityID)
	{
		const SphereCollider3DComponent* collider = GetPhysicsComponent<SphereCollider3DComponent>(entityID);
		return collider && collider->Enabled ? 1 : 0;
	}

	static void CapsuleCollider3DComponent_SetRadius(const uint64_t entityID, const float radius)
	{
		if (CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID))
		{
			collider->Radius = radius;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static float CapsuleCollider3DComponent_GetRadius(const uint64_t entityID)
	{
		const CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID);
		return collider ? collider->Radius : 0.0f;
	}

	static void CapsuleCollider3DComponent_SetHeight(const uint64_t entityID, const float height)
	{
		if (CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID))
		{
			collider->Height = height;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static float CapsuleCollider3DComponent_GetHeight(const uint64_t entityID)
	{
		const CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID);
		return collider ? collider->Height : 0.0f;
	}

	static void CapsuleCollider3DComponent_SetOffset(const uint64_t entityID, const glm::vec3* offset)
	{
		if (CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID))
		{
			collider->Offset = *offset;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static void CapsuleCollider3DComponent_GetOffset(const uint64_t entityID, glm::vec3* outOffset)
	{
		if (!outOffset) return;
		const CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID);
		*outOffset = collider ? collider->Offset : glm::vec3(0.0f);
	}

	static void CapsuleCollider3DComponent_SetIsTrigger(const uint64_t entityID, const uint8_t isTrigger)
	{
		if (CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID))
		{
			collider->IsTrigger = isTrigger != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t CapsuleCollider3DComponent_GetIsTrigger(const uint64_t entityID)
	{
		const CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID);
		return collider && collider->IsTrigger ? 1 : 0;
	}

	static void CapsuleCollider3DComponent_SetEnabled(const uint64_t entityID, const uint8_t enabled)
	{
		if (CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID))
		{
			collider->Enabled = enabled != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t CapsuleCollider3DComponent_GetEnabled(const uint64_t entityID)
	{
		const CapsuleCollider3DComponent* collider = GetPhysicsComponent<CapsuleCollider3DComponent>(entityID);
		return collider && collider->Enabled ? 1 : 0;
	}

	static void MeshCollider3DComponent_SetMesh(const uint64_t entityID, const uint64_t meshHandle)
	{
		MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID);
		if (!collider)
			return;

		collider->Mesh = AssetManager::AsAsset<Mesh>(AssetHandle(meshHandle));
		MarkPhysicsBodyDirty(entityID);
	}

	static void MeshCollider3DComponent_GetMesh(const uint64_t entityID, uint64_t* outMesh)
	{
		if (!outMesh) return;
		const MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID);
		*outMesh = collider && collider->Mesh ? collider->Mesh->GetHandle() : AssetHandle::Invalid();
	}

	static void MeshCollider3DComponent_SetOffset(const uint64_t entityID, const glm::vec3* offset)
	{
		if (MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID))
		{
			collider->Offset = *offset;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static void MeshCollider3DComponent_GetOffset(const uint64_t entityID, glm::vec3* outOffset)
	{
		if (!outOffset) return;
		const MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID);
		*outOffset = collider ? collider->Offset : glm::vec3(0.0f);
	}

	static void MeshCollider3DComponent_SetIsTrigger(const uint64_t entityID, const uint8_t isTrigger)
	{
		if (MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID))
		{
			collider->IsTrigger = isTrigger != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t MeshCollider3DComponent_GetIsTrigger(const uint64_t entityID)
	{
		const MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID);
		return collider && collider->IsTrigger ? 1 : 0;
	}

	static void MeshCollider3DComponent_SetEnabled(const uint64_t entityID, const uint8_t enabled)
	{
		if (MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID))
		{
			collider->Enabled = enabled != 0;
			MarkPhysicsBodyDirty(entityID);
		}
	}

	static uint8_t MeshCollider3DComponent_GetEnabled(const uint64_t entityID)
	{
		const MeshCollider3DComponent* collider = GetPhysicsComponent<MeshCollider3DComponent>(entityID);
		return collider && collider->Enabled ? 1 : 0;
	}

	static const char* TextComponent_GetText(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Entity entity = scene.lock()->GetEntityByUUID(UUID(entityID));
		const TextComponent& textComponent = entity.GetComponent<TextComponent>();
		s_StringReturnBuffer = textComponent.Text;
		return s_StringReturnBuffer.c_str();
	}

	static void TextComponent_SetText(const uint64_t entityID, const char* text)
	{
		KBR_TRACY_FUNCTION();

		if (!text)
			return;

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Entity entity = scene.lock()->GetEntityByUUID(UUID(entityID));

		TextComponent& textComponent = entity.GetComponent<TextComponent>();
		textComponent.Text = std::string(text);
	}

	static void TextComponent_GetColor(const uint64_t entityID, glm::vec4* outColor)
	{
		KBR_TRACY_FUNCTION();

		if (!outColor)
			return;

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const glm::vec4 color = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TextComponent>().Color;
		*outColor = color;
	}

	static void TextComponent_SetColor(const uint64_t entityID, const glm::vec4* color)
	{
		KBR_TRACY_FUNCTION();

		if (!color)
			return;

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		glm::vec4& currentColor = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TextComponent>().Color;
		currentColor = *color;
	}

	static float TextComponent_GetFontSize(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const float fontSize = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TextComponent>().FontSize;
		return fontSize;
	}

	static void TextComponent_SetFontSize(const uint64_t entityID, const float fontSize)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		float& currentFontSize = scene.lock()->GetEntityByUUID(UUID(entityID)).GetComponent<TextComponent>().FontSize;
		currentFontSize = fontSize;
	}

	static const char* TextComponent_GetFontPath(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Entity entity = scene.lock()->GetEntityByUUID(UUID(entityID));

		const TextComponent& textComponent = entity.GetComponent<TextComponent>();
		s_StringReturnBuffer = textComponent.Font->GetFilepath().string();
		return s_StringReturnBuffer.c_str();
	}

	static void TextComponent_SetFontPath([[maybe_unused]] const uint64_t entityID, const char* fontPath)
	{
		KBR_TRACY_FUNCTION();

		if (!fontPath)
			return;

		throw std::runtime_error("TextComponent_SetFontPath is not implemented yet");
	}

	static bool ResolveScriptAudioEntity(const uint64_t entityID, Ref<Scene>& outScene, Entity& outEntity)
	{
		outScene = ScriptEngine::GetSceneContext().lock();
		if (!outScene)
			return false;

		outEntity = outScene->TryGetEntityByUUID(UUID(entityID));
		return static_cast<bool>(outEntity) && outScene->IsEntityValid(outEntity);
	}

	static void AudioSource2DComponent_Play(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		scene->GetAudioSystem().Play2D(static_cast<entt::entity>(entity));
	}

	static void AudioSource2DComponent_Stop(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		scene->GetAudioSystem().Stop2D(static_cast<entt::entity>(entity));
	}

	static float AudioSource2DComponent_GetVolume(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return 0.0f;

		return entity.GetComponent<AudioSource2DComponent>().Volume;
	}

	static void AudioSource2DComponent_SetVolume(const uint64_t entityID, const float volume)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		entity.GetComponent<AudioSource2DComponent>().Volume = volume;
	}

	static void AudioSource2DComponent_SetLooping(const uint64_t entityID, const uint8_t loop)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		entity.GetComponent<AudioSource2DComponent>().Loop = loop != 0;
	}

	static uint8_t AudioSource2DComponent_IsLooping(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return 0;

		return entity.GetComponent<AudioSource2DComponent>().Loop ? 1 : 0;
	}

	static uint8_t AudioSource2DComponent_IsPlaying(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return 0;

		return scene->GetAudioSystem().IsPlaying2D(static_cast<entt::entity>(entity)) ? 1 : 0;
	}

	static void AudioSource2DComponent_SetPitch(const uint64_t entityID, const float pitch)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		entity.GetComponent<AudioSource2DComponent>().Pitch = pitch;
	}

	static float AudioSource2DComponent_GetPitch(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return 1.0f;

		return entity.GetComponent<AudioSource2DComponent>().Pitch;
	}

	static void AudioSource2DComponent_SetPlayOnStart(const uint64_t entityID, const uint8_t playOnStart)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return;

		entity.GetComponent<AudioSource2DComponent>().PlayOnStart = playOnStart != 0;
	}

	static uint8_t AudioSource2DComponent_GetPlayOnStart(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource2DComponent>())
			return 0;

		return entity.GetComponent<AudioSource2DComponent>().PlayOnStart ? 1 : 0;
	}

	static void AudioSource3DComponent_Play(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		scene->GetAudioSystem().Play3D(static_cast<entt::entity>(entity));
	}

	static void AudioSource3DComponent_Stop(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		scene->GetAudioSystem().Stop3D(static_cast<entt::entity>(entity));
	}

	static float AudioSource3DComponent_GetVolume(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 0.0f;

		return entity.GetComponent<AudioSource3DComponent>().Volume;
	}

	static void AudioSource3DComponent_SetVolume(const uint64_t entityID, const float volume)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().Volume = volume;
	}

	static void AudioSource3DComponent_SetLooping(const uint64_t entityID, const uint8_t loop)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().Loop = loop != 0;
	}

	static uint8_t AudioSource3DComponent_IsLooping(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 0;

		return entity.GetComponent<AudioSource3DComponent>().Loop ? 1 : 0;
	}

	static uint8_t AudioSource3DComponent_IsPlaying(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 0;

		return scene->GetAudioSystem().IsPlaying3D(static_cast<entt::entity>(entity)) ? 1 : 0;
	}

	static void AudioSource3DComponent_SetPitch(const uint64_t entityID, const float pitch)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().Pitch = pitch;
	}

	static float AudioSource3DComponent_GetPitch(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 1.0f;

		return entity.GetComponent<AudioSource3DComponent>().Pitch;
	}

	static void AudioSource3DComponent_SetPlayOnStart(const uint64_t entityID, const uint8_t playOnStart)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().PlayOnStart = playOnStart != 0;
	}

	static uint8_t AudioSource3DComponent_GetPlayOnStart(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 0;

		return entity.GetComponent<AudioSource3DComponent>().PlayOnStart ? 1 : 0;
	}

	static void AudioSource3DComponent_SetMinDistance(const uint64_t entityID, const float minDistance)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().MinDistance = minDistance;
	}

	static float AudioSource3DComponent_GetMinDistance(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 1.0f;

		return entity.GetComponent<AudioSource3DComponent>().MinDistance;
	}

	static void AudioSource3DComponent_SetMaxDistance(const uint64_t entityID, const float maxDistance)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return;

		entity.GetComponent<AudioSource3DComponent>().MaxDistance = maxDistance;
	}

	static float AudioSource3DComponent_GetMaxDistance(const uint64_t entityID)
	{
		KBR_TRACY_FUNCTION();

		Ref<Scene> scene;
		Entity entity;
		if (!ResolveScriptAudioEntity(entityID, scene, entity) || !entity.HasComponent<AudioSource3DComponent>())
			return 50.0f;

		return entity.GetComponent<AudioSource3DComponent>().MaxDistance;
	}

	static uint8_t Physics_Raycast(const glm::vec3* origin, const glm::vec3* direction, const float maxDistance, glm::vec3* outHitPoint, glm::vec3* outHitNormal, uint64_t* outEntityID)
	{
		KBR_TRACY_FUNCTION();

		if (!origin || !direction || !outHitPoint || !outHitNormal)
			return 0;

		const std::weak_ptr<Scene>& scene = ScriptEngine::GetSceneContext();
		const Ref<Scene> currentScene = scene.lock();

		RaycastHit hitInfo;
		if (currentScene->GetPhysicsSystem().Raycast(*origin, *direction, maxDistance, hitInfo))
		{
			*outHitPoint = hitInfo.Point;
			*outHitNormal = hitInfo.Normal;
			*outEntityID = hitInfo.EntityID;
			return 1;
		}
		return 0;
	}

	static int32_t WriteOverlapEntities(const std::vector<OverlapHit>& hits,
	                                    uint64_t* outEntities,
	                                    const int32_t maxEntities,
	                                    const uint64_t ignoreEntityID)
	{
		if (!outEntities || maxEntities <= 0)
			return 0;

		int32_t count = 0;
		for (const OverlapHit& hit : hits)
		{
			if (!hit.EntityID.IsValid())
				continue;
			if (ignoreEntityID != 0 && static_cast<uint64_t>(hit.EntityID) == ignoreEntityID)
				continue;
			if (count >= maxEntities)
				break;

			outEntities[count++] = static_cast<uint64_t>(hit.EntityID);
		}

		return count;
	}

	static int32_t Physics_OverlapBox(const glm::vec3* center,
	                                  const glm::vec3* halfExtents,
	                                  uint64_t* outEntities,
	                                  const int32_t maxEntities)
	{
		KBR_TRACY_FUNCTION();

		if (!center || !halfExtents)
			return 0;

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return 0;

		const std::vector<OverlapHit> hits = scene->GetPhysicsSystem().OverlapBox(
			*center, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), *halfExtents);
		return WriteOverlapEntities(hits, outEntities, maxEntities, 0);
	}

	static int32_t Physics_OverlapBoxForEntity(const uint64_t entityID,
	                                           const glm::vec3* localCenter,
	                                           const glm::vec3* localHalfExtents,
	                                           const uint64_t ignoreEntityID,
	                                           uint64_t* outEntities,
	                                           const int32_t maxEntities)
	{
		KBR_TRACY_FUNCTION();

		if (!localCenter || !localHalfExtents)
			return 0;

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return 0;

		const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (!entity || !entity.HasComponent<TransformComponent>())
			return 0;

		const glm::mat4& world = entity.GetComponent<TransformComponent>().WorldTransform;
		const glm::vec3 center = glm::vec3(world * glm::vec4(*localCenter, 1.0f));
		glm::quat rotation = glm::quat_cast(glm::mat3(world));
		const float rotationLength = glm::length(rotation);
		rotation = rotationLength > 1.0e-6f
			? rotation / rotationLength
			: glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		const glm::vec3 scale = {
			glm::length(glm::vec3(world[0])),
			glm::length(glm::vec3(world[1])),
			glm::length(glm::vec3(world[2])),
		};
		const glm::vec3 halfExtents = glm::abs(*localHalfExtents * scale);

		const std::vector<OverlapHit> hits =
			scene->GetPhysicsSystem().OverlapBox(center, rotation, halfExtents);
		return WriteOverlapEntities(hits, outEntities, maxEntities, ignoreEntityID);
	}

	static int32_t Physics_OverlapSphere(const glm::vec3* center,
	                                     const float radius,
	                                     uint64_t* outEntities,
	                                     const int32_t maxEntities)
	{
		KBR_TRACY_FUNCTION();

		if (!center)
			return 0;

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return 0;

		const std::vector<OverlapHit> hits = scene->GetPhysicsSystem().OverlapSphere(*center, radius);
		return WriteOverlapEntities(hits, outEntities, maxEntities, 0);
	}

	static int32_t Physics_OverlapSphereForEntity(const uint64_t entityID,
	                                              const glm::vec3* localCenter,
	                                              const float radius,
	                                              const uint64_t ignoreEntityID,
	                                              uint64_t* outEntities,
	                                              const int32_t maxEntities)
	{
		KBR_TRACY_FUNCTION();

		if (!localCenter)
			return 0;

		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		if (!scene)
			return 0;

		const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
		if (!entity || !entity.HasComponent<TransformComponent>())
			return 0;

		const glm::mat4& world = entity.GetComponent<TransformComponent>().WorldTransform;
		const glm::vec3 center = glm::vec3(world * glm::vec4(*localCenter, 1.0f));
		const glm::vec3 scale = {
			glm::length(glm::vec3(world[0])),
			glm::length(glm::vec3(world[1])),
			glm::length(glm::vec3(world[2])),
		};
		const float scaledRadius = radius * glm::max(scale.x, glm::max(scale.y, scale.z));

		const std::vector<OverlapHit> hits =
			scene->GetPhysicsSystem().OverlapSphere(center, scaledRadius);
		return WriteOverlapEntities(hits, outEntities, maxEntities, ignoreEntityID);
	}

	static uint8_t Input_IsKeyDown(const int key)
	{
		return Input::IsKeyDown(static_cast<KeyCode>(key)) ? 1 : 0;
	}

    static uint8_t Input_IsKeyPressed(const int key)
	{
	    return Input::IsKeyPressed(static_cast<KeyCode>(key)) ? 1 : 0;
	}

    static uint8_t Input_IsKeyReleased(const int key)
	{
	    return Input::IsKeyReleased(static_cast<KeyCode>(key)) ? 1 : 0;
	}

    static uint8_t Input_IsMouseButtonDown(const int button)
	{
	    return Input::IsMouseButtonDown(static_cast<MouseButtonCode>(button)) ? 1 : 0;
	}

    static uint8_t Input_IsMouseButtonPressed(const int button)
	{
	    return Input::IsMouseButtonPressed(static_cast<MouseButtonCode>(button)) ? 1 : 0;
	}

    static uint8_t Input_IsMouseButtonReleased(const int button)
	{
	    return Input::IsMouseButtonReleased(static_cast<MouseButtonCode>(button)) ? 1 : 0;
	}

    static void Input_GetMousePosition(glm::vec2* outPosition)
	{
	    if (outPosition)
	        *outPosition = Input::GetMousePosition();
	}

    static void Input_GetMouseDelta(glm::vec2* outDelta)
	{
	    if (outDelta)
	        *outDelta = Input::GetMouseDelta();
	}

    static void Input_GetMouseScrollDelta(glm::vec2* outDelta)
	{
	    if (outDelta)
	        *outDelta = Input::GetMouseScrollDelta();
	}

    static void Input_SetCursorLocked(const uint8_t locked)
	{
	    Input::SetCursorLocked(locked != 0);
	}

    static uint8_t Input_IsCursorLocked()
	{
	    return Input::IsCursorLocked() ? 1 : 0;
	}

	static void Game_SetPaused(const uint8_t paused)
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
			scene->SetGamePaused(paused != 0);
	}

	static uint8_t Game_IsPaused()
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
			return scene->IsGamePaused() ? 1 : 0;

		return 0;
	}

	static uint64_t Audio_PlaySound(const uint64_t soundHandle, const float volume, const float pitch)
	{
		KBR_TRACY_FUNCTION();

		if (soundHandle == 0)
			return InvalidAudioVoiceID;

		const AssetHandle handle(soundHandle);
		if (!AssetManager::IsAssetHandleValid(handle))
			return InvalidAudioVoiceID;

		try
		{
			const Ref<Sound> sound = AssetManager::GetAsset<Sound>(handle);
			if (!sound)
				return InvalidAudioVoiceID;

			if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
				return scene->GetAudioSystem().PlayOneShot2D(sound, volume, pitch);

			AudioManager* manager = Application::Get().GetAudioManager();
			if (!manager)
				return InvalidAudioVoiceID;

			AudioPlaySettings settings;
			settings.Spatialized = false;
			settings.Volume = glm::max(0.0f, volume);
			settings.Pitch = glm::max(0.01f, pitch);
			return manager->Play(sound, settings);
		}
		catch (const std::exception& e)
		{
			Log::CoreError("Failed to play sound {0}: {1}", handle, e.what());
		}
		return InvalidAudioVoiceID;
	}

	static uint64_t Audio_PlaySound3D(const uint64_t soundHandle, const float x, const float y, const float z,
	                                  const float volume, const float pitch)
	{
		KBR_TRACY_FUNCTION();

		if (soundHandle == 0)
			return InvalidAudioVoiceID;

		const AssetHandle handle(soundHandle);
		if (!AssetManager::IsAssetHandleValid(handle))
			return InvalidAudioVoiceID;

		try
		{
			const Ref<Sound> sound = AssetManager::GetAsset<Sound>(handle);
			if (!sound)
				return InvalidAudioVoiceID;

			const glm::vec3 position{ x, y, z };

			if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
				return scene->GetAudioSystem().PlayOneShot3D(sound, position, volume, pitch);

			AudioManager* manager = Application::Get().GetAudioManager();
			if (!manager)
				return InvalidAudioVoiceID;

			AudioPlaySettings settings;
			settings.Spatialized = true;
			settings.Volume = glm::max(0.0f, volume);
			settings.Pitch = glm::max(0.01f, pitch);
			settings.Position = position;
			return manager->Play(sound, settings);
		}
		catch (const std::exception& e)
		{
			Log::CoreError("Failed to play 3D sound {0}: {1}", handle, e.what());
		}
		return InvalidAudioVoiceID;
	}

	static void Audio_StopSound(const uint64_t voiceHandle)
	{
		KBR_TRACY_FUNCTION();

		if (voiceHandle == 0)
			return;

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			scene->GetAudioSystem().StopVoice(voiceHandle);
			return;
		}

		if (AudioManager* manager = Application::Get().GetAudioManager())
		{
			if (manager->IsVoiceValid(voiceHandle))
				manager->Stop(voiceHandle);
		}
	}

	static void ParticleEmitterComponent_SetActive(const uint64_t entityID, const uint8_t active)
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<ParticleEmitterComponent>())
				entity.GetComponent<ParticleEmitterComponent>().IsActive = active != 0;
		}
	}

	static uint8_t ParticleEmitterComponent_GetActive(const uint64_t entityID)
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<ParticleEmitterComponent>())
				return entity.GetComponent<ParticleEmitterComponent>().IsActive ? 1 : 0;
		}

		return 0;
	}

	static void ParticleEmitterComponent_SetSpawnRate(const uint64_t entityID, const float rate)
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<ParticleEmitterComponent>())
				entity.GetComponent<ParticleEmitterComponent>().SpawnRate = glm::max(rate, 0.0f);
		}
	}

	static float ParticleEmitterComponent_GetSpawnRate(const uint64_t entityID)
	{
		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<ParticleEmitterComponent>())
				return entity.GetComponent<ParticleEmitterComponent>().SpawnRate;
		}

		return 0.0f;
	}

	static void ParticleEmitterComponent_Burst(const uint64_t entityID, const int32_t count)
	{
		if (count <= 0)
			return;

		if (const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock())
		{
			const Entity entity = scene->TryGetEntityByUUID(UUID(entityID));
			if (entity && entity.HasComponent<ParticleEmitterComponent>())
			{
				ParticleEmitterComponent& emitter = entity.GetComponent<ParticleEmitterComponent>();
				emitter.BurstCount += static_cast<uint32_t>(std::min(count, 4096));
			}
		}
	}

	// ====================================================================
	// AI
	// ====================================================================

	static Entity ResolveAIEntity(const uint64_t entityID)
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		return scene ? scene->TryGetEntityByUUID(UUID(entityID)) : Entity{};
	}

	static AI::BlackboardKey AIBlackboardKey(const char* key)
	{
		return key ? AI::HashKey(key) : AI::BlackboardKey{ 0 };
	}

	static AIBlackboardComponent* TryGetAIBlackboard(const uint64_t entityID)
	{
		const Entity entity = ResolveAIEntity(entityID);
		return entity && entity.HasComponent<AIBlackboardComponent>()
			? &entity.GetComponent<AIBlackboardComponent>()
			: nullptr;
	}

	static AIStateMachineComponent* TryGetAIStateMachine(const uint64_t entityID)
	{
		const Entity entity = ResolveAIEntity(entityID);
		return entity && entity.HasComponent<AIStateMachineComponent>()
			? &entity.GetComponent<AIStateMachineComponent>()
			: nullptr;
	}

	static AIControllerComponent* TryGetAIController(const uint64_t entityID)
	{
		const Entity entity = ResolveAIEntity(entityID);
		return entity && entity.HasComponent<AIControllerComponent>()
			? &entity.GetComponent<AIControllerComponent>()
			: nullptr;
	}

	static AIPerceptionComponent* TryGetAIPerception(const uint64_t entityID)
	{
		const Entity entity = ResolveAIEntity(entityID);
		return entity && entity.HasComponent<AIPerceptionComponent>()
			? &entity.GetComponent<AIPerceptionComponent>()
			: nullptr;
	}

	static AITargetableComponent* TryGetAITargetable(const uint64_t entityID)
	{
		const Entity entity = ResolveAIEntity(entityID);
		return entity && entity.HasComponent<AITargetableComponent>()
			? &entity.GetComponent<AITargetableComponent>()
			: nullptr;
	}

	template <typename T>
	static T GetPerceptionField(const uint64_t entityID, T AIPerceptionComponent::*field, const T fallback)
	{
		const AIPerceptionComponent* perception = TryGetAIPerception(entityID);
		return perception ? perception->*field : fallback;
	}

	template <typename T>
	static void SetPerceptionField(const uint64_t entityID, T AIPerceptionComponent::*field, const T value)
	{
		if (AIPerceptionComponent* perception = TryGetAIPerception(entityID))
			perception->*field = value;
	}

	static uint8_t AI_RegisterStateTree(const char* name, const char* document)
	{
		if (!name || !document)
			return 0;

		std::string error;
		const bool registered = AI::AIStateTreeRegistry::RegisterFromDocument(
			name, document, AI::AIStateTreeOrigin::Script, &error);
		if (!registered)
			Log::CoreError("Failed to register C# AI state tree '{}': {}", name, error);

		return registered ? 1 : 0;
	}

	static uint8_t AI_UnregisterStateTree(const char* name)
	{
		return name && AI::AIStateTreeRegistry::Unregister(name) ? 1 : 0;
	}

	static uint8_t AI_StateTreeExists(const char* name)
	{
		return name && AI::AIStateTreeRegistry::Find(name) ? 1 : 0;
	}

	static uint8_t AIBlackboard_HasKey(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		return blackboard && blackboard->Has(AIBlackboardKey(key)) ? 1 : 0;
	}

	static void AIBlackboard_RemoveKey(const uint64_t entityID, const char* key)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Remove(AIBlackboardKey(key));
	}

	static void AIBlackboard_Clear(const uint64_t entityID)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Clear();
	}

	static float AIBlackboard_GetFloat(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const float* value = blackboard ? blackboard->Get<float>(AIBlackboardKey(key)) : nullptr;
		return value ? *value : 0.0f;
	}

	static void AIBlackboard_SetFloat(const uint64_t entityID, const char* key, const float value)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), value);
	}

	static std::int64_t AIBlackboard_GetInt(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const auto* value = blackboard ? blackboard->Get<std::int64_t>(AIBlackboardKey(key)) : nullptr;
		return value ? *value : 0;
	}

	static void AIBlackboard_SetInt(const uint64_t entityID, const char* key, const std::int64_t value)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), value);
	}

	static uint8_t AIBlackboard_GetBool(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const bool* value = blackboard ? blackboard->Get<bool>(AIBlackboardKey(key)) : nullptr;
		return value && *value ? 1 : 0;
	}

	static void AIBlackboard_SetBool(const uint64_t entityID, const char* key, const uint8_t value)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), value != 0);
	}

	static void AIBlackboard_GetVec3(const uint64_t entityID, const char* key, glm::vec3* out)
	{
		if (!out)
			return;

		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const glm::vec3* value = blackboard ? blackboard->Get<glm::vec3>(AIBlackboardKey(key)) : nullptr;
		*out = value ? *value : glm::vec3(0.0f);
	}

	static void AIBlackboard_SetVec3(const uint64_t entityID, const char* key, const glm::vec3* value)
	{
		if (!value)
			return;

		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), *value);
	}

	static uint64_t AIBlackboard_GetEntity(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const UUID* value = blackboard ? blackboard->Get<UUID>(AIBlackboardKey(key)) : nullptr;
		return value ? static_cast<uint64_t>(*value) : 0;
	}

	static void AIBlackboard_SetEntity(const uint64_t entityID, const char* key, const uint64_t value)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), UUID(value));
	}

	static const char* AIBlackboard_GetString(const uint64_t entityID, const char* key)
	{
		const AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID);
		const std::string* value = blackboard ? blackboard->Get<std::string>(AIBlackboardKey(key)) : nullptr;
		s_StringReturnBuffer = value ? *value : std::string();
		return s_StringReturnBuffer.c_str();
	}

	static void AIBlackboard_SetString(const uint64_t entityID, const char* key, const char* value)
	{
		if (AIBlackboardComponent* blackboard = TryGetAIBlackboard(entityID))
			blackboard->Set(AIBlackboardKey(key), std::string(value ? value : ""));
	}

	static const char* AIStateMachine_GetTreeName(const uint64_t entityID)
	{
		const AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		s_StringReturnBuffer = stateMachine ? stateMachine->TreeName : std::string();
		return s_StringReturnBuffer.c_str();
	}

	static void AIStateMachine_SetTreeName(const uint64_t entityID, const char* name)
	{
		AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		if (!stateMachine)
			return;

		stateMachine->TreeName = name ? name : "";
		stateMachine->Tree = AI::AIStateTreeRegistry::Find(stateMachine->TreeName);
		stateMachine->IsInitialized = false;
		stateMachine->ResolutionFailed = false;
		stateMachine->CurrentState = AI::InvalidState;
		stateMachine->PreviousState = AI::InvalidState;
		stateMachine->PendingState = AI::InvalidState;
		stateMachine->TimeInState = 0.0f;
		stateMachine->TaskInstances.clear();
	}

	static const char* AIStateMachine_GetCurrentState(const uint64_t entityID)
	{
		const AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		const AI::AIStateDefinition* definition =
			stateMachine && stateMachine->Tree ? stateMachine->Tree->FindState(stateMachine->CurrentState) : nullptr;
		s_StringReturnBuffer = definition ? definition->Name : std::string();
		return s_StringReturnBuffer.c_str();
	}

	static const char* AIStateMachine_GetPreviousState(const uint64_t entityID)
	{
		const AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		const AI::AIStateDefinition* definition =
			stateMachine && stateMachine->Tree ? stateMachine->Tree->FindState(stateMachine->PreviousState) : nullptr;
		s_StringReturnBuffer = definition ? definition->Name : std::string();
		return s_StringReturnBuffer.c_str();
	}

	static float AIStateMachine_GetTimeInState(const uint64_t entityID)
	{
		const AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		return stateMachine ? stateMachine->TimeInState : 0.0f;
	}

	static uint8_t AIStateMachine_RequestState(const uint64_t entityID, const char* stateName)
	{
		AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		if (!stateMachine || !stateMachine->Tree || !stateName)
			return 0;

		const AI::StateID state = AI::HashState(stateName);
		if (!stateMachine->Tree->HasState(state))
			return 0;

		stateMachine->PendingState = state;
		return 1;
	}

	static void AIStateMachine_ResetRuntime(const uint64_t entityID)
	{
		AIStateMachineComponent* stateMachine = TryGetAIStateMachine(entityID);
		if (!stateMachine)
			return;

		stateMachine->CurrentState = AI::InvalidState;
		stateMachine->PreviousState = AI::InvalidState;
		stateMachine->PendingState = AI::InvalidState;
		stateMachine->TimeInState = 0.0f;
		stateMachine->IsInitialized = false;
		stateMachine->TaskInstances.clear();
	}

	static void AIController_GetDesiredVelocity(const uint64_t entityID, glm::vec3* out)
	{
		if (!out)
			return;
		const AIControllerComponent* controller = TryGetAIController(entityID);
		*out = controller ? controller->DesiredVelocity : glm::vec3(0.0f);
	}

	static void AIController_SetDesiredVelocity(const uint64_t entityID, const glm::vec3* value)
	{
		AIControllerComponent* controller = TryGetAIController(entityID);
		if (controller && value)
			controller->DesiredVelocity = *value;
	}

	static void AIController_GetLookAtTarget(const uint64_t entityID, glm::vec3* out)
	{
		if (!out)
			return;
		const AIControllerComponent* controller = TryGetAIController(entityID);
		*out = controller ? controller->LookAtTarget : glm::vec3(0.0f);
	}

	static void AIController_SetLookAtTarget(const uint64_t entityID, const glm::vec3* value)
	{
		AIControllerComponent* controller = TryGetAIController(entityID);
		if (!controller || !value)
			return;
		controller->LookAtTarget = *value;
		controller->HasLookAt = true;
	}

	static uint8_t AIController_GetWantsToAttack(const uint64_t entityID)
	{
		const AIControllerComponent* controller = TryGetAIController(entityID);
		return controller && controller->WantsToAttack ? 1 : 0;
	}

	static void AIController_SetWantsToAttack(const uint64_t entityID, const uint8_t value)
	{
		if (AIControllerComponent* controller = TryGetAIController(entityID))
			controller->WantsToAttack = value != 0;
	}

	static uint8_t AIController_GetEnabled(const uint64_t entityID)
	{
		const AIControllerComponent* controller = TryGetAIController(entityID);
		return controller && controller->Enabled ? 1 : 0;
	}

	static void AIController_SetEnabled(const uint64_t entityID, const uint8_t value)
	{
		if (AIControllerComponent* controller = TryGetAIController(entityID))
			controller->Enabled = value != 0;
	}

	static float AIPerception_GetSightRadius(const uint64_t entityID)
	{
		return GetPerceptionField(entityID, &AIPerceptionComponent::SightRadius, 0.0f);
	}

	static void AIPerception_SetSightRadius(const uint64_t entityID, const float value)
	{
		SetPerceptionField(entityID, &AIPerceptionComponent::SightRadius, value);
	}

	static float AIPerception_GetLoseRadius(const uint64_t entityID)
	{
		return GetPerceptionField(entityID, &AIPerceptionComponent::LoseRadius, 0.0f);
	}

	static void AIPerception_SetLoseRadius(const uint64_t entityID, const float value)
	{
		SetPerceptionField(entityID, &AIPerceptionComponent::LoseRadius, value);
	}

	static float AIPerception_GetFieldOfView(const uint64_t entityID)
	{
		return GetPerceptionField(entityID, &AIPerceptionComponent::FieldOfViewDegrees, 0.0f);
	}

	static void AIPerception_SetFieldOfView(const uint64_t entityID, const float value)
	{
		SetPerceptionField(entityID, &AIPerceptionComponent::FieldOfViewDegrees, value);
	}

	static float AIPerception_GetEyeHeight(const uint64_t entityID)
	{
		return GetPerceptionField(entityID, &AIPerceptionComponent::EyeHeight, 0.0f);
	}

	static void AIPerception_SetEyeHeight(const uint64_t entityID, const float value)
	{
		SetPerceptionField(entityID, &AIPerceptionComponent::EyeHeight, value);
	}

	static float AIPerception_GetInterval(const uint64_t entityID)
	{
		return GetPerceptionField(entityID, &AIPerceptionComponent::PerceptionInterval, 0.0f);
	}

	static void AIPerception_SetInterval(const uint64_t entityID, const float value)
	{
		SetPerceptionField(entityID, &AIPerceptionComponent::PerceptionInterval, value);
	}

	static uint8_t AIPerception_GetRequireLineOfSight(const uint64_t entityID)
	{
		const AIPerceptionComponent* perception = TryGetAIPerception(entityID);
		return perception && perception->RequireLineOfSight ? 1 : 0;
	}

	static void AIPerception_SetRequireLineOfSight(const uint64_t entityID, const uint8_t value)
	{
		if (AIPerceptionComponent* perception = TryGetAIPerception(entityID))
			perception->RequireLineOfSight = value != 0;
	}

	static int32_t AIPerception_GetFactionId(const uint64_t entityID)
	{
		const AIPerceptionComponent* perception = TryGetAIPerception(entityID);
		return perception ? static_cast<int32_t>(perception->FactionId) : 0;
	}

	static void AIPerception_SetFactionId(const uint64_t entityID, const int32_t value)
	{
		if (AIPerceptionComponent* perception = TryGetAIPerception(entityID))
			perception->FactionId = static_cast<std::uint32_t>(value);
	}

	static int32_t AITargetable_GetFactionId(const uint64_t entityID)
	{
		const AITargetableComponent* targetable = TryGetAITargetable(entityID);
		return targetable ? static_cast<int32_t>(targetable->FactionId) : 0;
	}

	static void AITargetable_SetFactionId(const uint64_t entityID, const int32_t value)
	{
		if (AITargetableComponent* targetable = TryGetAITargetable(entityID))
			targetable->FactionId = static_cast<std::uint32_t>(value);
	}

	// ====================================================================
	// Game UI
	// ====================================================================

	static Entity ResolveUIEntity(const uint64_t entityID)
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		return scene ? scene->TryGetEntityByUUID(UUID(entityID)) : Entity{};
	}

	static UIElementComponent* TryGetUIElement(const uint64_t entityID)
	{
		const Entity entity = ResolveUIEntity(entityID);
		return entity && entity.HasComponent<UIElementComponent>()
			? &entity.GetComponent<UIElementComponent>()
			: nullptr;
	}

	static UICanvasComponent* TryGetUICanvas(const uint64_t entityID)
	{
		const Entity entity = ResolveUIEntity(entityID);
		return entity && entity.HasComponent<UICanvasComponent>()
			? &entity.GetComponent<UICanvasComponent>()
			: nullptr;
	}

	static uint8_t UI_IsInputCaptured()
	{
		const Ref<Scene> scene = ScriptEngine::GetSceneContext().lock();
		return scene && scene->IsUIInputCaptured() ? 1 : 0;
	}

	static void UIElement_SetText(const uint64_t entityID, const char* text)
	{
		if (UIElementComponent* element = TryGetUIElement(entityID))
			element->Text = text ? text : "";
	}

	static const char* UIElement_GetText(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		s_StringReturnBuffer = element ? element->Text : std::string{};
		return s_StringReturnBuffer.c_str();
	}

	static void UIElement_SetValue(const uint64_t entityID, const float value)
	{
		if (UIElementComponent* element = TryGetUIElement(entityID))
			element->Value = std::clamp(value, 0.0f, 1.0f);
	}

	static float UIElement_GetValue(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		return element ? element->Value : 0.0f;
	}

	static void UIElement_SetVisible(const uint64_t entityID, const uint8_t visible)
	{
		if (UIElementComponent* element = TryGetUIElement(entityID))
			element->Visible = visible != 0;
	}

	static uint8_t UIElement_GetVisible(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		return element && element->Visible ? 1 : 0;
	}

	static uint8_t UIElement_GetClicked(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		return element && element->Clicked ? 1 : 0;
	}

	static uint8_t UIElement_GetIsHovered(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		return element && element->IsHovered ? 1 : 0;
	}

	static void UIElement_SetIsOn(const uint64_t entityID, const uint8_t isOn)
	{
		if (UIElementComponent* element = TryGetUIElement(entityID))
			element->IsOn = isOn != 0;
	}

	static uint8_t UIElement_GetIsOn(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		return element && element->IsOn ? 1 : 0;
	}

	static const char* UIElement_GetInputText(const uint64_t entityID)
	{
		const UIElementComponent* element = TryGetUIElement(entityID);
		s_StringReturnBuffer = element ? element->InputBuffer : std::string{};
		return s_StringReturnBuffer.c_str();
	}

	static void UICanvas_SetVisible(const uint64_t entityID, const uint8_t visible)
	{
		if (UICanvasComponent* canvas = TryGetUICanvas(entityID))
			canvas->Visible = visible != 0;
	}

	static uint8_t UICanvas_GetVisible(const uint64_t entityID)
	{
		const UICanvasComponent* canvas = TryGetUICanvas(entityID);
		return canvas && canvas->Visible ? 1 : 0;
	}

	static void UICanvas_SetBlockSceneInput(const uint64_t entityID, const uint8_t block)
	{
		if (UICanvasComponent* canvas = TryGetUICanvas(entityID))
			canvas->BlockSceneInput = block != 0;
	}

	static uint8_t UICanvas_GetBlockSceneInput(const uint64_t entityID)
	{
		const UICanvasComponent* canvas = TryGetUICanvas(entityID);
		return canvas && canvas->BlockSceneInput ? 1 : 0;
	}

	// ====================================================================
	// Graphics settings facade
	// ====================================================================

	static uint8_t Graphics_IsRayTracingSupported() { return Renderer::IsRayTracingSupported() ? 1 : 0; }

	static uint8_t Graphics_GetRayQueryShadows() { return Renderer::GetUseRayQueryBasedShadows() ? 1 : 0; }
	static void Graphics_SetRayQueryShadows(const uint8_t value) { Renderer::GetUseRayQueryBasedShadows() = value != 0; }

	static uint8_t Graphics_GetRayQuerySoftShadows() { return Renderer::GetUseRayQueryBasedSoftShadows() ? 1 : 0; }
	static void Graphics_SetRayQuerySoftShadows(const uint8_t value) { Renderer::GetUseRayQueryBasedSoftShadows() = value != 0; }

	static uint8_t Graphics_GetRayQueryAmbientOcclusion() { return Renderer::GetUseRayQueryAmbientOcclusion() ? 1 : 0; }
	static void Graphics_SetRayQueryAmbientOcclusion(const uint8_t value) { Renderer::GetUseRayQueryAmbientOcclusion() = value != 0; }

	static uint8_t Graphics_GetGtao() { return Renderer::GetUseGTAO() ? 1 : 0; }
	static void Graphics_SetGtao(const uint8_t value) { Renderer::GetUseGTAO() = value != 0; }

	static uint8_t Graphics_GetPointShadows() { return Renderer::GetPointShadowsEnabled() ? 1 : 0; }
	static void Graphics_SetPointShadows(const uint8_t value) { Renderer::GetPointShadowsEnabled() = value != 0; }

	static uint8_t Graphics_GetPcf() { return Renderer::GetIsPCFEnabledForShadowMap() ? 1 : 0; }
	static void Graphics_SetPcf(const uint8_t value) { Renderer::GetIsPCFEnabledForShadowMap() = value != 0; }

	static float Graphics_GetExposureCompensation() { return Renderer::GetExposureCompensation(); }
	static void Graphics_SetExposureCompensation(const float value) { Renderer::GetExposureCompensation() = value; }

	static int32_t Graphics_GetAntiAliasing() { return static_cast<int32_t>(Renderer::GetAntiAliasingMode()); }
	static void Graphics_SetAntiAliasing(const int32_t value)
	{
		const auto mode = static_cast<AntiAliasingMode>(std::clamp<int32_t>(value, 0, 3));
		Renderer::GetAntiAliasingMode() = mode;
	}

	// ====================================================================
	// Component Registration
	// ====================================================================

	template<typename Component>
	static void RegisterComponent(const std::string& managedTypeName)
	{
		s_EntityHasComponentFunctions[managedTypeName] 
	        = [](const Entity entity) -> bool { return entity.HasComponent<Component>(); };
	    
	    s_EntityQueryFunctions[managedTypeName]
	        = [](Scene& scene, std::vector<UUID>& out) {
	            scene.AppendEntityIDsWith<Component>(out);
	        };
	}

	void ScriptInterface::RegisterFunctions()
	{
		KBR_TRACY_FUNCTION();

		/// Register component types for HasComponent checks
		RegisterComponent<TransformComponent>("Kerberos.Scene.TransformComponent");
		RegisterComponent<TagComponent>("Kerberos.Scene.TagComponent");
		RegisterComponent<StaticMeshComponent>("Kerberos.Scene.StaticMeshComponent");
		RegisterComponent<RigidBody3DComponent>("Kerberos.Scene.RigidBody3DComponent");
		RegisterComponent<BoxCollider3DComponent>("Kerberos.Scene.BoxCollider3DComponent");
		RegisterComponent<SphereCollider3DComponent>("Kerberos.Scene.SphereCollider3DComponent");
		RegisterComponent<CapsuleCollider3DComponent>("Kerberos.Scene.CapsuleCollider3DComponent");
		RegisterComponent<MeshCollider3DComponent>("Kerberos.Scene.MeshCollider3DComponent");
		RegisterComponent<TextComponent>("Kerberos.Scene.TextComponent");
		RegisterComponent<UICanvasComponent>("Kerberos.Scene.UICanvasComponent");
		RegisterComponent<UIElementComponent>("Kerberos.Scene.UIElementComponent");
		RegisterComponent<AudioSource2DComponent>("Kerberos.Scene.AudioSource2DComponent");
		RegisterComponent<AudioSource3DComponent>("Kerberos.Scene.AudioSource3DComponent");
		RegisterComponent<AudioListenerComponent>("Kerberos.Scene.AudioListenerComponent");
		RegisterComponent<AnimatorComponent>("Kerberos.Scene.AnimatorComponent");
		RegisterComponent<SocketComponent>("Kerberos.Scene.SocketComponent");
		RegisterComponent<RagdollComponent>("Kerberos.Scene.RagdollComponent");
		RegisterComponent<AIBlackboardComponent>("Kerberos.Scene.AIBlackboardComponent");
		RegisterComponent<AIStateMachineComponent>("Kerberos.Scene.AIStateMachineComponent");
		RegisterComponent<AIControllerComponent>("Kerberos.Scene.AIControllerComponent");
		RegisterComponent<AIPerceptionComponent>("Kerberos.Scene.AIPerceptionComponent");
		RegisterComponent<AITargetableComponent>("Kerberos.Scene.AITargetableComponent");
		RegisterComponent<PrefabInstanceComponent>("Kerberos.Scene.PrefabInstanceComponent");
		RegisterComponent<ParticleEmitterComponent>("Kerberos.Scene.ParticleEmitterComponent");

		/// Build the native callback table and pass it to the managed side
		static NativeCallbackTable callbackTable = {};

		callbackTable.NativeLog = reinterpret_cast<void*>(&NativeLog);
		callbackTable.Entity_HasComponent = reinterpret_cast<void*>(&Entity_HasComponent);
		callbackTable.Entity_AddComponent = reinterpret_cast<void*>(&Entity_AddComponent);
		callbackTable.Entity_FindEntityByName = reinterpret_cast<void*>(&Entity_FindEntityByName);
		callbackTable.Entity_Instantiate = reinterpret_cast<void*>(&Entity_Instantiate);
		callbackTable.Entity_InstantiatePrefab = reinterpret_cast<void*>(&Entity_InstantiatePrefab);
		callbackTable.Entity_GetParent = reinterpret_cast<void*>(&Entity_GetParent);
		callbackTable.Entity_GetChildren = reinterpret_cast<void*>(&Entity_GetChildren);
	    callbackTable.Entity_FindChildByName = reinterpret_cast<void*>(&Entity_FindChildByName);
	    callbackTable.Entity_GetName = reinterpret_cast<void*>(&Entity_GetName);
	    callbackTable.Entity_SetName = reinterpret_cast<void*>(&Entity_SetName);

		callbackTable.TransformComponent_GetTranslation = reinterpret_cast<void*>(&TransformComponent_GetTranslation);
		callbackTable.TransformComponent_SetTranslation = reinterpret_cast<void*>(&TransformComponent_SetTranslation);
		callbackTable.TransformComponent_GetRotation = reinterpret_cast<void*>(&TransformComponent_GetRotation);
		callbackTable.TransformComponent_SetRotation = reinterpret_cast<void*>(&TransformComponent_SetRotation);
		callbackTable.TransformComponent_GetScale = reinterpret_cast<void*>(&TransformComponent_GetScale);
		callbackTable.TransformComponent_SetScale = reinterpret_cast<void*>(&TransformComponent_SetScale);

		callbackTable.StaticMeshComponent_GetMesh = reinterpret_cast<void*>(&StaticMeshComponent_GetMesh);
		callbackTable.StaticMeshComponent_SetMesh = reinterpret_cast<void*>(&StaticMeshComponent_SetMesh);

		callbackTable.Rigidbody3DComponent_GetVelocity = reinterpret_cast<void*>(&Rigidbody3DComponent_GetVelocity);
		callbackTable.Rigidbody3DComponent_SetVelocity = reinterpret_cast<void*>(&Rigidbody3DComponent_SetVelocity);
		callbackTable.Rigidbody3DComponent_ApplyImpulse = reinterpret_cast<void*>(&Rigidbody3DComponent_ApplyImpulse);
		callbackTable.Rigidbody3DComponent_ApplyImpulseAtPoint = reinterpret_cast<void*>(&Rigidbody3DComponent_ApplyImpulseAtPoint);

		callbackTable.TextComponent_SetText = reinterpret_cast<void*>(&TextComponent_SetText);
		callbackTable.TextComponent_GetText = reinterpret_cast<void*>(&TextComponent_GetText);
		callbackTable.TextComponent_SetColor = reinterpret_cast<void*>(&TextComponent_SetColor);
		callbackTable.TextComponent_GetColor = reinterpret_cast<void*>(&TextComponent_GetColor);
		callbackTable.TextComponent_SetFontSize = reinterpret_cast<void*>(&TextComponent_SetFontSize);
		callbackTable.TextComponent_GetFontSize = reinterpret_cast<void*>(&TextComponent_GetFontSize);
		callbackTable.TextComponent_SetFontPath = reinterpret_cast<void*>(&TextComponent_SetFontPath);
		callbackTable.TextComponent_GetFontPath = reinterpret_cast<void*>(&TextComponent_GetFontPath);

		callbackTable.Input_IsKeyDown = reinterpret_cast<void*>(&Input_IsKeyDown);
	    callbackTable.Input_IsKeyPressed = reinterpret_cast<void*>(&Input_IsKeyPressed);
	    callbackTable.Input_IsKeyReleased = reinterpret_cast<void*>(&Input_IsKeyReleased);
		callbackTable.Input_IsMouseButtonDown = reinterpret_cast<void*>(&Input_IsMouseButtonDown);
	    callbackTable.Input_IsMouseButtonPressed = reinterpret_cast<void*>(&Input_IsMouseButtonPressed);
	    callbackTable.Input_IsMouseButtonReleased = reinterpret_cast<void*>(&Input_IsMouseButtonReleased);
	    callbackTable.Input_GetMousePosition = reinterpret_cast<void*>(&Input_GetMousePosition);
	    callbackTable.Input_GetMouseDelta = reinterpret_cast<void*>(&Input_GetMouseDelta);
	    callbackTable.Input_GetMouseScrollDelta = reinterpret_cast<void*>(&Input_GetMouseScrollDelta);
	    callbackTable.Input_SetCursorLocked = reinterpret_cast<void*>(&Input_SetCursorLocked);
	    callbackTable.Input_IsCursorLocked = reinterpret_cast<void*>(&Input_IsCursorLocked);

		callbackTable.AudioSource2DComponent_Play = reinterpret_cast<void*>(&AudioSource2DComponent_Play);
		callbackTable.AudioSource2DComponent_Stop = reinterpret_cast<void*>(&AudioSource2DComponent_Stop);
		callbackTable.AudioSource2DComponent_SetVolume = reinterpret_cast<void*>(&AudioSource2DComponent_SetVolume);
		callbackTable.AudioSource2DComponent_GetVolume = reinterpret_cast<void*>(&AudioSource2DComponent_GetVolume);
		callbackTable.AudioSource2DComponent_SetLooping = reinterpret_cast<void*>(&AudioSource2DComponent_SetLooping);
		callbackTable.AudioSource2DComponent_IsLooping = reinterpret_cast<void*>(&AudioSource2DComponent_IsLooping);

		callbackTable.AudioSource3DComponent_Play = reinterpret_cast<void*>(&AudioSource3DComponent_Play);
		callbackTable.AudioSource3DComponent_Stop = reinterpret_cast<void*>(&AudioSource3DComponent_Stop);
		callbackTable.AudioSource3DComponent_SetVolume = reinterpret_cast<void*>(&AudioSource3DComponent_SetVolume);
		callbackTable.AudioSource3DComponent_GetVolume = reinterpret_cast<void*>(&AudioSource3DComponent_GetVolume);
		callbackTable.AudioSource3DComponent_SetLooping = reinterpret_cast<void*>(&AudioSource3DComponent_SetLooping);
		callbackTable.AudioSource3DComponent_IsLooping = reinterpret_cast<void*>(&AudioSource3DComponent_IsLooping);

		callbackTable.Physics_Raycast = reinterpret_cast<void*>(&Physics_Raycast);
		callbackTable.Physics_OverlapBox = reinterpret_cast<void*>(&Physics_OverlapBox);
		callbackTable.Physics_OverlapBoxForEntity = reinterpret_cast<void*>(&Physics_OverlapBoxForEntity);
		callbackTable.Physics_OverlapSphere = reinterpret_cast<void*>(&Physics_OverlapSphere);
		callbackTable.Physics_OverlapSphereForEntity = reinterpret_cast<void*>(&Physics_OverlapSphereForEntity);
	    
		callbackTable.AnimatorComponent_Play = reinterpret_cast<void*>(&AnimatorComponent_Play);
		callbackTable.AnimatorComponent_PlayByName = reinterpret_cast<void*>(&AnimatorComponent_PlayByName);
		callbackTable.AnimatorComponent_Stop = reinterpret_cast<void*>(&AnimatorComponent_Stop);
		callbackTable.AnimatorComponent_Pause = reinterpret_cast<void*>(&AnimatorComponent_Pause);
		callbackTable.AnimatorComponent_GetTime = reinterpret_cast<void*>(&AnimatorComponent_GetTime);
		callbackTable.AnimatorComponent_SetTime = reinterpret_cast<void*>(&AnimatorComponent_SetTime);
		callbackTable.AnimatorComponent_GetSpeed = reinterpret_cast<void*>(&AnimatorComponent_GetSpeed);
		callbackTable.AnimatorComponent_SetSpeed = reinterpret_cast<void*>(&AnimatorComponent_SetSpeed);
		callbackTable.AnimatorComponent_IsPlaying = reinterpret_cast<void*>(&AnimatorComponent_IsPlaying);
		callbackTable.AnimatorComponent_SetPlaying = reinterpret_cast<void*>(&AnimatorComponent_SetPlaying);
		callbackTable.AnimatorComponent_IsLooping = reinterpret_cast<void*>(&AnimatorComponent_IsLooping);
		callbackTable.AnimatorComponent_SetLooping = reinterpret_cast<void*>(&AnimatorComponent_SetLooping);
		callbackTable.AnimatorComponent_GetPlayOnStart = reinterpret_cast<void*>(&AnimatorComponent_GetPlayOnStart);
		callbackTable.AnimatorComponent_SetPlayOnStart = reinterpret_cast<void*>(&AnimatorComponent_SetPlayOnStart);
		callbackTable.AnimatorComponent_GetActiveClip = reinterpret_cast<void*>(&AnimatorComponent_GetActiveClip);
		callbackTable.AnimatorComponent_SetActiveClip = reinterpret_cast<void*>(&AnimatorComponent_SetActiveClip);
		callbackTable.AnimatorComponent_GetClipCount = reinterpret_cast<void*>(&AnimatorComponent_GetClipCount);
		callbackTable.AnimatorComponent_GetClipDuration = reinterpret_cast<void*>(&AnimatorComponent_GetClipDuration);
		callbackTable.AnimatorComponent_CrossFade = reinterpret_cast<void*>(&AnimatorComponent_CrossFade);
		callbackTable.AnimatorComponent_CrossFadeByName = reinterpret_cast<void*>(&AnimatorComponent_CrossFadeByName);

		callbackTable.Socket_Attach = reinterpret_cast<void*>(&Socket_Attach);
		callbackTable.Socket_Detach = reinterpret_cast<void*>(&Socket_Detach);

		callbackTable.RagdollComponent_EnableRagdoll = reinterpret_cast<void*>(&RagdollComponent_EnableRagdoll);
		callbackTable.RagdollComponent_DisableRagdoll = reinterpret_cast<void*>(&RagdollComponent_DisableRagdoll);
		callbackTable.RagdollComponent_IsRagdoll = reinterpret_cast<void*>(&RagdollComponent_IsRagdoll);
		callbackTable.RagdollComponent_GetState = reinterpret_cast<void*>(&RagdollComponent_GetState);
		callbackTable.RagdollComponent_GetWeight = reinterpret_cast<void*>(&RagdollComponent_GetWeight);
		callbackTable.RagdollComponent_GetBlendDuration = reinterpret_cast<void*>(&RagdollComponent_GetBlendDuration);
		callbackTable.RagdollComponent_SetBlendDuration = reinterpret_cast<void*>(&RagdollComponent_SetBlendDuration);
		callbackTable.RagdollComponent_GetStartInRagdoll = reinterpret_cast<void*>(&RagdollComponent_GetStartInRagdoll);
		callbackTable.RagdollComponent_SetStartInRagdoll = reinterpret_cast<void*>(&RagdollComponent_SetStartInRagdoll);
		callbackTable.RagdollComponent_GetJointRadiusScale = reinterpret_cast<void*>(&RagdollComponent_GetJointRadiusScale);
		callbackTable.RagdollComponent_SetJointRadiusScale = reinterpret_cast<void*>(&RagdollComponent_SetJointRadiusScale);

		callbackTable.Rigidbody3DComponent_GetBodyType = reinterpret_cast<void*>(&Rigidbody3DComponent_GetBodyType);
		callbackTable.Rigidbody3DComponent_SetBodyType = reinterpret_cast<void*>(&Rigidbody3DComponent_SetBodyType);
		callbackTable.Rigidbody3DComponent_GetMass = reinterpret_cast<void*>(&Rigidbody3DComponent_GetMass);
		callbackTable.Rigidbody3DComponent_SetMass = reinterpret_cast<void*>(&Rigidbody3DComponent_SetMass);
		callbackTable.Rigidbody3DComponent_GetAngularVelocity = reinterpret_cast<void*>(&Rigidbody3DComponent_GetAngularVelocity);
		callbackTable.Rigidbody3DComponent_SetAngularVelocity = reinterpret_cast<void*>(&Rigidbody3DComponent_SetAngularVelocity);
		callbackTable.Rigidbody3DComponent_GetUseGravity = reinterpret_cast<void*>(&Rigidbody3DComponent_GetUseGravity);
		callbackTable.Rigidbody3DComponent_SetUseGravity = reinterpret_cast<void*>(&Rigidbody3DComponent_SetUseGravity);
		callbackTable.Rigidbody3DComponent_GetFriction = reinterpret_cast<void*>(&Rigidbody3DComponent_GetFriction);
		callbackTable.Rigidbody3DComponent_SetFriction = reinterpret_cast<void*>(&Rigidbody3DComponent_SetFriction);
		callbackTable.Rigidbody3DComponent_GetRestitution = reinterpret_cast<void*>(&Rigidbody3DComponent_GetRestitution);
		callbackTable.Rigidbody3DComponent_SetRestitution = reinterpret_cast<void*>(&Rigidbody3DComponent_SetRestitution);

		callbackTable.BoxCollider3DComponent_GetSize = reinterpret_cast<void*>(&BoxCollider3DComponent_GetSize);
		callbackTable.BoxCollider3DComponent_SetSize = reinterpret_cast<void*>(&BoxCollider3DComponent_SetSize);
		callbackTable.BoxCollider3DComponent_GetOffset = reinterpret_cast<void*>(&BoxCollider3DComponent_GetOffset);
		callbackTable.BoxCollider3DComponent_SetOffset = reinterpret_cast<void*>(&BoxCollider3DComponent_SetOffset);
		callbackTable.BoxCollider3DComponent_GetIsTrigger = reinterpret_cast<void*>(&BoxCollider3DComponent_GetIsTrigger);
		callbackTable.BoxCollider3DComponent_SetIsTrigger = reinterpret_cast<void*>(&BoxCollider3DComponent_SetIsTrigger);
		callbackTable.BoxCollider3DComponent_GetEnabled = reinterpret_cast<void*>(&BoxCollider3DComponent_GetEnabled);
		callbackTable.BoxCollider3DComponent_SetEnabled = reinterpret_cast<void*>(&BoxCollider3DComponent_SetEnabled);

		callbackTable.SphereCollider3DComponent_GetRadius = reinterpret_cast<void*>(&SphereCollider3DComponent_GetRadius);
		callbackTable.SphereCollider3DComponent_SetRadius = reinterpret_cast<void*>(&SphereCollider3DComponent_SetRadius);
		callbackTable.SphereCollider3DComponent_GetOffset = reinterpret_cast<void*>(&SphereCollider3DComponent_GetOffset);
		callbackTable.SphereCollider3DComponent_SetOffset = reinterpret_cast<void*>(&SphereCollider3DComponent_SetOffset);
		callbackTable.SphereCollider3DComponent_GetIsTrigger = reinterpret_cast<void*>(&SphereCollider3DComponent_GetIsTrigger);
		callbackTable.SphereCollider3DComponent_SetIsTrigger = reinterpret_cast<void*>(&SphereCollider3DComponent_SetIsTrigger);
		callbackTable.SphereCollider3DComponent_GetEnabled = reinterpret_cast<void*>(&SphereCollider3DComponent_GetEnabled);
		callbackTable.SphereCollider3DComponent_SetEnabled = reinterpret_cast<void*>(&SphereCollider3DComponent_SetEnabled);

		callbackTable.CapsuleCollider3DComponent_GetRadius = reinterpret_cast<void*>(&CapsuleCollider3DComponent_GetRadius);
		callbackTable.CapsuleCollider3DComponent_SetRadius = reinterpret_cast<void*>(&CapsuleCollider3DComponent_SetRadius);
		callbackTable.CapsuleCollider3DComponent_GetHeight = reinterpret_cast<void*>(&CapsuleCollider3DComponent_GetHeight);
		callbackTable.CapsuleCollider3DComponent_SetHeight = reinterpret_cast<void*>(&CapsuleCollider3DComponent_SetHeight);
		callbackTable.CapsuleCollider3DComponent_GetOffset = reinterpret_cast<void*>(&CapsuleCollider3DComponent_GetOffset);
		callbackTable.CapsuleCollider3DComponent_SetOffset = reinterpret_cast<void*>(&CapsuleCollider3DComponent_SetOffset);
		callbackTable.CapsuleCollider3DComponent_GetIsTrigger = reinterpret_cast<void*>(&CapsuleCollider3DComponent_GetIsTrigger);
		callbackTable.CapsuleCollider3DComponent_SetIsTrigger = reinterpret_cast<void*>(&CapsuleCollider3DComponent_SetIsTrigger);
		callbackTable.CapsuleCollider3DComponent_GetEnabled = reinterpret_cast<void*>(&CapsuleCollider3DComponent_GetEnabled);
		callbackTable.CapsuleCollider3DComponent_SetEnabled = reinterpret_cast<void*>(&CapsuleCollider3DComponent_SetEnabled);

		callbackTable.MeshCollider3DComponent_GetMesh = reinterpret_cast<void*>(&MeshCollider3DComponent_GetMesh);
		callbackTable.MeshCollider3DComponent_SetMesh = reinterpret_cast<void*>(&MeshCollider3DComponent_SetMesh);
		callbackTable.MeshCollider3DComponent_GetOffset = reinterpret_cast<void*>(&MeshCollider3DComponent_GetOffset);
		callbackTable.MeshCollider3DComponent_SetOffset = reinterpret_cast<void*>(&MeshCollider3DComponent_SetOffset);
		callbackTable.MeshCollider3DComponent_GetIsTrigger = reinterpret_cast<void*>(&MeshCollider3DComponent_GetIsTrigger);
		callbackTable.MeshCollider3DComponent_SetIsTrigger = reinterpret_cast<void*>(&MeshCollider3DComponent_SetIsTrigger);
		callbackTable.MeshCollider3DComponent_GetEnabled = reinterpret_cast<void*>(&MeshCollider3DComponent_GetEnabled);
		callbackTable.MeshCollider3DComponent_SetEnabled = reinterpret_cast<void*>(&MeshCollider3DComponent_SetEnabled);

		callbackTable.AI_RegisterStateTree = reinterpret_cast<void*>(&AI_RegisterStateTree);
		callbackTable.AI_UnregisterStateTree = reinterpret_cast<void*>(&AI_UnregisterStateTree);
		callbackTable.AI_StateTreeExists = reinterpret_cast<void*>(&AI_StateTreeExists);

		callbackTable.AIBlackboard_HasKey = reinterpret_cast<void*>(&AIBlackboard_HasKey);
		callbackTable.AIBlackboard_RemoveKey = reinterpret_cast<void*>(&AIBlackboard_RemoveKey);
		callbackTable.AIBlackboard_Clear = reinterpret_cast<void*>(&AIBlackboard_Clear);
		callbackTable.AIBlackboard_GetFloat = reinterpret_cast<void*>(&AIBlackboard_GetFloat);
		callbackTable.AIBlackboard_SetFloat = reinterpret_cast<void*>(&AIBlackboard_SetFloat);
		callbackTable.AIBlackboard_GetInt = reinterpret_cast<void*>(&AIBlackboard_GetInt);
		callbackTable.AIBlackboard_SetInt = reinterpret_cast<void*>(&AIBlackboard_SetInt);
		callbackTable.AIBlackboard_GetBool = reinterpret_cast<void*>(&AIBlackboard_GetBool);
		callbackTable.AIBlackboard_SetBool = reinterpret_cast<void*>(&AIBlackboard_SetBool);
		callbackTable.AIBlackboard_GetVec3 = reinterpret_cast<void*>(&AIBlackboard_GetVec3);
		callbackTable.AIBlackboard_SetVec3 = reinterpret_cast<void*>(&AIBlackboard_SetVec3);
		callbackTable.AIBlackboard_GetEntity = reinterpret_cast<void*>(&AIBlackboard_GetEntity);
		callbackTable.AIBlackboard_SetEntity = reinterpret_cast<void*>(&AIBlackboard_SetEntity);
		callbackTable.AIBlackboard_GetString = reinterpret_cast<void*>(&AIBlackboard_GetString);
		callbackTable.AIBlackboard_SetString = reinterpret_cast<void*>(&AIBlackboard_SetString);

		callbackTable.AIStateMachine_GetTreeName = reinterpret_cast<void*>(&AIStateMachine_GetTreeName);
		callbackTable.AIStateMachine_SetTreeName = reinterpret_cast<void*>(&AIStateMachine_SetTreeName);
		callbackTable.AIStateMachine_GetCurrentState = reinterpret_cast<void*>(&AIStateMachine_GetCurrentState);
		callbackTable.AIStateMachine_GetPreviousState = reinterpret_cast<void*>(&AIStateMachine_GetPreviousState);
		callbackTable.AIStateMachine_GetTimeInState = reinterpret_cast<void*>(&AIStateMachine_GetTimeInState);
		callbackTable.AIStateMachine_RequestState = reinterpret_cast<void*>(&AIStateMachine_RequestState);
		callbackTable.AIStateMachine_ResetRuntime = reinterpret_cast<void*>(&AIStateMachine_ResetRuntime);

		callbackTable.AIController_GetDesiredVelocity = reinterpret_cast<void*>(&AIController_GetDesiredVelocity);
		callbackTable.AIController_SetDesiredVelocity = reinterpret_cast<void*>(&AIController_SetDesiredVelocity);
		callbackTable.AIController_GetLookAtTarget = reinterpret_cast<void*>(&AIController_GetLookAtTarget);
		callbackTable.AIController_SetLookAtTarget = reinterpret_cast<void*>(&AIController_SetLookAtTarget);
		callbackTable.AIController_GetWantsToAttack = reinterpret_cast<void*>(&AIController_GetWantsToAttack);
		callbackTable.AIController_SetWantsToAttack = reinterpret_cast<void*>(&AIController_SetWantsToAttack);
		callbackTable.AIController_GetEnabled = reinterpret_cast<void*>(&AIController_GetEnabled);
		callbackTable.AIController_SetEnabled = reinterpret_cast<void*>(&AIController_SetEnabled);

		callbackTable.AIPerception_GetSightRadius = reinterpret_cast<void*>(&AIPerception_GetSightRadius);
		callbackTable.AIPerception_SetSightRadius = reinterpret_cast<void*>(&AIPerception_SetSightRadius);
		callbackTable.AIPerception_GetLoseRadius = reinterpret_cast<void*>(&AIPerception_GetLoseRadius);
		callbackTable.AIPerception_SetLoseRadius = reinterpret_cast<void*>(&AIPerception_SetLoseRadius);
		callbackTable.AIPerception_GetFieldOfView = reinterpret_cast<void*>(&AIPerception_GetFieldOfView);
		callbackTable.AIPerception_SetFieldOfView = reinterpret_cast<void*>(&AIPerception_SetFieldOfView);
		callbackTable.AIPerception_GetEyeHeight = reinterpret_cast<void*>(&AIPerception_GetEyeHeight);
		callbackTable.AIPerception_SetEyeHeight = reinterpret_cast<void*>(&AIPerception_SetEyeHeight);
		callbackTable.AIPerception_GetInterval = reinterpret_cast<void*>(&AIPerception_GetInterval);
		callbackTable.AIPerception_SetInterval = reinterpret_cast<void*>(&AIPerception_SetInterval);
		callbackTable.AIPerception_GetRequireLineOfSight = reinterpret_cast<void*>(&AIPerception_GetRequireLineOfSight);
		callbackTable.AIPerception_SetRequireLineOfSight = reinterpret_cast<void*>(&AIPerception_SetRequireLineOfSight);
		callbackTable.AIPerception_GetFactionId = reinterpret_cast<void*>(&AIPerception_GetFactionId);
		callbackTable.AIPerception_SetFactionId = reinterpret_cast<void*>(&AIPerception_SetFactionId);

		callbackTable.AITargetable_GetFactionId = reinterpret_cast<void*>(&AITargetable_GetFactionId);
		callbackTable.AITargetable_SetFactionId = reinterpret_cast<void*>(&AITargetable_SetFactionId);

		callbackTable.UI_IsInputCaptured = reinterpret_cast<void*>(&UI_IsInputCaptured);
		callbackTable.UIElement_SetText = reinterpret_cast<void*>(&UIElement_SetText);
		callbackTable.UIElement_GetText = reinterpret_cast<void*>(&UIElement_GetText);
		callbackTable.UIElement_SetValue = reinterpret_cast<void*>(&UIElement_SetValue);
		callbackTable.UIElement_GetValue = reinterpret_cast<void*>(&UIElement_GetValue);
		callbackTable.UIElement_SetVisible = reinterpret_cast<void*>(&UIElement_SetVisible);
		callbackTable.UIElement_GetVisible = reinterpret_cast<void*>(&UIElement_GetVisible);
		callbackTable.UIElement_GetClicked = reinterpret_cast<void*>(&UIElement_GetClicked);
		callbackTable.UIElement_GetIsHovered = reinterpret_cast<void*>(&UIElement_GetIsHovered);
		callbackTable.UIElement_SetIsOn = reinterpret_cast<void*>(&UIElement_SetIsOn);
		callbackTable.UIElement_GetIsOn = reinterpret_cast<void*>(&UIElement_GetIsOn);
		callbackTable.UIElement_GetInputText = reinterpret_cast<void*>(&UIElement_GetInputText);
		callbackTable.UICanvas_SetVisible = reinterpret_cast<void*>(&UICanvas_SetVisible);
		callbackTable.UICanvas_GetVisible = reinterpret_cast<void*>(&UICanvas_GetVisible);
		callbackTable.UICanvas_SetBlockSceneInput = reinterpret_cast<void*>(&UICanvas_SetBlockSceneInput);
		callbackTable.UICanvas_GetBlockSceneInput = reinterpret_cast<void*>(&UICanvas_GetBlockSceneInput);

		callbackTable.Graphics_IsRayTracingSupported = reinterpret_cast<void*>(&Graphics_IsRayTracingSupported);
		callbackTable.Graphics_GetRayQueryShadows = reinterpret_cast<void*>(&Graphics_GetRayQueryShadows);
		callbackTable.Graphics_SetRayQueryShadows = reinterpret_cast<void*>(&Graphics_SetRayQueryShadows);
		callbackTable.Graphics_GetRayQuerySoftShadows = reinterpret_cast<void*>(&Graphics_GetRayQuerySoftShadows);
		callbackTable.Graphics_SetRayQuerySoftShadows = reinterpret_cast<void*>(&Graphics_SetRayQuerySoftShadows);
		callbackTable.Graphics_GetRayQueryAmbientOcclusion = reinterpret_cast<void*>(&Graphics_GetRayQueryAmbientOcclusion);
		callbackTable.Graphics_SetRayQueryAmbientOcclusion = reinterpret_cast<void*>(&Graphics_SetRayQueryAmbientOcclusion);
		callbackTable.Graphics_GetGtao = reinterpret_cast<void*>(&Graphics_GetGtao);
		callbackTable.Graphics_SetGtao = reinterpret_cast<void*>(&Graphics_SetGtao);
		callbackTable.Graphics_GetPointShadows = reinterpret_cast<void*>(&Graphics_GetPointShadows);
		callbackTable.Graphics_SetPointShadows = reinterpret_cast<void*>(&Graphics_SetPointShadows);
		callbackTable.Graphics_GetPcf = reinterpret_cast<void*>(&Graphics_GetPcf);
		callbackTable.Graphics_SetPcf = reinterpret_cast<void*>(&Graphics_SetPcf);
		callbackTable.Graphics_GetExposureCompensation = reinterpret_cast<void*>(&Graphics_GetExposureCompensation);
		callbackTable.Graphics_SetExposureCompensation = reinterpret_cast<void*>(&Graphics_SetExposureCompensation);
		callbackTable.Graphics_GetAntiAliasing = reinterpret_cast<void*>(&Graphics_GetAntiAliasing);
		callbackTable.Graphics_SetAntiAliasing = reinterpret_cast<void*>(&Graphics_SetAntiAliasing);

		callbackTable.Scene_GetAllEntities = reinterpret_cast<void*>(&Scene_GetAllEntities);
		callbackTable.Scene_QueryEntities = reinterpret_cast<void*>(&Scene_QueryEntities);
		callbackTable.Scene_QueryEntitiesByTag = reinterpret_cast<void*>(&Scene_QueryEntitiesByTag);
		callbackTable.Entity_IsValid = reinterpret_cast<void*>(&Entity_IsValid);

		callbackTable.Entity_InstantiatePrefabNamed = reinterpret_cast<void*>(&Entity_InstantiatePrefabNamed);
		callbackTable.PrefabInstanceComponent_GetPrefabAsset =
			reinterpret_cast<void*>(&PrefabInstanceComponent_GetPrefabAsset);

		callbackTable.Game_SetPaused = reinterpret_cast<void*>(&Game_SetPaused);
		callbackTable.Game_IsPaused = reinterpret_cast<void*>(&Game_IsPaused);
		callbackTable.Audio_PlaySound = reinterpret_cast<void*>(&Audio_PlaySound);
		callbackTable.ParticleEmitterComponent_SetActive = reinterpret_cast<void*>(&ParticleEmitterComponent_SetActive);
		callbackTable.ParticleEmitterComponent_GetActive = reinterpret_cast<void*>(&ParticleEmitterComponent_GetActive);
		callbackTable.ParticleEmitterComponent_SetSpawnRate = reinterpret_cast<void*>(&ParticleEmitterComponent_SetSpawnRate);
		callbackTable.ParticleEmitterComponent_GetSpawnRate = reinterpret_cast<void*>(&ParticleEmitterComponent_GetSpawnRate);
		callbackTable.ParticleEmitterComponent_Burst = reinterpret_cast<void*>(&ParticleEmitterComponent_Burst);

		callbackTable.AudioSource2DComponent_IsPlaying = reinterpret_cast<void*>(&AudioSource2DComponent_IsPlaying);
		callbackTable.AudioSource2DComponent_SetPitch = reinterpret_cast<void*>(&AudioSource2DComponent_SetPitch);
		callbackTable.AudioSource2DComponent_GetPitch = reinterpret_cast<void*>(&AudioSource2DComponent_GetPitch);
		callbackTable.AudioSource2DComponent_SetPlayOnStart = reinterpret_cast<void*>(&AudioSource2DComponent_SetPlayOnStart);
		callbackTable.AudioSource2DComponent_GetPlayOnStart = reinterpret_cast<void*>(&AudioSource2DComponent_GetPlayOnStart);

		callbackTable.AudioSource3DComponent_IsPlaying = reinterpret_cast<void*>(&AudioSource3DComponent_IsPlaying);
		callbackTable.AudioSource3DComponent_SetPitch = reinterpret_cast<void*>(&AudioSource3DComponent_SetPitch);
		callbackTable.AudioSource3DComponent_GetPitch = reinterpret_cast<void*>(&AudioSource3DComponent_GetPitch);
		callbackTable.AudioSource3DComponent_SetPlayOnStart = reinterpret_cast<void*>(&AudioSource3DComponent_SetPlayOnStart);
		callbackTable.AudioSource3DComponent_GetPlayOnStart = reinterpret_cast<void*>(&AudioSource3DComponent_GetPlayOnStart);
		callbackTable.AudioSource3DComponent_SetMinDistance = reinterpret_cast<void*>(&AudioSource3DComponent_SetMinDistance);
		callbackTable.AudioSource3DComponent_GetMinDistance = reinterpret_cast<void*>(&AudioSource3DComponent_GetMinDistance);
		callbackTable.AudioSource3DComponent_SetMaxDistance = reinterpret_cast<void*>(&AudioSource3DComponent_SetMaxDistance);
		callbackTable.AudioSource3DComponent_GetMaxDistance = reinterpret_cast<void*>(&AudioSource3DComponent_GetMaxDistance);

		callbackTable.Audio_StopSound = reinterpret_cast<void*>(&Audio_StopSound);
		callbackTable.Audio_PlaySound3D = reinterpret_cast<void*>(&Audio_PlaySound3D);

		/// Pass the callback table to the managed side
		ScriptEngine::SetManagedNativeCallbacks(&callbackTable);
	}
}