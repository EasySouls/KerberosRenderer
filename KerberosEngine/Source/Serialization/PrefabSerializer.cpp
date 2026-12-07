#include "PrefabSerializer.hpp"

#include "Profiling/Profilers.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Scripting/ScriptFieldValue.hpp"
#include "Scripting/ScriptUtils.hpp"
#include "Serialization/SceneSerializer.hpp"
#include "Serialization/ScriptFieldSerializer.hpp"

#include <glm/glm.hpp>
#include <yaml-cpp/yaml.h>

#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

import Kerberos;

namespace Kerberos
{
	namespace
	{
		constexpr uint32_t AuthoredPrefabVersion = 2;

		void ReadVec3(const YAML::Node& node, glm::vec3& value)
		{
			if (!node) return;
			const auto v = node.as<std::vector<float>>();
			if (v.size() >= 3) value = glm::vec3(v[0], v[1], v[2]);
		}

		void WriteHandle(YAML::Emitter& out, const char* key, const AssetHandle handle)
		{
			out << YAML::Key << key << YAML::Value << static_cast<uint64_t>(handle);
		}

		uint64_t ReadU64(const YAML::Node& node, const uint64_t fallback = 0)
		{
			return node && node.IsScalar() ? node.as<uint64_t>(fallback) : fallback;
		}

		bool IsAuthoredDocument(const YAML::Node& root)
		{
			if (!root["Prefab"])
				return false;

			const YAML::Node prefab = root["Prefab"];
			return prefab["Version"] && prefab["Version"].as<uint32_t>(1) >= AuthoredPrefabVersion;
		}

		void RemapU64IfInternal(YAML::Node node, const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			if (!node || !node.IsScalar())
				return;

			const uint64_t value = node.as<uint64_t>(0);
			if (const auto it = remap.find(value); it != remap.end())
				node = it->second;
		}

		void RemapU64SequenceIfInternal(YAML::Node sequence,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			if (!sequence || !sequence.IsSequence())
				return;

			for (const auto element : sequence)
				RemapU64IfInternal(static_cast<YAML::Node>(element), remap);
		}

		void RemapEntityHierarchy(YAML::Node entity, const bool isRoot,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			YAML::Node hierarchy = entity["HierarchyComponent"];
			if (!hierarchy)
				return;

			if (isRoot)
			{
				hierarchy["Parent"] = 0;
			}
			else
			{
				const uint64_t parent = ReadU64(hierarchy["Parent"]);
				if (const auto it = remap.find(parent); it != remap.end())
					hierarchy["Parent"] = it->second;
			}

			YAML::Node children = hierarchy["Children"];
			if (!children || !children.IsSequence())
				return;

			YAML::Node remappedChildren(YAML::NodeType::Sequence);
			for (auto child : children)
			{
				const uint64_t childID = ReadU64(child);
				if (const auto it = remap.find(childID); it != remap.end())
					remappedChildren.push_back(it->second);
			}

			hierarchy["Children"] = remappedChildren;
		}

		void RemapScriptValue(ScriptValue& value, const ScriptTypeInfo& type,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			switch (type.Type)
			{
			case ScriptFieldType::EntityRef:
				if (const auto it = remap.find(value.UIntValue); it != remap.end())
					value.UIntValue = it->second;
				break;
			case ScriptFieldType::Array:
				if (type.Element)
				{
					for (ScriptValue& element : value.Elements)
						RemapScriptValue(element, *type.Element, remap);
				}
				break;
			case ScriptFieldType::Dictionary:
				if (type.Key)
				{
					for (ScriptValue& key : value.Keys)
						RemapScriptValue(key, *type.Key, remap);
				}
				if (type.Value)
				{
					for (ScriptValue& entry : value.Values)
						RemapScriptValue(entry, *type.Value, remap);
				}
				break;
			case ScriptFieldType::Struct:
				for (size_t i = 0; i < value.MemberValues.size() && i < type.Members.size(); ++i)
				{
					if (type.Members[i].second)
						RemapScriptValue(value.MemberValues[i], *type.Members[i].second, remap);
				}
				break;
			default:
				break;
			}
		}

		void RemapComplexScriptField(YAML::Node fieldNode, const std::string& className,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			if (!ScriptEngine::IsInitialized())
				return;

			const std::string fieldName = fieldNode["Name"]
				? fieldNode["Name"].as<std::string>("") : std::string{};
			if (fieldName.empty())
				return;

			const auto& classes = ScriptEngine::GetEntityClasses();
			const auto classIt = classes.find(className);
			if (classIt == classes.end() || !classIt->second)
				return;

			const auto& fields = classIt->second->GetSerializedFields();
			const auto fieldIt = fields.find(fieldName);
			if (fieldIt == fields.end() || !fieldIt->second.TypeInfo)
				return;

			YAML::Node data = fieldNode["Data"];
			if (!data || !data.IsScalar())
				return;

			ScriptValue value;
			if (!ScriptFieldValue::ParseValue(data.as<std::string>(), *fieldIt->second.TypeInfo, value))
				return;

			RemapScriptValue(value, *fieldIt->second.TypeInfo, remap);
			fieldNode["Data"] = ScriptFieldValue::WriteValueJson(value, *fieldIt->second.TypeInfo);
		}

		void RemapScriptComponent(YAML::Node entity,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			YAML::Node scriptComponent = entity["ScriptComponent"];
			if (!scriptComponent)
				return;

			YAML::Node scripts = scriptComponent["Scripts"];
			if (!scripts || !scripts.IsSequence())
				return;

			for (auto script : scripts)
			{
				const std::string className = script["ClassName"]
					? script["ClassName"].as<std::string>("") : std::string{};

				YAML::Node scriptFields = script["ScriptFields"];
				if (!scriptFields || !scriptFields.IsSequence())
					continue;

				for (auto field : scriptFields)
				{
					const std::string type = field["Type"]
						? field["Type"].as<std::string>("") : std::string{};

					if (type == "EntityRef")
					{
						RemapU64IfInternal(field["Data"], remap);
					}
					else if (type == "Array" || type == "Dictionary" || type == "Struct")
					{
						RemapComplexScriptField(field, className, remap);
					}
				}
			}
		}

		void RemapEntityReferences(YAML::Node entity, const bool isRoot,
			const std::unordered_map<uint64_t, uint64_t>& remap)
		{
			RemapEntityHierarchy(entity, isRoot, remap);

			if (YAML::Node skinnedMesh = entity["SkinnedMeshComponent"])
				RemapU64IfInternal(skinnedMesh["SkeletonEntity"], remap);
			if (YAML::Node animator = entity["AnimatorComponent"])
				RemapU64IfInternal(animator["SkeletonEntity"], remap);
			if (YAML::Node ragdoll = entity["RagdollComponent"])
				RemapU64IfInternal(ragdoll["SkeletonEntity"], remap);
			if (YAML::Node socket = entity["SocketComponent"])
				RemapU64IfInternal(socket["SkeletonEntity"], remap);
			if (YAML::Node interactor = entity["GrassInteractorComponent"])
				RemapU64IfInternal(interactor["RigidbodyEntity"], remap);
			if (YAML::Node skeleton = entity["SkeletonComponent"])
				RemapU64SequenceIfInternal(skeleton["JointEntities"], remap);

			if (YAML::Node blackboard = entity["AIBlackboardComponent"])
			{
				YAML::Node values = blackboard["Values"];
				if (values && values.IsSequence())
				{
					for (auto entry : values)
					{
						if (entry["Type"] && entry["Type"].as<std::string>("") == "Entity")
							RemapU64IfInternal(entry["Value"], remap);
					}
				}
			}

			RemapScriptComponent(entity, remap);
		}

		void StripPrefabInstanceComponents(YAML::Node entitiesNode)
		{
			for (auto entity : entitiesNode)
			{
				if (entity["PrefabInstanceComponent"])
					entity.remove("PrefabInstanceComponent");
			}
		}
	}

	bool PrefabSerializer::SerializePrefab(const Ref<Prefab>& prefab, const std::filesystem::path& filepath)
	{
		KBR_TRACY_FUNCTION();

		if (!prefab) 
		{
            return false;
        }

		YAML::Emitter out;
		out << YAML::BeginMap << YAML::Key << "Prefab" << YAML::Value << YAML::BeginMap;
		out << YAML::Key << "Name" << YAML::Value << YAML::DoubleQuoted << prefab->Name;
		out << YAML::Key << "RootLocalIndex" << YAML::Value << prefab->RootLocalIndex;
		out << YAML::EndMap << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;
		for (size_t i = 0; i < prefab->Entities.size(); ++i)
		{
			const auto& e = prefab->Entities[i];
			const auto index = e.LocalIndex == InvalidPrefabLocalIndex ? static_cast<PrefabLocalIndex>(i) : e.LocalIndex;
			out << YAML::BeginMap << YAML::Key << "LocalIndex" << YAML::Value << index;
            out << YAML::Key << "Name" << YAML::Value << YAML::DoubleQuoted << (e.Name.empty() ? e.Tag : e.Name);
			out << YAML::Key << "ParentLocalIndex" << YAML::Value << e.ParentLocalIndex;
			out << YAML::Key << "Children" << YAML::Value << YAML::Flow << YAML::BeginSeq;

			for (auto child : e.Children) 
			{
				out << child;
			}

			out << YAML::EndSeq;

			auto writeVec = [&out](const char* key, const glm::vec3& v) {
				out << YAML::Key << key << YAML::Value << YAML::Flow << YAML::BeginSeq << v.x << v.y << v.z << YAML::EndSeq;
			};
			writeVec("Translation", e.Transform.Translation);
			writeVec("Rotation", e.Transform.Rotation);
			writeVec("Scale", e.Transform.Scale);
			if (e.JointIndex)
				out << YAML::Key << "JointIndex" << YAML::Value << *e.JointIndex;
			if (e.Skin)
			{
				out << YAML::Key << "Skin" << YAML::Value << YAML::BeginMap;
				WriteHandle(out, "SkeletonAsset", e.Skin->SkeletonAsset);
				out << YAML::Key << "JointEntityIndices" << YAML::Value << YAML::Flow << YAML::BeginSeq;
				for (auto joint : e.Skin->JointEntityIndices) out << joint;
				out << YAML::EndSeq << YAML::EndMap;
			}
			if (e.SkinnedMesh)
			{
				out << YAML::Key << "SkinnedMesh" << YAML::Value << YAML::BeginMap;
				WriteHandle(out, "MeshAsset", e.SkinnedMesh->MeshAsset);
				WriteHandle(out, "SkeletonAsset", e.SkinnedMesh->SkeletonAsset);
				WriteHandle(out, "MaterialAsset", e.SkinnedMesh->MaterialAsset);
				WriteHandle(out, "SkeletonEntity", e.SkinnedMesh->SkeletonEntityID);
				out << YAML::Key << "SkeletonEntityLocalIndex" << YAML::Value << e.SkinnedMesh->SkeletonEntityLocalIndex
					<< YAML::Key << "Visible" << YAML::Value << e.SkinnedMesh->Visible
					<< YAML::Key << "CastShadows" << YAML::Value << e.SkinnedMesh->CastShadows << YAML::EndMap;
			}
			if (e.Animator)
			{
				out << YAML::Key << "Animator" << YAML::Value << YAML::BeginMap;
				WriteHandle(out, "SkeletonEntity", e.Animator->SkeletonEntityID);
				out << YAML::Key << "SkeletonEntityLocalIndex" << YAML::Value << e.Animator->SkeletonEntityLocalIndex;
				out << YAML::Key << "AnimationClips" << YAML::Value << YAML::Flow << YAML::BeginSeq;
				for (const auto& clip : e.Animator->Clips) {
					out << clip;
				}
				out << YAML::EndSeq;
				out << YAML::Key << "ActiveClip" << YAML::Value << e.Animator->ActiveClip;
				out << YAML::Key << "PlaybackSpeed" << YAML::Value << e.Animator->PlaybackSpeed
					<< YAML::Key << "Loop" << YAML::Value << e.Animator->Loop
					<< YAML::Key << "AutoPlay" << YAML::Value << e.Animator->AutoPlay << YAML::EndMap;
			}
			if (e.RigidBody)
			{
				out << YAML::Key << "RigidBody" << YAML::Value << YAML::BeginMap
					<< YAML::Key << "Type" << YAML::Value << static_cast<int>(e.RigidBody->Type)
					<< YAML::Key << "Mass" << YAML::Value << e.RigidBody->Mass
					<< YAML::Key << "UseGravity" << YAML::Value << e.RigidBody->UseGravity
					<< YAML::EndMap;
			}
			if (!e.Scripts.empty())
			{
				out << YAML::Key << "Scripts" << YAML::Value << YAML::BeginSeq;
				for (const auto& script : e.Scripts)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "ClassName" << YAML::Value << script.ClassName;
					out << YAML::Key << "ScriptFields" << YAML::Value << YAML::BeginSeq;
					for (const auto& field : script.FieldInitializers)
					{
						out << YAML::BeginMap;
						out << YAML::Key << "Name" << YAML::Value << field.Field.Name;
						out << YAML::Key << "Type" << YAML::Value
							<< ScriptUtils::ScriptFieldTypeToString(field.Field.Type);
						ScriptFieldSerializer::Serialize(out, field);
						out << YAML::EndMap;
					}
					out << YAML::EndSeq;
					out << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}
			out << YAML::Key << "HasStaticMesh" << YAML::Value << e.HasStaticMesh 
				<< YAML::Key << "MeshAssetPath" << YAML::Value << YAML::DoubleQuoted << e.MeshAssetPath
				<< YAML::Key << "MaterialAssetPath" << YAML::Value << YAML::DoubleQuoted << e.MaterialAssetPath
				<< YAML::EndMap;
		}
		out << YAML::EndSeq << YAML::EndMap;
		std::ofstream file(filepath);
		if (!file) 
		{
			return false;
		}
		file << out.c_str();
		return true;
	}

	bool PrefabSerializer::SerializePrefabFromEntity(const Ref<Scene>& scene, const Entity& entity,
		const std::filesystem::path& filepath, const std::string& name, const AssetHandle basePrefab)
	{
		KBR_TRACY_FUNCTION();

		if (!scene || !entity)
			return false;

		const std::string subtree = SceneSerializer::SerializeEntitySubtree(scene, entity);
		if (subtree.empty())
			return false;

		YAML::Node blob;
		try
		{
			blob = YAML::Load(subtree);
		}
		catch (const YAML::Exception& e)
		{
			Log::CoreError("Failed to serialize prefab '{}': {}", filepath.string(), e.what());
			return false;
		}

		if (!blob["Root"] || !blob["Entities"])
			return false;

		const uint64_t rootID = ReadU64(blob["Root"]);
		YAML::Node entities = blob["Entities"];

		StripPrefabInstanceComponents(entities);

		for (auto entityNode : entities)
		{
			if (ReadU64(entityNode["Entity"]) != rootID)
				continue;

			if (YAML::Node hierarchy = entityNode["HierarchyComponent"])
				hierarchy["Parent"] = 0;
		}

		YAML::Node document(YAML::NodeType::Map);
		YAML::Node header(YAML::NodeType::Map);
		header["Version"] = AuthoredPrefabVersion;
		header["Name"] = name.empty() ? filepath.stem().string() : name;
		header["RootEntity"] = rootID;
		if (basePrefab.IsValid())
			header["BasePrefab"] = static_cast<uint64_t>(basePrefab);

		document["Prefab"] = header;
		document["Entities"] = entities;

		YAML::Emitter out;
		out << document;

		std::error_code ec;
		if (!filepath.parent_path().empty())
			std::filesystem::create_directories(filepath.parent_path(), ec);

		std::ofstream file(filepath);
		if (!file)
			return false;

		file << out.c_str();
		return true;
	}

	bool PrefabSerializer::ValidatePrefab(const std::filesystem::path& filepath, std::string* error)
	{
		YAML::Node root;
		try
		{
			root = YAML::LoadFile(filepath.string());
		}
		catch (const YAML::Exception& e)
		{
			if (error)
				*error = e.what();
			return false;
		}

		if (!root["Prefab"] || !root["Entities"] || !root["Entities"].IsSequence())
		{
			if (error)
				*error = "Prefab document is missing the Prefab or Entities section.";
			return false;
		}

		if (!IsAuthoredDocument(root))
			return true;

		const uint64_t rootID = ReadU64(root["Prefab"]["RootEntity"]);
		if (rootID == 0)
		{
			if (error)
				*error = "Authored prefab is missing RootEntity.";
			return false;
		}

		std::unordered_set<uint64_t> ids;
		for (const auto& entity : root["Entities"])
		{
			const uint64_t id = ReadU64(entity["Entity"]);
			if (id == 0)
			{
				if (error)
					*error = "Authored prefab contains an entity without a UUID.";
				return false;
			}
			if (!ids.insert(id).second)
			{
				if (error)
					*error = "Authored prefab contains duplicate entity UUIDs.";
				return false;
			}
		}

		if (!ids.contains(rootID))
		{
			if (error)
				*error = "Authored prefab RootEntity does not exist in Entities.";
			return false;
		}

		for (const auto& entity : root["Entities"])
		{
			YAML::Node hierarchy = entity["HierarchyComponent"];
			if (!hierarchy)
				continue;

			const uint64_t parent = ReadU64(hierarchy["Parent"]);
			if (parent != 0 && !ids.contains(parent))
			{
				if (error)
					*error = "Authored prefab has a hierarchy parent outside the prefab.";
				return false;
			}
		}

		return true;
	}

	bool PrefabSerializer::BuildAuthoredInstance(const Prefab& prefab, std::string& outSubtree,
		UUID& outRootID, std::string* error)
	{
		if (prefab.AuthoredYaml.empty())
		{
			if (error)
				*error = "Prefab has no authored data.";
			return false;
		}

		YAML::Node document;
		try
		{
			document = YAML::Load(prefab.AuthoredYaml);
		}
		catch (const YAML::Exception& e)
		{
			if (error)
				*error = e.what();
			return false;
		}

		YAML::Node entities = document["Entities"];
		if (!entities || !entities.IsSequence())
		{
			if (error)
				*error = "Authored prefab has no Entities sequence.";
			return false;
		}

		const uint64_t sourceRootID = ReadU64(document["Prefab"]["RootEntity"]);
		if (sourceRootID == 0)
		{
			if (error)
				*error = "Authored prefab is missing RootEntity.";
			return false;
		}

		std::unordered_map<uint64_t, uint64_t> remap;
		remap.reserve(entities.size());
		std::unordered_set<uint64_t> used;
		for (const auto& entity : entities)
		{
			const uint64_t oldID = ReadU64(entity["Entity"]);
			if (oldID == 0)
				continue;

			uint64_t newID = 0;
			do
			{
				newID = static_cast<uint64_t>(UUID());
			} while (newID == 0 || used.contains(newID));

			used.insert(newID);
			remap[oldID] = newID;
		}

		const auto rootIt = remap.find(sourceRootID);
		if (rootIt == remap.end())
		{
			if (error)
				*error = "Authored prefab RootEntity does not exist in Entities.";
			return false;
		}

		for (auto entity : entities)
		{
			const uint64_t oldID = ReadU64(entity["Entity"]);
			const auto it = remap.find(oldID);
			if (it == remap.end())
				continue;

			entity["Entity"] = it->second;
			RemapEntityReferences(entity, oldID == sourceRootID, remap);
		}

		YAML::Node instance(YAML::NodeType::Map);
		instance["Root"] = rootIt->second;
		instance["Entities"] = entities;

		YAML::Emitter out;
		out << instance;
		outSubtree = out.c_str();
		outRootID = UUID(rootIt->second);
		return true;
	}

	Ref<Prefab> PrefabSerializer::DeserializePrefab(const std::filesystem::path& filepath)
	{
		KBR_TRACY_FUNCTION();

		if (!std::filesystem::exists(filepath))
		{
            KBRAssert("Prefab file does not exist: {}", filepath.string());
			return nullptr;
		}

		YAML::Node root;
		try 
		{ 
			root = YAML::LoadFile(filepath.string());
		}
		catch (const YAML::Exception& e) 
		{
			Log::CoreError("Prefab YAML parse failed for file {}: {}", filepath.string(), e.what()); 
			return nullptr;
		}
		if (!root["Prefab"] || !root["Entities"])
		{
			return nullptr;
		}

		auto prefab = CreateRef<Prefab>();
		const auto meta = root["Prefab"];

		if (IsAuthoredDocument(root))
		{
			prefab->Format = PrefabFormat::Authored;
			prefab->Name = meta["Name"].as<std::string>(filepath.stem().string());
			prefab->RootEntityID = UUID(ReadU64(meta["RootEntity"]));
			prefab->BasePrefab = AssetHandle(ReadU64(meta["BasePrefab"]));
			prefab->RequiresInstanceRoot = false;

			YAML::Emitter out;
			out << root;
			prefab->AuthoredYaml = out.c_str();
			return prefab;
		}

		prefab->Format = PrefabFormat::Native;
		prefab->Name = meta["Name"].as<std::string>("Untitled Prefab");
		prefab->RootLocalIndex = meta["RootLocalIndex"].as<PrefabLocalIndex>(InvalidPrefabLocalIndex);
		prefab->RootEntityID = UUID(meta["RootEntityID"].as<uint64_t>(0));

		for (const auto& n : root["Entities"])
		{
			PrefabEntityData e;
			e.LocalIndex = n["LocalIndex"].as<PrefabLocalIndex>(static_cast<PrefabLocalIndex>(prefab->Entities.size()));
			e.ID = UUID(n["ID"].as<uint64_t>(0));
			e.Name = n["Name"].as<std::string>(n["Tag"].as<std::string>("Entity"));
			e.Tag = e.Name;
			ReadVec3(n["Translation"], e.Transform.Translation);
			ReadVec3(n["Rotation"].IsDefined() ? n["Rotation"] : n["EulerRotation"], e.Transform.Rotation);
			ReadVec3(n["Scale"], e.Transform.Scale);
			e.Translation = e.Transform.Translation;
			e.EulerRotation = e.Transform.Rotation;
			if (n["JointIndex"])
				e.JointIndex = n["JointIndex"].as<uint32_t>();
			e.ParentLocalIndex = n["ParentLocalIndex"].as<PrefabLocalIndex>(InvalidPrefabLocalIndex);
			e.Parent = UUID(n["Parent"].as<uint64_t>(0));
            if (n["Children"]) 
			{
				for (const auto& c : n["Children"]) 
				{
                    if (n["ParentLocalIndex"].IsDefined() || n["LocalIndex"].IsDefined())
                        e.Children.push_back(c.as<PrefabLocalIndex>());
                    else
                        e.ChildIDs.emplace_back(c.as<uint64_t>());
                }
			}
			e.HasStaticMesh = n["HasStaticMesh"].as<bool>(false);
			e.MeshAssetPath = n["MeshAssetPath"].as<std::string>("");
			e.MaterialAssetPath = n["MaterialAssetPath"].as<std::string>("");

			if (const YAML::Node& skinNode = n["Skin"]) 
			{
				SkinComponentTemplate s;
				s.SkeletonAsset = AssetHandle(skinNode["SkeletonAsset"].as<uint64_t>(0));
				if (skinNode["JointEntityIndices"])
				{
					for (const auto& j : skinNode["JointEntityIndices"]) 
						s.JointEntityIndices.push_back(j.as<PrefabLocalIndex>());
				}
				e.Skin = s;
			}

			if (const YAML::Node& skinnedMeshNode = n["SkinnedMesh"]) 
			{
				SkinnedMeshComponentTemplate s;
				s.MeshAsset = AssetHandle(skinnedMeshNode["MeshAsset"].as<uint64_t>(0));
				s.SkeletonAsset = AssetHandle(skinnedMeshNode["SkeletonAsset"].as<uint64_t>(0));
				s.MaterialAsset = AssetHandle(skinnedMeshNode["MaterialAsset"].as<uint64_t>(0));
				s.SkeletonEntityID = UUID(skinnedMeshNode["SkeletonEntity"].as<uint64_t>(0));
				s.SkeletonEntityLocalIndex = skinnedMeshNode["SkeletonEntityLocalIndex"].as<PrefabLocalIndex>(InvalidPrefabLocalIndex);
				s.Visible = skinnedMeshNode["Visible"].as<bool>(true);
				s.CastShadows = skinnedMeshNode["CastShadows"].as<bool>(true);
				e.SkinnedMesh = s;
			}

			if (const YAML::Node& animatorNode = n["Animator"])
			{
				AnimatorComponentTemplate a;
				const YAML::Node skeletonEntityNode =
					animatorNode["SkeletonEntity"].IsDefined() ? animatorNode["SkeletonEntity"] : animatorNode["SkeletonAsset"];
				a.SkeletonEntityID = UUID(skeletonEntityNode.as<uint64_t>(UUID::Invalid()));
				a.SkeletonEntityLocalIndex = animatorNode["SkeletonEntityLocalIndex"].as<PrefabLocalIndex>(InvalidPrefabLocalIndex);
				const YAML::Node clipsNode = animatorNode["AnimationClips"].IsDefined()
					? animatorNode["AnimationClips"] : animatorNode["Clips"];
				if (clipsNode)
				{
					for (const auto& clip : clipsNode)
						a.Clips.emplace_back(AssetHandle(clip.as<uint64_t>()));
				}
				a.ActiveClip = animatorNode["ActiveClip"].as<int32_t>(-1);
				a.PlaybackSpeed = animatorNode["PlaybackSpeed"].as<float>(1.0f);
				a.Loop = animatorNode["Loop"].as<bool>(true);
				a.AutoPlay = animatorNode["AutoPlay"].as<bool>(false);
				e.Animator = a;
			}
			else if (const YAML::Node& legacyAnimationNode = n["Animation"])
			{
				// Migrate the old single-clip animation record into the animator.
				AnimatorComponentTemplate a;
				const AssetHandle clip = AssetHandle(legacyAnimationNode["AnimationAsset"].as<uint64_t>(0));
				if (clip.IsValid())
					a.Clips.push_back(clip);
				a.ActiveClip = a.Clips.empty() ? -1 : 0;
				a.PlaybackSpeed = legacyAnimationNode["PlaybackSpeed"].as<float>(1.0f);
				a.Loop = legacyAnimationNode["Loop"].as<bool>(true);
				a.AutoPlay = legacyAnimationNode["AutoPlay"].as<bool>(true);
				e.Animator = a;
			}

			if (const YAML::Node& rigidBodyNode = n["RigidBody"])
			{
				RigidBody3DComponent r;
				r.Type = static_cast<RigidBody3DComponent::BodyType>(rigidBodyNode["Type"].as<int>(1));
				r.Mass = rigidBodyNode["Mass"].as<float>(1.0f);
				r.UseGravity = rigidBodyNode["UseGravity"].as<bool>(true);
				r.RuntimeBody = nullptr;
				e.RigidBody = r;
			}

			if (n["Scripts"])
			{
				for (const auto& scriptNode : n["Scripts"])
				{
					PrefabScriptTemplate script;
					script.ClassName =
						ScriptUtils::MigrateLegacyScriptClassName(scriptNode["ClassName"].as<std::string>());

					if (auto scriptFields = scriptNode["ScriptFields"])
					{
						for (const auto& fieldNode : scriptFields)
						{
							ScriptFieldInitializer initializer;
							initializer.Field.Name = fieldNode["Name"].as<std::string>();
							initializer.Field.Type =
								ScriptUtils::StringToScriptFieldType(fieldNode["Type"].as<std::string>());
							ScriptFieldSerializer::Deserialize(fieldNode, initializer);
							script.FieldInitializers.push_back(std::move(initializer));
						}
					}

					e.Scripts.push_back(std::move(script));
				}
			}

			prefab->Entities.push_back(std::move(e));
		}
		std::unordered_map<UUID, PrefabLocalIndex> ids;
		for (const auto& e : prefab->Entities)
		{
            if (e.ID.IsValid()) 
			{
                ids[e.ID] = e.LocalIndex;
            }
		}
		for (auto& e : prefab->Entities)
		{
			if (e.ParentLocalIndex == InvalidPrefabLocalIndex && ids.contains(e.Parent))
			{
				e.ParentLocalIndex = ids[e.Parent];
			}
			for (const auto& id : e.ChildIDs)
			{
				if (ids.contains(id)) 
					e.Children.push_back(ids[id]);
			}
		}
		if (prefab->RootLocalIndex == InvalidPrefabLocalIndex)
		{
            for (const auto& e : prefab->Entities) 
			{
                if (e.ID == prefab->RootEntityID) 
				{
                    prefab->RootLocalIndex = e.LocalIndex;
                    break;
                }
            }

		}
		return prefab;
	}
}
