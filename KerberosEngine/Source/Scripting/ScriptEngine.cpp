#include "ScriptEngine.hpp"

#include "Core/EnginePaths.hpp"
#include "Scripting/ScriptInterface.hpp"
#include "Scripting/ScriptClass.hpp"
#include "Scripting/ScriptInstance.hpp"
#include "Scripting/ScriptFieldValue.hpp"
#include "Scripting/ScriptUtils.hpp"
#include "Utils/Process.hpp"
//#include "Core/Filesystem.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Entity.hpp"
#include "AI/AIStateTreeRegistry.hpp"
#include "Application.hpp"
#include "Project/Project.hpp"
#include "Core/Timer.hpp"
#include "Profiling/Profilers.hpp"

#include <dotnet/include/nethost.h>
#include <dotnet/include/hostfxr.h>
#include <dotnet/include/coreclr_delegates.h>

#include <filewatch/FileWatch.hpp>

#include <string_view>
#include <algorithm>
#include <fstream>
#include <sstream>


#ifdef _WIN32
#include <Windows.h>
#define STR(s) L ## s
#define CH(c) L ## c
#define DOTNET_STR(s) L ## s
using dotnet_string = std::wstring;
#else
#define STR(s) s
#define CH(c) c
#define DOTNET_STR(s) s
using dotnet_string = std::string;
#endif

import Kerberos;

using namespace std::literals;

namespace Kerberos
{
	namespace {

    struct ScriptEngineData
    {
        /// .NET hosting state
        hostfxr_handle HostContext = nullptr;
        hostfxr_initialize_for_runtime_config_fn InitForConfigFn = nullptr;
        hostfxr_get_runtime_delegate_fn GetDelegateFn = nullptr;
        hostfxr_close_fn CloseFn = nullptr;
        load_assembly_and_get_function_pointer_fn LoadAssemblyFn = nullptr;

        std::filesystem::path CoreAssemblyPath;
        std::filesystem::path RuntimeConfigPath;

        ScriptClass EntityClass;

        std::unordered_map<std::string, Ref<ScriptClass>> EntityClasses;

        using FieldInitializerMap = std::unordered_map<std::string, ScriptFieldInitializer>;
        /// Per-entity field initializers, keyed by script class full name.
        using ClassFieldInitializerMap = std::unordered_map<std::string, FieldInitializerMap>;
        /// Holds the data for the initial values of the fields of each entity
        std::unordered_map<UUID, ClassFieldInitializerMap> EntityFieldInitializers;

        /// Runtime data
        std::weak_ptr<Scene> SceneContext;
        /// Per-entity script instances, keyed by script class full name.
        using ClassInstanceMap = std::unordered_map<std::string, Ref<ScriptInstance>>;
        std::unordered_map<UUID, ClassInstanceMap> EntityInstances;

        /// User per-project script assembly
        std::filesystem::path UserProjectDirectory;
        std::string UserAssemblyName;
        std::filesystem::path UserCsprojPath;
        std::filesystem::path UserAssemblyPath;

        /// Managed function pointers (from ScriptGlue bridge)
        ManagedLoadAssemblyClassesFn LoadAssemblyClasses = nullptr;
        ManagedClassExistsFn ManagedClassExists = nullptr;
        ManagedCreateInstanceFn ManagedCreateInstance = nullptr;
        ManagedDestroyInstanceFn ManagedDestroyInstance = nullptr;
        ManagedClearInstancesFn ManagedClearInstances = nullptr;
        ManagedInvokeOnCreateFn ManagedInvokeOnCreate = nullptr;
        ManagedInvokeOnUpdateFn ManagedInvokeOnUpdate = nullptr;
        ManagedInvokeOnPauseUpdateFn ManagedInvokeOnPauseUpdate = nullptr;
        ManagedInvokeOnCollisionEnterFn ManagedInvokeOnCollisionEnter = nullptr;
        ManagedInvokeOnCollisionPersistFn ManagedInvokeOnCollisionPersist = nullptr;
        ManagedInvokeOnCollisionExitFn ManagedInvokeOnCollisionExit = nullptr;
        ManagedInvokeOnAnimationEventFn ManagedInvokeOnAnimationEvent = nullptr;
        ManagedGetFieldCountFn ManagedGetFieldCount = nullptr;
        ManagedGetFieldsFn ManagedGetFields = nullptr;
        ManagedGetFieldValueFn ManagedGetFieldValue = nullptr;
        ManagedSetFieldValueFn ManagedSetFieldValue = nullptr;
        ManagedGetDefaultFieldValueFn ManagedGetDefaultFieldValue = nullptr;
        ManagedGetClassSchemaFn ManagedGetClassSchema = nullptr;
        ManagedGetFieldValueJsonFn ManagedGetFieldValueJson = nullptr;
        ManagedSetFieldValueJsonFn ManagedSetFieldValueJson = nullptr;
        ManagedGetDefaultFieldValueJsonFn ManagedGetDefaultFieldValueJson = nullptr;
        ManagedGetDefaultValueJsonFn ManagedGetDefaultValueJson = nullptr;
        ManagedGetEntityClassCountFn ManagedGetEntityClassCount = nullptr;
        ManagedGetEntityClassNamesFn ManagedGetEntityClassNames = nullptr;
        ManagedSetNativeCallbacksFn ManagedSetNativeCallbacks = nullptr;
    };

		/// Escapes a value for use in generated MSBuild XML.
		std::string EscapeXml(const std::string_view value)
		{
			std::string escaped;
			escaped.reserve(value.size());
			for (const char character : value)
			{
				switch (character)
				{
				case '&': escaped += "&amp;"; break;
				case '<': escaped += "&lt;"; break;
				case '>': escaped += "&gt;"; break;
				case '"': escaped += "&quot;"; break;
				case '\'': escaped += "&apos;"; break;
				default: escaped += character; break;
				}
			}
			return escaped;
		}

		/// Writes the machine-local MSBuild properties that let IDEs resolve the
		/// engine's managed script assembly outside the editor's own
		/// `dotnet build`, which supplies KerberosEnginePath as a command-line
		/// property. The file is rewritten when the engine root changes, and an
		/// explicit KerberosEnginePath (environment variable or `-p:`) wins.
		void WriteUserScriptEngineProps(const std::filesystem::path& scriptsDirectory)
		{
			const std::filesystem::path propsPath = scriptsDirectory / "Kerberos.Generated.props";
			const std::string contents =
				"<Project>\n"
				"  <PropertyGroup>\n"
				"    <!-- Generated by Kerberos Editor. Rewritten when the project is opened. -->\n"
				"    <!-- An explicit KerberosEnginePath (environment variable or -p:) overwrites its value. -->\n"
				"    <KerberosEnginePath Condition=\"'$(KerberosEnginePath)' == ''\">" +
				EscapeXml(EnginePaths::GetRoot().string()) +
				"</KerberosEnginePath>\n"
				"  </PropertyGroup>\n"
				"</Project>\n";

			{
				std::ifstream existing(propsPath, std::ios::binary);
				if (existing)
				{
					std::ostringstream buffer;
					buffer << existing.rdbuf();
					if (buffer.str() == contents)
						return;
				}
			}

			std::error_code ec;
			std::filesystem::create_directories(scriptsDirectory, ec);

			/// Write to a temporary file first so IDEs never observe a partially
			/// written project while the engine is saving.
			const std::filesystem::path temporaryPath = propsPath.string() + ".tmp";
			{
				std::ofstream file(temporaryPath, std::ios::binary | std::ios::trunc);
				if (!file)
				{
					Log::CoreError("Failed to write generated script project properties '{}'", temporaryPath.string());
					return;
				}
				file << contents;
				if (!file)
				{
					file.close();
					std::filesystem::remove(temporaryPath, ec);
					Log::CoreError("Failed to write generated script project properties '{}'", temporaryPath.string());
					return;
				}
			}

			std::filesystem::rename(temporaryPath, propsPath, ec);
			if (ec)
			{
				std::filesystem::remove(temporaryPath, ec);
				Log::CoreError("Failed to replace generated script project properties '{}': {}",
					propsPath.string(), ec.message());
			}
		}

		/// True when a watched path is inside a C# build output directory.
		/// MSBuild writes generated sources (AssemblyInfo, GlobalUsings) under
		/// obj, and treating those as user edits triggers redundant rebuilds.
		bool IsInScriptBuildOutput(const std::filesystem::path& path)
		{
			for (const std::filesystem::path& part : path)
			{
				const std::string component = part.string();
				if (component == "bin" || component == "obj")
					return true;
			}
			return false;
		}

    }

	static ScriptEngineData* s_ScriptData = nullptr;
	static Owner<filewatch::FileWatch<std::string>> s_Filewatcher = nullptr;
	static Owner<filewatch::FileWatch<std::string>> s_UserScriptFilewatcher = nullptr;

	static ScriptCollisionPayload BuildScriptCollisionPayload(const uint64_t selfEntityID, const CollisionEvent& event)
	{
		const UUID selfUUID = UUID(selfEntityID);
		const bool selfIsEntityA = event.EntityA == selfUUID;
		const uint64_t otherEntityID = selfIsEntityA
			? static_cast<uint64_t>(event.EntityB)
			: static_cast<uint64_t>(event.EntityA);

		const glm::vec3 contactNormal = selfIsEntityA
			? event.ContactNormal
			: -event.ContactNormal;

		return ScriptCollisionPayload{
			.OtherEntityID = otherEntityID,
			.ContactPointX = event.ContactPoint.x,
			.ContactPointY = event.ContactPoint.y,
			.ContactPointZ = event.ContactPoint.z,
			.ContactNormalX = contactNormal.x,
			.ContactNormalY = contactNormal.y,
			.ContactNormalZ = contactNormal.z,
			.PenetrationDepth = event.PenetrationDepth
		};
	}

	// ====================================================================
	// Helpers for loading hostfxr
	// ====================================================================

#ifdef _WIN32
	static void* LoadLibraryHelper(const char_t* path)
	{
		const HMODULE h = ::LoadLibraryW(path);
		return static_cast<void*>(h);
	}

	template<typename T>
	static T GetExportHelper(void* lib, const char* name)
	{
		return reinterpret_cast<T>(::GetProcAddress(static_cast<HMODULE>(lib), name));
	}
#else
#include <dlfcn.h>
	static void* LoadLibraryHelper(const char_t* path)
	{
		return dlopen(path, RTLD_LAZY | RTLD_LOCAL);
	}

	template<typename T>
	static T GetExportHelper(void* lib, const char* name)
	{
		return reinterpret_cast<T>(dlsym(lib, name));
	}
#endif

	static bool LoadHostFxr()
	{
		/// Get the path to the hostfxr library
		char_t buffer[4096];
		size_t bufferSize = sizeof(buffer) / sizeof(char_t);
		int rc = get_hostfxr_path(buffer, &bufferSize, nullptr);
		if (rc != 0)
		{
			Log::CoreError("Failed to find hostfxr library. Ensure .NET SDK is installed. Error: 0x{:x}", rc);
			return false;
		}

		/// Load hostfxr and get the exported functions
		void* lib = LoadLibraryHelper(buffer);
		if (!lib)
		{
			Log::CoreError("Failed to load hostfxr library");
			return false;
		}

		s_ScriptData->InitForConfigFn = GetExportHelper<hostfxr_initialize_for_runtime_config_fn>(lib, "hostfxr_initialize_for_runtime_config");
		s_ScriptData->GetDelegateFn = GetExportHelper<hostfxr_get_runtime_delegate_fn>(lib, "hostfxr_get_runtime_delegate");
		s_ScriptData->CloseFn = GetExportHelper<hostfxr_close_fn>(lib, "hostfxr_close");

		return s_ScriptData->InitForConfigFn && s_ScriptData->GetDelegateFn && s_ScriptData->CloseFn;
	}

	static dotnet_string ToDotNetString(const std::string& str)
	{
		KBR_TRACY_FUNCTION();

#ifdef _WIN32
		if (str.empty()) return {};
		const int sizeNeeded = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
		dotnet_string wstr(sizeNeeded, 0);
		MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), &wstr[0], sizeNeeded);
		return wstr;
#else
		return str;
#endif
	}

	// ====================================================================
	// ScriptEngine Implementation
	// ====================================================================

	void ScriptEngine::Init()
	{
		KBR_TRACY_FUNCTION();

		s_ScriptData = new ScriptEngineData();

		InitDotNet();

		const std::filesystem::path assemblyPath = EnginePaths::ScriptAssemblies() / "KerberosScriptCoreLib.dll"sv;
		LoadAssembly(assemblyPath);
		LoadAssemblyClasses();

		ScriptInterface::RegisterFunctions();

		/// Setup filewatcher to reload assembly on changes
		const std::filesystem::path watchPath = EnginePaths::ScriptAssemblies();
		s_Filewatcher = CreateOwner<filewatch::FileWatch<std::string>>(
			watchPath.string(),
			OnAssemblyFileChanged
		);
	}

	bool ScriptEngine::IsInitialized()
	{
		return s_ScriptData != nullptr;
	}

	void ScriptEngine::Shutdown()
	{
		ShutdownDotNet();

		delete s_ScriptData;
		s_ScriptData = nullptr;
	}

	void ScriptEngine::ReloadAssembly()
	{
		KBR_TRACY_FUNCTION();

		Timer reloadAssemblyTimer("Reload Assembly", [&](const TimerData& data)
		{
			Log::CoreInfo("Reloading C# assemblies took {:.2f} ms", data.DurationMs);
		});

		// Script-owned trees are re-registered by scripts on the next runtime start.
		AI::AIStateTreeRegistry::ClearScriptTrees();

		LoadAssembly(s_ScriptData->CoreAssemblyPath);
		LoadAssemblyClasses();
	}

	void ScriptEngine::OnProjectOpened(const std::filesystem::path& projectDirectory, const std::string& assemblyName)
	{
		KBR_TRACY_FUNCTION();

		AI::AIStateTreeRegistry::ClearScriptTrees();

		if (assemblyName.empty())
		{
			s_ScriptData->UserProjectDirectory.clear();
			s_ScriptData->UserAssemblyName.clear();
			s_ScriptData->UserCsprojPath.clear();
			s_ScriptData->UserAssemblyPath.clear();
		}
		else
		{
			s_ScriptData->UserProjectDirectory = projectDirectory;
			s_ScriptData->UserAssemblyName = assemblyName;
			s_ScriptData->UserCsprojPath = projectDirectory / "Assets" / "Scripts" / (assemblyName + ".csproj");
			s_ScriptData->UserAssemblyPath = projectDirectory / "Library" / "Scripts" / (assemblyName + ".dll");

			/// Keep the IDE-facing project properties in sync with this engine
			/// build so the script project resolves KerberosScriptCoreLib in
			/// Rider/Visual Studio, not only in the editor's dotnet build.
			if (std::filesystem::exists(s_ScriptData->UserCsprojPath))
				WriteUserScriptEngineProps(s_ScriptData->UserCsprojPath.parent_path());
		}

		BuildUserAssembly();
		ReloadAssembly();

		/// Watch the user's script folder and rebuild on change.
		s_UserScriptFilewatcher.reset();
		if (!s_ScriptData->UserCsprojPath.empty())
		{
			const std::filesystem::path scriptsDirectory = s_ScriptData->UserCsprojPath.parent_path();
			if (std::filesystem::exists(scriptsDirectory))
			{
				s_UserScriptFilewatcher = CreateOwner<filewatch::FileWatch<std::string>>(
					scriptsDirectory.string(), OnUserScriptFileChanged);
			}
		}
	}

	bool ScriptEngine::BuildUserAssembly()
	{
		KBR_TRACY_FUNCTION();

		if (s_ScriptData->UserCsprojPath.empty() || !std::filesystem::exists(s_ScriptData->UserCsprojPath))
			return false;

		const std::filesystem::path outputDirectory = s_ScriptData->UserAssemblyPath.parent_path();
		std::error_code ec;
		std::filesystem::create_directories(outputDirectory, ec);

		const std::vector<std::string> arguments = {
			"build",
			s_ScriptData->UserCsprojPath.string(),
			"-c", "Debug",
			"-o", outputDirectory.string(),
			"--nologo",
			"-p:KerberosEnginePath=" + EnginePaths::GetRoot().string()
		};

		const Process::ProcessResult result = Process::Execute("dotnet", arguments);
		if (!result.Succeeded)
		{
			Log::CoreError("Failed to build user script assembly '{}' (exit code {}): {}",
				s_ScriptData->UserAssemblyName, result.ExitCode, result.ErrorMessage);
			return false;
		}

		Log::CoreInfo("Built user script assembly '{}'", s_ScriptData->UserAssemblyName);
		return true;
	}

	void ScriptEngine::OnRuntimeStart(const Ref<Scene>& scene)
	{
		s_ScriptData->SceneContext = scene;
	}

	void ScriptEngine::OnRuntimeStop()
	{
		s_ScriptData->SceneContext.reset();
		s_ScriptData->EntityInstances.clear();

		if (s_ScriptData->ManagedClearInstances)
			s_ScriptData->ManagedClearInstances();
	}

	void ScriptEngine::OnCreateEntity(const Entity entity)
	{
		KBR_TRACY_FUNCTION();

		auto& scriptComponent = entity.GetComponent<ScriptComponent>();
		const UUID entityID = entity.GetUUID();

		for (const std::string& className : scriptComponent.ClassNames)
		{
			if (className.empty())
				continue;

			if (!ClassExists(className))
			{
				Log::CoreError("Script class '{0}' does not exist!", className);
				continue;
			}

			/// Apply initial field values when instantiating the script, if there are any
			const auto& fieldInitializers = GetScriptFieldInitializerMap(entity, className);
			Ref<ScriptInstance> instance = CreateRef<ScriptInstance>(
				s_ScriptData->EntityClasses[className], entity, fieldInitializers);

			s_ScriptData->EntityInstances[entityID][className] = instance;

			instance->InvokeOnCreate();
		}
	}

	void ScriptEngine::OnUpdateEntity(const Entity entity, const float deltaTime)
	{
		KBR_TRACY_FUNCTION();

		if (!entity.HasComponent<ScriptComponent>())
			return;

		const UUID entityID = entity.GetUUID();
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return;

		for (const std::string& className : entity.GetComponent<ScriptComponent>().ClassNames)
		{
			const auto instanceIt = instancesIt->second.find(className);
			if (instanceIt != instancesIt->second.end() && instanceIt->second)
				instanceIt->second->InvokeOnUpdate(deltaTime);
		}
	}

	void ScriptEngine::OnPauseUpdateEntity(const Entity entity, const float deltaTime)
	{
		KBR_TRACY_FUNCTION();

		if (!entity.HasComponent<ScriptComponent>())
			return;

		const UUID entityID = entity.GetUUID();
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return;

		for (const std::string& className : entity.GetComponent<ScriptComponent>().ClassNames)
		{
			const auto instanceIt = instancesIt->second.find(className);
			if (instanceIt != instancesIt->second.end() && instanceIt->second)
				instanceIt->second->InvokeOnPauseUpdate(deltaTime);
		}
	}

	void ScriptEngine::OnCollision(const Entity entity, const CollisionEvent& event) 
	{
		KBR_TRACY_FUNCTION();

		if (!entity.HasComponent<ScriptComponent>())
			return;

		const UUID entityID = entity.GetUUID();
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return;

		for (const std::string& className : entity.GetComponent<ScriptComponent>().ClassNames)
		{
			const auto instanceIt = instancesIt->second.find(className);
			if (instanceIt == instancesIt->second.end() || !instanceIt->second)
				continue;

			switch (event.EventType)
			{
				case CollisionEventType::Enter:
					instanceIt->second->InvokeOnCollisionEnter(event);
					break;
				case CollisionEventType::Persist:
					instanceIt->second->InvokeOnCollisionPersist(event);
					break;
				case CollisionEventType::Exit:
					instanceIt->second->InvokeOnCollisionExit(event);
					break;
			}
		}
	}

	void ScriptEngine::OnAnimationEvent(const Entity entity, const DispatchedAnimationEvent& event)
	{
		KBR_TRACY_FUNCTION();

		if (!entity.HasComponent<ScriptComponent>())
			return;

		const UUID entityID = entity.GetUUID();
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return;

		for (const std::string& className : entity.GetComponent<ScriptComponent>().ClassNames)
		{
			const auto instanceIt = instancesIt->second.find(className);
			if (instanceIt == instancesIt->second.end() || !instanceIt->second)
				continue;

			instanceIt->second->InvokeOnAnimationEvent(event);
		}
	}

	bool ScriptEngine::ClassExists(const std::string& className)
	{
		return s_ScriptData->EntityClasses.contains(className);
	}

	void ScriptEngine::CreateScriptFieldInitializers(const Entity entity, const std::string& className)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(ClassExists(className), "Script class doesn't exist!");
		if (!ClassExists(className))
			return;

		const Ref<ScriptClass>& scriptClass = s_ScriptData->EntityClasses.at(className);
		const auto& serializedFields = scriptClass->GetSerializedFields();

		auto& fieldInitializers = s_ScriptData->EntityFieldInitializers[entity.GetUUID()][className];

		/// Drop initializers for fields that the script class no longer declares.
		/// Serialized scenes (and prefabs) can contain fields from an older
		/// version of the script, and keeping them around would make the editor
		/// display and re-save fields that do not exist anymore.
		for (auto it = fieldInitializers.begin(); it != fieldInitializers.end();)
		{
			if (!serializedFields.contains(it->first))
			{
				Log::CoreTrace("Removing stale script field {0}.{1}", className, it->first);
				it = fieldInitializers.erase(it);
			}
			else
			{
				++it;
			}
		}

		/// Merge the class definition into the existing initializer set so that
		/// authored values survive and newly added script fields get defaults.
		for (const auto& [name, field] : serializedFields)
		{
			const auto [it, inserted] = fieldInitializers.try_emplace(name);
			ScriptFieldInitializer& fieldInitializer = it->second;

			const bool typeChanged = !inserted && fieldInitializer.Field.Type != field.Type;
			const bool signatureChanged = !inserted &&
				!fieldInitializer.Field.Signature.empty() && !field.Signature.empty() &&
				fieldInitializer.Field.Signature != field.Signature;
			const bool retyped = typeChanged || signatureChanged;
			fieldInitializer.Field = field;

			/// Newly added (or retyped) fields start from the declared C#
			/// default so gameplay tuning authored in the script class is not
			/// silently replaced by zeros. When the managed default is
			/// unavailable (assembly not loaded, no default constructor, null
			/// entity reference), keep the zeroed buffer.
			if (inserted || retyped)
			{
				fieldInitializer.ResetValue();

				bool seeded = false;

				if (field.Type == ScriptFieldType::String)
				{
					char stringBuffer[stringFieldMaxSize]{};
					if (GetManagedFieldDefaultValue(className, name, stringBuffer, sizeof(stringBuffer)))
					{
						fieldInitializer.SetValue<std::string>(std::string(stringBuffer));
						seeded = true;
					}
				}
				else if (field.Type == ScriptFieldType::Array ||
					field.Type == ScriptFieldType::Dictionary ||
					field.Type == ScriptFieldType::Struct)
				{
					if (std::string json;
						GetManagedFieldDefaultValueJson(className, name, json) && !json.empty())
					{
						fieldInitializer.SetComplexJson(std::move(json));
						seeded = true;
					}
				}
				else
				{
					char buffer[maxFieldSize]{};
					if (GetManagedFieldDefaultValue(className, name, buffer, sizeof(buffer)))
					{
						fieldInitializer.SetRawValue(buffer, sizeof(buffer));
						seeded = true;
					}
				}

				if (seeded)
					Log::CoreInfo("Seeded script field {0}.{1} from its managed default", className, name);
			}
		}
	}

	void ScriptEngine::CopyScriptFieldInitializers(const Entity srcEntity, const Entity dstEntity) 
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(srcEntity.HasComponent<ScriptComponent>(), "Source entity does not have a ScriptComponent!");
		KBRAssert(dstEntity.HasComponent<ScriptComponent>(), "Destination entity does not have a ScriptComponent!");

		const auto& srcClassNames = srcEntity.GetComponent<ScriptComponent>().ClassNames;
		const auto& dstClassNames = dstEntity.GetComponent<ScriptComponent>().ClassNames;

		for (const std::string& className : dstClassNames)
		{
			if (std::ranges::find(srcClassNames, className) == srcClassNames.end())
				continue;

			/// A scene may reference a script whose assembly failed to load. Copying
			/// must not throw in that case, otherwise Play/Simulate would fail.
			if (!ClassExists(className))
				continue;

			CreateScriptFieldInitializers(dstEntity, className);

			const auto& srcInitializers = GetScriptFieldInitializerMap(srcEntity, className);
			auto& dstInitializers = GetScriptFieldInitializerMap(dstEntity, className);
			dstInitializers = srcInitializers;
		}
	}

	const std::unordered_map<std::string, Ref<ScriptClass>>& ScriptEngine::GetEntityClasses()
	{
		return s_ScriptData->EntityClasses;
	}

	std::unordered_map<std::string, ScriptFieldInitializer>& ScriptEngine::GetScriptFieldInitializerMap(const Entity entity, const std::string& className)
	{
		const UUID entityID = entity.GetUUID();
		auto& classInitializers = s_ScriptData->EntityFieldInitializers[entityID];
		if (!classInitializers.contains(className))
		{
			const std::string_view entityName = entity.GetName();
			Log::CoreTrace("No field initializers found for entity {} and script {}"sv, entityName, className);

			return classInitializers[className];
		}

		return classInitializers.at(className);
	}

	Ref<ScriptInstance> ScriptEngine::GetEntityInstance(const UUID entityID, const std::string& className)
	{
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return nullptr;

		const auto instanceIt = instancesIt->second.find(className);
		if (instanceIt == instancesIt->second.end())
			return nullptr;

		return instanceIt->second;
	}

	const std::unordered_map<std::string, Ref<ScriptInstance>>* ScriptEngine::GetEntityInstances(const UUID entityID)
	{
		const auto instancesIt = s_ScriptData->EntityInstances.find(entityID);
		if (instancesIt == s_ScriptData->EntityInstances.end())
			return nullptr;

		return &instancesIt->second;
	}

	const std::weak_ptr<Scene>& ScriptEngine::GetSceneContext()
	{
		return s_ScriptData->SceneContext;
	}

	bool ScriptEngine::CreateManagedInstance(const uint64_t entityID, const std::string& className)
	{
		KBRAssert(s_ScriptData->ManagedCreateInstance != nullptr, "ManagedCreateInstance function pointer is null!");

		return s_ScriptData->ManagedCreateInstance(entityID, className.c_str()) != 0;
	}

	void ScriptEngine::DestroyManagedInstance(const uint64_t entityID, const std::string& className)
	{
		KBRAssert(s_ScriptData->ManagedDestroyInstance != nullptr, "ManagedDestroyInstance function pointer is null!");
		
		s_ScriptData->ManagedDestroyInstance(entityID, className.c_str());
	}

	bool ScriptEngine::InvokeManagedOnCreate(const uint64_t entityID, const std::string& className)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnCreate != nullptr, "ManagedInvokeOnCreate function pointer is null!");

		return s_ScriptData->ManagedInvokeOnCreate(entityID, className.c_str()) != 0;
	}

	bool ScriptEngine::InvokeManagedOnUpdate(const uint64_t entityID, const std::string& className, const float deltaTime)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnUpdate != nullptr, "ManagedInvokeOnUpdate function pointer is null!");
		
		return s_ScriptData->ManagedInvokeOnUpdate(entityID, className.c_str(), deltaTime) != 0;
	}

	bool ScriptEngine::InvokeManagedOnPauseUpdate(const uint64_t entityID, const std::string& className, const float deltaTime)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnPauseUpdate != nullptr, "ManagedInvokeOnPauseUpdate function pointer is null!");

		return s_ScriptData->ManagedInvokeOnPauseUpdate(entityID, className.c_str(), deltaTime) != 0;
	}

	bool ScriptEngine::InvokeManagedOnCollisionEnter(const uint64_t entityID, const std::string& className, const CollisionEvent& event)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnCollisionEnter != nullptr, "ManagedInvokeOnCollisionEnter function pointer is null!");

		const ScriptCollisionPayload payload = BuildScriptCollisionPayload(entityID, event);
		return s_ScriptData->ManagedInvokeOnCollisionEnter(entityID, className.c_str(), &payload) != 0;
	}

	bool ScriptEngine::InvokeManagedOnCollisionPersist(const uint64_t entityID, const std::string& className, const CollisionEvent& event)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnCollisionPersist != nullptr, "ManagedInvokeOnCollisionPersist function pointer is null!");

		const ScriptCollisionPayload payload = BuildScriptCollisionPayload(entityID, event);
		return s_ScriptData->ManagedInvokeOnCollisionPersist(entityID, className.c_str(), &payload) != 0;
	}

	bool ScriptEngine::InvokeManagedOnCollisionExit(const uint64_t entityID, const std::string& className, const CollisionEvent& event)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnCollisionExit != nullptr, "ManagedInvokeOnCollisionExit function pointer is null!");

		const ScriptCollisionPayload payload = BuildScriptCollisionPayload(entityID, event);
		return s_ScriptData->ManagedInvokeOnCollisionExit(entityID, className.c_str(), &payload) != 0;
	}

	bool ScriptEngine::InvokeManagedOnAnimationEvent(const uint64_t entityID, const std::string& className,
	                                                 const DispatchedAnimationEvent& event)
	{
		KBRAssert(s_ScriptData->ManagedInvokeOnAnimationEvent != nullptr,
		          "ManagedInvokeOnAnimationEvent function pointer is null!");

		if (!event.Clip || !event.Event)
			return false;

		// The event and its parameters live in the clip for the duration of this synchronous call,
		// so the raw pointers remain valid while the managed side marshals them.
		std::vector<ScriptAnimationEventParameterPayload> parameterPayloads;
		parameterPayloads.reserve(event.Event->Parameters.size());
		for (const AnimationEventParameter& parameter : event.Event->Parameters)
		{
			parameterPayloads.push_back({
				.Name = parameter.Name.c_str(),
				.StringValue = parameter.StringValue.c_str(),
				.AssetValue = parameter.AssetValue,
				.VectorX = parameter.VectorValue.x,
				.VectorY = parameter.VectorValue.y,
				.VectorZ = parameter.VectorValue.z,
				.FloatValue = parameter.FloatValue,
				.IntValue = parameter.IntValue,
				.Type = static_cast<uint8_t>(parameter.Type),
				.BoolValue = parameter.BoolValue ? static_cast<uint8_t>(1) : static_cast<uint8_t>(0),
			});
		}

		const ScriptAnimationEventPayload payload{
			.Name = event.Event->Name.c_str(),
			.Payload = event.Event->Payload.c_str(),
			.ClipName = event.Clip->GetName().c_str(),
			.Time = event.Time,
			.Duration = event.Event->Duration,
			.Weight = event.Weight,
			.Phase = static_cast<uint8_t>(event.Phase),
			.Flags = event.Event->Flags,
			.Parameters = parameterPayloads.empty() ? nullptr : parameterPayloads.data(),
			.ParameterCount = static_cast<uint32_t>(parameterPayloads.size()),
		};

		return s_ScriptData->ManagedInvokeOnAnimationEvent(entityID, className.c_str(), &payload) != 0;
	}

	namespace
	{
		template<typename Callback>
		bool ReadManagedJson(Callback&& callback, std::string& outJson)
		{
			constexpr size_t maxJsonSize = 16 * 1024 * 1024;

			std::string buffer(4096, '\0');
			int required = callback(buffer.data(), static_cast<int>(buffer.size()));
			if (required <= 0)
				return false;

			if (static_cast<size_t>(required) + 1 > buffer.size())
			{
				if (static_cast<size_t>(required) > maxJsonSize)
				{
					Log::CoreError("Managed script field JSON is too large ({} bytes)", required);
					return false;
				}

				buffer.assign(static_cast<size_t>(required) + 1, '\0');
				required = callback(buffer.data(), static_cast<int>(buffer.size()));
				if (required <= 0)
					return false;
			}

			outJson.assign(buffer.data(), static_cast<size_t>(required));
			return true;
		}
	}

	bool ScriptEngine::GetManagedClassSchema(const std::string& className, std::string& outJson)
	{
		outJson.clear();
		if (s_ScriptData == nullptr || s_ScriptData->ManagedGetClassSchema == nullptr)
			return false;

		return ReadManagedJson([&](void* buffer, const int size)
		{
			return s_ScriptData->ManagedGetClassSchema(className.c_str(), buffer, size);
		}, outJson);
	}

	bool ScriptEngine::GetManagedFieldValueJson(const uint64_t entityID, const std::string& className,
		const std::string& fieldName, std::string& outJson)
	{
		outJson.clear();
		if (s_ScriptData == nullptr || s_ScriptData->ManagedGetFieldValueJson == nullptr)
			return false;

		return ReadManagedJson([&](void* buffer, const int size)
		{
			return s_ScriptData->ManagedGetFieldValueJson(
				entityID, className.c_str(), fieldName.c_str(), buffer, size);
		}, outJson);
	}

	bool ScriptEngine::SetManagedFieldValueJson(const uint64_t entityID, const std::string& className,
		const std::string& fieldName, const std::string_view json)
	{
		if (s_ScriptData == nullptr || s_ScriptData->ManagedSetFieldValueJson == nullptr)
			return false;

		return s_ScriptData->ManagedSetFieldValueJson(
			entityID, className.c_str(), fieldName.c_str(),
			const_cast<char*>(json.data()), static_cast<int>(json.size())) != 0;
	}

	bool ScriptEngine::GetManagedFieldDefaultValueJson(const std::string& className,
		const std::string& fieldName, std::string& outJson)
	{
		outJson.clear();
		if (s_ScriptData == nullptr || s_ScriptData->ManagedGetDefaultFieldValueJson == nullptr)
			return false;

		return ReadManagedJson([&](void* buffer, const int size)
		{
			return s_ScriptData->ManagedGetDefaultFieldValueJson(
				className.c_str(), fieldName.c_str(), buffer, size);
		}, outJson);
	}

	bool ScriptEngine::GetManagedTypeDefaultValueJson(const std::string& typeName, std::string& outJson)
	{
		outJson.clear();
		if (s_ScriptData == nullptr || s_ScriptData->ManagedGetDefaultValueJson == nullptr)
			return false;

		return ReadManagedJson([&](void* buffer, const int size)
		{
			return s_ScriptData->ManagedGetDefaultValueJson(typeName.c_str(), buffer, size);
		}, outJson);
	}

	bool ScriptEngine::GetManagedFieldValue(const uint64_t entityID, const std::string& className, const std::string& fieldName, void* outValue, const int bufferSize)
	{
		KBRAssert(s_ScriptData->ManagedGetFieldValue != nullptr, "ManagedGetFieldValue function pointer is null!");

		return s_ScriptData->ManagedGetFieldValue(entityID, className.c_str(), fieldName.c_str(), outValue, bufferSize) != 0;
	}

	bool ScriptEngine::SetManagedFieldValue(const uint64_t entityID, const std::string& className, const std::string& fieldName, void* value, const int valueSize)
	{
		KBRAssert(s_ScriptData->ManagedSetFieldValue != nullptr, "ManagedSetFieldValue function pointer is null!");

		return s_ScriptData->ManagedSetFieldValue(entityID, className.c_str(), fieldName.c_str(), value, valueSize) != 0;
	}

	bool ScriptEngine::GetManagedFieldDefaultValue(const std::string& className, const std::string& fieldName, void* outValue, const int bufferSize)
	{
		if (s_ScriptData == nullptr || s_ScriptData->ManagedGetDefaultFieldValue == nullptr)
			return false;

		return s_ScriptData->ManagedGetDefaultFieldValue(className.c_str(), fieldName.c_str(), outValue, bufferSize) != 0;
	}

	void ScriptEngine::SetManagedNativeCallbacks(void* callbackTable)
	{
		KBRAssert(s_ScriptData->ManagedSetNativeCallbacks != nullptr, "ManagedSetNativeCallbacks function pointer is null!");

		s_ScriptData->ManagedSetNativeCallbacks(callbackTable);
	}

	void ScriptEngine::InitDotNet()
	{
		if (!LoadHostFxr())
		{
			KBRAssert(false, "Failed to load hostfxr");
			return;
		}

		Log::CoreInfo("Successfully loaded .NET hostfxr");
	}

	void ScriptEngine::ShutdownDotNet()
	{
		if (s_ScriptData->HostContext)
		{
			s_ScriptData->CloseFn(s_ScriptData->HostContext);
			s_ScriptData->HostContext = nullptr;
		}
	}

	void ScriptEngine::LoadAssembly(const std::filesystem::path& assemblyPath)
	{
		KBR_TRACY_FUNCTION();

		s_ScriptData->CoreAssemblyPath = assemblyPath;

		/// Derive the runtime config path from the assembly path
		std::filesystem::path runtimeConfigPath = assemblyPath;
		runtimeConfigPath.replace_extension("");
		runtimeConfigPath = runtimeConfigPath.string() + ".runtimeconfig.json";
		s_ScriptData->RuntimeConfigPath = runtimeConfigPath;

		if (!std::filesystem::exists(runtimeConfigPath))
		{
			Log::CoreError("Runtime config not found: {}", runtimeConfigPath);
			KBRAssert(false, "Runtime config not found!");
			return;
		}

		/// Close any existing host context before reinitializing
		if (s_ScriptData->HostContext)
		{
			s_ScriptData->CloseFn(s_ScriptData->HostContext);
			s_ScriptData->HostContext = nullptr;
		}

		/// Initialize the .NET runtime with the runtime config
		const dotnet_string configPath = ToDotNetString(runtimeConfigPath.string());
		int rc = s_ScriptData->InitForConfigFn(configPath.c_str(), nullptr, &s_ScriptData->HostContext);
		if (rc != 0 && rc != 1) // 0 = success, 1 = already initialized (secondary context)
		{
			Log::CoreError("Failed to initialize .NET runtime. Error: 0x{:x}", rc);
			KBRAssert(false, "Failed to initialize .NET runtime!");
			return;
		}

		/// Get the load_assembly_and_get_function_pointer delegate
		rc = s_ScriptData->GetDelegateFn(
			s_ScriptData->HostContext,
			hdt_load_assembly_and_get_function_pointer,
			reinterpret_cast<void**>(&s_ScriptData->LoadAssemblyFn));

		if (rc != 0 || !s_ScriptData->LoadAssemblyFn)
		{
			Log::CoreError("Failed to get load_assembly_and_get_function_pointer delegate. Error: 0x{:x}", rc);
			KBRAssert(false, "Failed to get .NET runtime delegate!");
			return;
		}

		/// Load managed function pointers from the bridge
		LoadManagedFunctions();

		Log::CoreInfo("Successfully loaded .NET assembly: {}", assemblyPath);
	}

	void ScriptEngine::LoadAssemblyClasses()
	{
		KBR_TRACY_FUNCTION();

		s_ScriptData->EntityClasses.clear();

		if (!s_ScriptData->LoadAssemblyClasses)
		{
			Log::CoreError("LoadAssemblyClasses managed function not loaded!");
			return;
		}

		const std::string assemblyPath = s_ScriptData->CoreAssemblyPath.string();
		const std::string userAssemblyPath = s_ScriptData->UserAssemblyPath.string();
		const int result = s_ScriptData->LoadAssemblyClasses(assemblyPath.c_str(), userAssemblyPath.c_str());
		if (!result)
		{
			Log::CoreError("Failed to load assembly classes from {}", assemblyPath);
			return;
		}

		/// Enumerate discovered classes and build ScriptClass objects
		constexpr int maxNames = 256;
		constexpr int bufferSize = 512;

		char nameBuffers[maxNames][bufferSize] = {};
		void* namePtrs[maxNames];
		for (int i = 0; i < maxNames; i++)
			namePtrs[i] = nameBuffers[i];

		const int classCount = s_ScriptData->ManagedGetEntityClassNames(namePtrs, maxNames, bufferSize);

		for (int i = 0; i < classCount; i++)
		{
			std::string fullName = nameBuffers[i];
			Log::CoreTrace("Loaded C# class: {}", fullName);

			/// Parse namespace and class name from full name (e.g. "Kerberos.Player" -> ns="Kerberos", name="Player")
			std::string nameSpace;
			std::string className;
			const size_t lastDot = fullName.rfind('.');
			if (lastDot != std::string::npos)
			{
				nameSpace = fullName.substr(0, lastDot);
				className = fullName.substr(lastDot + 1);
			}
			else
			{
				className = fullName;
			}

			const Ref<ScriptClass> scriptClass = CreateRef<ScriptClass>(nameSpace, className, fullName);
			s_ScriptData->EntityClasses[fullName] = scriptClass;

			/// Query the recursive field schema from the managed side.
			std::string schemaJson;
			std::vector<ScriptField> schemaFields;
			std::string schemaError;

			if (GetManagedClassSchema(fullName, schemaJson) &&
				ScriptFieldValue::ParseClassSchema(schemaJson, schemaFields, &schemaError))
			{
				scriptClass->m_SerializedFieldOrder.reserve(schemaFields.size());
				for (ScriptField& field : schemaFields)
				{
					Log::CoreTrace("\tPublic field: {0}, type: {1}",
						field.Name, ScriptUtils::ScriptFieldTypeToString(field.Type));

					// Hidden base fields can appear twice; keep the first entry
					// so the inspector never draws the same field twice.
					if (scriptClass->m_SerializedFields.contains(field.Name))
						continue;

					scriptClass->m_SerializedFieldOrder.push_back(field.Name);
					scriptClass->m_SerializedFields[field.Name] = std::move(field);
				}

				if (!schemaError.empty())
					Log::CoreWarn("Script class {} schema: {}", fullName, schemaError);

				continue;
			}

			/// Fallback for older managed assemblies: flat name/type buffers.
			Log::CoreWarn("Falling back to flat script field discovery for {}{}",
				fullName, schemaError.empty() ? "" : ": " + schemaError);

			constexpr int maxFields = 64;
			char fieldNameBuffers[maxFields][bufferSize] = {};
			char fieldTypeBuffers[maxFields][bufferSize] = {};
			void* fieldNamePtrs[maxFields];
			void* fieldTypePtrs[maxFields];
			for (int j = 0; j < maxFields; j++)
			{
				fieldNamePtrs[j] = fieldNameBuffers[j];
				fieldTypePtrs[j] = fieldTypeBuffers[j];
			}

			const int fieldCount = s_ScriptData->ManagedGetFields(fullName.c_str(), fieldNamePtrs, fieldTypePtrs, maxFields, bufferSize);
			for (int j = 0; j < fieldCount; j++)
			{
				const std::string fieldName = fieldNameBuffers[j];
				const std::string fieldTypeName = fieldTypeBuffers[j];

				Log::CoreTrace("\tPublic field: {0}, type: {1}", fieldName, fieldTypeName);

				const ScriptFieldType fieldType = ScriptUtils::DotNetTypeToScriptFieldType(fieldTypeName);
				ScriptField fieldInfo;
				fieldInfo.Name = fieldName;
				fieldInfo.Type = fieldType;
				fieldInfo.Signature = std::string(ScriptUtils::ScriptFieldTypeToString(fieldType));

				scriptClass->m_SerializedFieldOrder.push_back(fieldName);
				scriptClass->m_SerializedFields[fieldName] = std::move(fieldInfo);
			}
		}

		/// Register the Entity base class reference
		s_ScriptData->EntityClass = ScriptClass("Kerberos.Scene", "Entity", "Kerberos.Scene.Entity");
	}

	template<typename T>
	T ScriptEngine::LoadManagedFunction(const char* typeName, const char* methodName)
	{
		KBR_TRACY_FUNCTION();

		T fn = nullptr;
		const dotnet_string assemblyPath = ToDotNetString(s_ScriptData->CoreAssemblyPath.string());
		const dotnet_string type = ToDotNetString(typeName);
		const dotnet_string method = ToDotNetString(methodName);

		int rc = s_ScriptData->LoadAssemblyFn(
			assemblyPath.c_str(),
			type.c_str(),
			method.c_str(),
			UNMANAGEDCALLERSONLY_METHOD,
			nullptr,
			reinterpret_cast<void**>(&fn));

		if (rc != 0)
		{
			KBRAssert(false, "Failed to load managed function {}.{}. Error: 0x{:x}", typeName, methodName, rc);
			Log::CoreError("Failed to load managed function {}.{}. Error: 0x{:x}", typeName, methodName, rc);
		}

		return fn;
	}

	void ScriptEngine::LoadManagedFunctions()
	{
		KBR_TRACY_FUNCTION();

		const char* glueType = "Kerberos.ScriptGlue, KerberosScriptCoreLib";
		const char* callbacksType = "Kerberos.InternalCalls, KerberosScriptCoreLib";

		s_ScriptData->LoadAssemblyClasses = LoadManagedFunction<ManagedLoadAssemblyClassesFn>(glueType, "LoadAssemblyClasses");
		s_ScriptData->ManagedClassExists = LoadManagedFunction<ManagedClassExistsFn>(glueType, "ClassExists");
		s_ScriptData->ManagedCreateInstance = LoadManagedFunction<ManagedCreateInstanceFn>(glueType, "CreateInstance");
		s_ScriptData->ManagedDestroyInstance = LoadManagedFunction<ManagedDestroyInstanceFn>(glueType, "DestroyInstance");
		s_ScriptData->ManagedClearInstances = LoadManagedFunction<ManagedClearInstancesFn>(glueType, "ClearInstances");
		s_ScriptData->ManagedInvokeOnCreate = LoadManagedFunction<ManagedInvokeOnCreateFn>(glueType, "InvokeOnCreate");
		s_ScriptData->ManagedInvokeOnUpdate = LoadManagedFunction<ManagedInvokeOnUpdateFn>(glueType, "InvokeOnUpdate");
		s_ScriptData->ManagedInvokeOnPauseUpdate = LoadManagedFunction<ManagedInvokeOnPauseUpdateFn>(glueType, "InvokeOnPauseUpdate");
		s_ScriptData->ManagedInvokeOnCollisionEnter = LoadManagedFunction<ManagedInvokeOnCollisionEnterFn>(glueType, "InvokeOnCollisionEnter");
		s_ScriptData->ManagedInvokeOnCollisionPersist = LoadManagedFunction<ManagedInvokeOnCollisionPersistFn>(glueType, "InvokeOnCollisionPersist");
		s_ScriptData->ManagedInvokeOnCollisionExit = LoadManagedFunction<ManagedInvokeOnCollisionExitFn>(glueType, "InvokeOnCollisionExit");
		s_ScriptData->ManagedInvokeOnAnimationEvent = LoadManagedFunction<ManagedInvokeOnAnimationEventFn>(glueType, "InvokeOnAnimationEvent");
		s_ScriptData->ManagedGetFieldCount = LoadManagedFunction<ManagedGetFieldCountFn>(glueType, "GetClassFieldCount");
		s_ScriptData->ManagedGetFields = LoadManagedFunction<ManagedGetFieldsFn>(glueType, "GetClassFields");
		s_ScriptData->ManagedGetFieldValue = LoadManagedFunction<ManagedGetFieldValueFn>(glueType, "GetFieldValue");
		s_ScriptData->ManagedSetFieldValue = LoadManagedFunction<ManagedSetFieldValueFn>(glueType, "SetFieldValue");
		s_ScriptData->ManagedGetDefaultFieldValue = LoadManagedFunction<ManagedGetDefaultFieldValueFn>(glueType, "GetDefaultFieldValue");
		s_ScriptData->ManagedGetClassSchema = LoadManagedFunction<ManagedGetClassSchemaFn>(glueType, "GetClassSchema");
		s_ScriptData->ManagedGetFieldValueJson = LoadManagedFunction<ManagedGetFieldValueJsonFn>(glueType, "GetFieldValueJson");
		s_ScriptData->ManagedSetFieldValueJson = LoadManagedFunction<ManagedSetFieldValueJsonFn>(glueType, "SetFieldValueJson");
		s_ScriptData->ManagedGetDefaultFieldValueJson = LoadManagedFunction<ManagedGetDefaultFieldValueJsonFn>(glueType, "GetDefaultFieldValueJson");
		s_ScriptData->ManagedGetDefaultValueJson = LoadManagedFunction<ManagedGetDefaultValueJsonFn>(glueType, "GetDefaultValueJson");
		s_ScriptData->ManagedGetEntityClassCount = LoadManagedFunction<ManagedGetEntityClassCountFn>(glueType, "GetEntityClassCount");
		s_ScriptData->ManagedGetEntityClassNames = LoadManagedFunction<ManagedGetEntityClassNamesFn>(glueType, "GetEntityClassNames");
		s_ScriptData->ManagedSetNativeCallbacks = LoadManagedFunction<ManagedSetNativeCallbacksFn>(callbacksType, "SetNativeCallbacks");
	}

	static std::string_view FileWatchEventToString(const filewatch::Event event)
	{
		switch (event)
		{
			case filewatch::Event::added: return "added"sv;
			case filewatch::Event::removed: return "removed"sv;
			case filewatch::Event::modified: return "modified"sv;
			case filewatch::Event::renamed_old: return "renamed old"sv;
			case filewatch::Event::renamed_new: return "renamed new"sv;
		}

		KBRAssert(false, "Unknown filewatch::Event");
		return "Unknown"sv;
	}

	void ScriptEngine::OnAssemblyFileChanged(const std::string& path, const filewatch::Event changeType)
	{
		KBR_TRACY_FUNCTION();

		const std::string extension = std::filesystem::path(path).extension().string();
		if (extension == ".dll") {
			Log::CoreInfo("Assembly file {0}: {1}", FileWatchEventToString(changeType), path);
			Application::Get().SubmitToMainThreadQueue([]() {
				ReloadAssembly();
			});
		}
	}

	void ScriptEngine::OnUserScriptFileChanged(const std::string& path, const filewatch::Event changeType)
	{
		KBR_TRACY_FUNCTION();

		const std::filesystem::path changedPath(path);
		if (IsInScriptBuildOutput(changedPath))
			return;

		const std::string extension = changedPath.extension().string();
		if (extension != ".cs" && extension != ".csproj")
			return;

		Log::CoreInfo("User script {0}: {1}", FileWatchEventToString(changeType), path);
		Application::Get().SubmitToMainThreadQueue([]() {
			if (BuildUserAssembly())
				ReloadAssembly();
		});
	}
}