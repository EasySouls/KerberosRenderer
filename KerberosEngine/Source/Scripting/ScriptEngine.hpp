#pragma once

#include "Core/UUID.hpp"
#include "Renderer/Animation/AnimationEventTypes.hpp"
#include "Scene/Entity.hpp"
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <memory>
#include <functional>


namespace filewatch { enum class Event; }
namespace filewatch { template<typename T> class FileWatch; }

namespace Kerberos { class ScriptClass; }
namespace Kerberos { class ScriptInstance; }
namespace Kerberos { class ScriptInterface; }
namespace Kerberos { struct ScriptFieldInitializer; }

namespace Kerberos
{
	struct ScriptCollisionPayload
	{
		uint64_t OtherEntityID = 0;
		float ContactPointX = 0.0f;
		float ContactPointY = 0.0f;
		float ContactPointZ = 0.0f;
		float ContactNormalX = 0.0f;
		float ContactNormalY = 0.0f;
		float ContactNormalZ = 0.0f;
		float PenetrationDepth = 0.0f;
	};

	struct ScriptAnimationEventParameterPayload
	{
		const char* Name = nullptr;
		const char* StringValue = nullptr;
		uint64_t AssetValue = 0;
		float VectorX = 0.0f;
		float VectorY = 0.0f;
		float VectorZ = 0.0f;
		float FloatValue = 0.0f;
		int32_t IntValue = 0;
		uint8_t Type = 0;
		uint8_t BoolValue = 0;
	};

	struct ScriptAnimationEventPayload
	{
		const char* Name = nullptr;
		const char* Payload = nullptr;
		const char* ClipName = nullptr;
		float Time = 0.0f;
		float Duration = 0.0f;
		float Weight = 1.0f;
		uint8_t Phase = 0;
		uint32_t Flags = 0;
		const ScriptAnimationEventParameterPayload* Parameters = nullptr;
		uint32_t ParameterCount = 0;
	};

	/// Function pointer types for calls into the managed ScriptGlue bridge
	using ManagedLoadAssemblyClassesFn = int(*)(const char* coreAssemblyPath, const char* userAssemblyPath);
	using ManagedClassExistsFn = int(*)(const char* className);
	using ManagedCreateInstanceFn = int(*)(uint64_t entityID, const char* className);
	using ManagedDestroyInstanceFn = void(*)(uint64_t entityID, const char* className);
	using ManagedClearInstancesFn = void(*)();
	using ManagedInvokeOnCreateFn = int(*)(uint64_t entityID, const char* className);
	using ManagedInvokeOnUpdateFn = int(*)(uint64_t entityID, const char* className, float deltaTime);
	using ManagedInvokeOnPauseUpdateFn = int(*)(uint64_t entityID, const char* className, float deltaTime);
	using ManagedInvokeOnCollisionEnterFn = int(*)(uint64_t entityID, const char* className, const ScriptCollisionPayload* payload);
	using ManagedInvokeOnCollisionPersistFn = int(*)(uint64_t entityID, const char* className, const ScriptCollisionPayload* payload);
	using ManagedInvokeOnCollisionExitFn = int(*)(uint64_t entityID, const char* className, const ScriptCollisionPayload* payload);
	using ManagedInvokeOnAnimationEventFn = int(*)(uint64_t entityID, const char* className, const ScriptAnimationEventPayload* payload);
	using ManagedGetFieldCountFn = int(*)(const char* className);
	using ManagedGetFieldsFn = int(*)(const char* className, void** fieldNames, void** fieldTypeNames, int maxFields, int bufferSize);
	using ManagedGetFieldValueFn = int(*)(uint64_t entityID, const char* className, const char* fieldName, void* outValue, int bufferSize);
	using ManagedSetFieldValueFn = int(*)(uint64_t entityID, const char* className, const char* fieldName, void* value, int valueSize);
	using ManagedGetDefaultFieldValueFn = int(*)(const char* className, const char* fieldName, void* outValue, int bufferSize);
	using ManagedGetClassSchemaFn = int(*)(const char* className, void* outValue, int bufferSize);
	using ManagedGetFieldValueJsonFn = int(*)(uint64_t entityID, const char* className, const char* fieldName, void* outValue, int bufferSize);
	using ManagedSetFieldValueJsonFn = int(*)(uint64_t entityID, const char* className, const char* fieldName, void* value, int valueSize);
	using ManagedGetDefaultFieldValueJsonFn = int(*)(const char* className, const char* fieldName, void* outValue, int bufferSize);
	using ManagedGetDefaultValueJsonFn = int(*)(const char* typeName, void* outValue, int bufferSize);
	using ManagedGetEntityClassCountFn = int(*)();
	using ManagedGetEntityClassNamesFn = int(*)(void** namesBuffer, int maxNames, int bufferSize);
	using ManagedSetNativeCallbacksFn = void(*)(void* nativeCallbacks);

	class ScriptEngine
	{
	public:
		static void Init();
		static void Shutdown();
		static void ReloadAssembly();
		static bool IsInitialized();

		/// Configures the user's per-project C# assembly, builds it, and reloads.
		/// Called when a project is opened or created. Pass an empty
		/// assemblyName to clear the user assembly (e.g. when no project is open).
		static void OnProjectOpened(const std::filesystem::path& projectDirectory, const std::string& assemblyName);

		static void OnRuntimeStart(const Ref<Scene>& scene);
		static void OnRuntimeStop();

		static void OnCreateEntity(Entity entity);
		static void OnUpdateEntity(Entity entity, float deltaTime);
		static void OnPauseUpdateEntity(Entity entity, float deltaTime);

		static void OnCollision(Entity entity, const CollisionEvent& event);
		static void OnAnimationEvent(Entity entity, const DispatchedAnimationEvent& event);

		static bool ClassExists(const std::string& className);
		static void CreateScriptFieldInitializers(Entity entity, const std::string& className);
		static void CopyScriptFieldInitializers(Entity srcEntity, Entity dstEntity);

		static const std::unordered_map<std::string, Ref<ScriptClass>>& GetEntityClasses();
		static std::unordered_map<std::string, ScriptFieldInitializer>& GetScriptFieldInitializerMap(Entity entity, const std::string& className);
		static Ref<ScriptInstance> GetEntityInstance(UUID entityID, const std::string& className);

		/// Returns all script instances attached to the entity, or nullptr when
		/// the entity has no running script instances.
		static const std::unordered_map<std::string, Ref<ScriptInstance>>* GetEntityInstances(UUID entityID);
		static const WeakRef<Scene>& GetSceneContext();

		/// Managed bridge accessors (used by ScriptInstance)
		static bool CreateManagedInstance(uint64_t entityID, const std::string& className);
		static void DestroyManagedInstance(uint64_t entityID, const std::string& className);
		static bool InvokeManagedOnCreate(uint64_t entityID, const std::string& className);
		static bool InvokeManagedOnUpdate(uint64_t entityID, const std::string& className, float deltaTime);
		static bool InvokeManagedOnPauseUpdate(uint64_t entityID, const std::string& className, float deltaTime);
		static bool InvokeManagedOnCollisionEnter(uint64_t entityID, const std::string& className, const CollisionEvent& event);
		static bool InvokeManagedOnCollisionPersist(uint64_t entityID, const std::string& className, const CollisionEvent& event);
		static bool InvokeManagedOnCollisionExit(uint64_t entityID, const std::string& className, const CollisionEvent& event);
		static bool InvokeManagedOnAnimationEvent(uint64_t entityID, const std::string& className, const DispatchedAnimationEvent& event);
		static bool GetManagedFieldValue(uint64_t entityID, const std::string& className, const std::string& fieldName, void* outValue, int bufferSize);
		static bool SetManagedFieldValue(uint64_t entityID, const std::string& className, const std::string& fieldName, void* value, int valueSize);

		/// Complex-field JSON bridge accessors (arrays, dictionaries, structs).
		static bool GetManagedClassSchema(const std::string& className, std::string& outJson);
		static bool GetManagedFieldValueJson(uint64_t entityID, const std::string& className, const std::string& fieldName, std::string& outJson);
		static bool SetManagedFieldValueJson(uint64_t entityID, const std::string& className, const std::string& fieldName, std::string_view json);
		static bool GetManagedFieldDefaultValueJson(const std::string& className, const std::string& fieldName, std::string& outJson);
		static bool GetManagedTypeDefaultValueJson(const std::string& typeName, std::string& outJson);

		/// Reads a script class field's declared C# default value. Used when a
		/// newly added or retyped field needs an initializer value.
		static bool GetManagedFieldDefaultValue(const std::string& className, const std::string& fieldName, void* outValue, int bufferSize);

		/// Passes the native callback table to the managed side
		static void SetManagedNativeCallbacks(void* callbackTable);

	private:
		static void InitDotNet();
		static void ShutdownDotNet();

		static void LoadAssembly(const std::filesystem::path& assemblyPath);
		static void LoadAssemblyClasses();
		static bool BuildUserAssembly();

		static void OnAssemblyFileChanged(const std::string& path, const filewatch::Event changeType);
		static void OnUserScriptFileChanged(const std::string& path, const filewatch::Event changeType);

		/// Loads a single function pointer from the managed assembly
		template<typename T>
		static T LoadManagedFunction(const char* typeName, const char* methodName);

		/// Loads all managed bridge function pointers
		static void LoadManagedFunctions();

		friend class ScriptClass;
		friend class ScriptInterface;
	};
}
