#include "ScriptFieldEditor.hpp"

#include "AssetConstants.hpp"
#include "Assets/Asset.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Scripting/ScriptFieldValue.hpp"
#include "Scripting/ScriptInstance.hpp"
#include "Widgets/AssetPicker.hpp"

#include <glm/gtc/type_ptr.hpp>
#include <imgui/imgui.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

import Kerberos;

namespace Kerberos::Editor::ScriptFieldEditor
{
	namespace
	{
		constexpr ImVec4 kErrorColor{ 0.9f, 0.3f, 0.3f, 1.0f };

		std::string GetEntityDisplayName(const Scene* scene, const uint64_t entityID)
		{
			if (entityID == 0)
				return "None";

			const Entity entity = scene != nullptr
				? scene->TryGetEntityByUUID(UUID(entityID))
				: Entity{};
			if (!entity)
				return "Missing Entity";

			return std::string(entity.GetName());
		}

		bool DrawEntityReference(const char* label, Scene* scene, ScriptValue& value)
		{
			bool changed = false;

			ImGui::PushID(label);

			const std::string display = std::string(label) + ": " +
				GetEntityDisplayName(scene, value.UIntValue);
			const std::string buttonLabel = display + "##EntityRef";

			if (ImGui::Button(buttonLabel.c_str(), ImVec2(-70.0f, 0.0f)))
			{
			}

			if (ImGui::BeginDragDropTarget())
			{
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(hierarchyEntity))
				{
					if (payload->DataSize == sizeof(uint64_t))
					{
						value.UIntValue = *static_cast<const uint64_t*>(payload->Data);
						changed = true;
					}
					else
					{
						Log::EditorError("Invalid entity drag payload size: {0}", payload->DataSize);
					}
				}
				ImGui::EndDragDropTarget();
			}

			ImGui::SameLine();
			if (ImGui::Button("Clear", ImVec2(60.0f, 0.0f)))
			{
				value.UIntValue = 0;
				changed = true;
			}

			ImGui::PopID();
			return changed;
		}

		std::string TypeShortName(const ScriptTypeInfo& type)
		{
			if (type.Type != ScriptFieldType::Struct || type.TypeName.empty())
				return "Element";

			std::string name = type.TypeName;
			const size_t dot = name.rfind('.');
			if (dot != std::string::npos)
				name = name.substr(dot + 1);
			const size_t plus = name.rfind('+');
			if (plus != std::string::npos)
				name = name.substr(plus + 1);
			return name;
		}

		ScriptValue MakeDefaultForType(const ScriptTypeInfo& type)
		{
			ScriptValue value = ScriptFieldValue::MakeDefaultValue(type);

			// Ask the managed side for struct defaults so C# field initializers
			// are honored when the user adds an array/dictionary element.
			if (type.Type == ScriptFieldType::Struct && !type.TypeName.empty())
			{
				std::string json;
				if (ScriptEngine::GetManagedTypeDefaultValueJson(type.TypeName, json))
				{
					ScriptValue parsed;
					if (ScriptFieldValue::ParseValue(json, type, parsed))
						value = std::move(parsed);
				}
			}

			return value;
		}

		void SyncStructValue(ScriptValue& value, const ScriptTypeInfo& type)
		{
			if (value.Kind != ScriptFieldType::Struct)
			{
				value = MakeDefaultForType(type);
				return;
			}

			std::vector<std::string> names;
			std::vector<ScriptValue> values;
			names.reserve(type.Members.size());
			values.reserve(type.Members.size());

			for (const auto& [memberName, memberType] : type.Members)
			{
				ScriptValue memberValue = memberType
					? MakeDefaultForType(*memberType) : ScriptValue{};

				const size_t count = std::min(value.MemberNames.size(), value.MemberValues.size());
				for (size_t i = 0; i < count; ++i)
				{
					if (value.MemberNames[i] == memberName)
					{
						memberValue = std::move(value.MemberValues[i]);
						break;
					}
				}

				if (memberType && memberValue.Kind != memberType->Type)
					memberValue = MakeDefaultForType(*memberType);

				names.push_back(memberName);
				values.push_back(std::move(memberValue));
			}

			value.Kind = ScriptFieldType::Struct;
			value.MemberNames = std::move(names);
			value.MemberValues = std::move(values);
		}

		bool DrawValueInternal(const char* label, const ScriptTypeInfo& type, ScriptValue& value,
			Scene* scene)
		{
			bool changed = false;

			if (value.Kind != type.Type)
				value = MakeDefaultForType(type);

			switch (type.Type)
			{
			case ScriptFieldType::Short:
			{
				short typed = static_cast<short>(value.IntValue);
				if (ImGui::InputScalar(label, ImGuiDataType_S16, &typed))
				{
					value.IntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Int:
			{
				int typed = static_cast<int>(value.IntValue);
				if (ImGui::InputInt(label, &typed))
				{
					value.IntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Long:
			{
				int64_t typed = value.IntValue;
				if (ImGui::InputScalar(label, ImGuiDataType_S64, &typed))
				{
					value.IntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::UShort:
			{
				uint16_t typed = static_cast<uint16_t>(value.UIntValue);
				if (ImGui::InputScalar(label, ImGuiDataType_U16, &typed))
				{
					value.UIntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::UInt:
			{
				uint32_t typed = static_cast<uint32_t>(value.UIntValue);
				if (ImGui::InputScalar(label, ImGuiDataType_U32, &typed))
				{
					value.UIntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::ULong:
			{
				uint64_t typed = value.UIntValue;
				if (ImGui::InputScalar(label, ImGuiDataType_U64, &typed))
				{
					value.UIntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Float:
			{
				float typed = static_cast<float>(value.DoubleValue);
				if (ImGui::DragFloat(label, &typed, 0.1f))
				{
					value.DoubleValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Double:
			{
				double typed = value.DoubleValue;
				if (ImGui::DragScalar(label, ImGuiDataType_Double, &typed, 0.1f))
				{
					value.DoubleValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Bool:
			{
				bool typed = value.BoolValue;
				if (ImGui::Checkbox(label, &typed))
				{
					value.BoolValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Char:
			{
				char typed = static_cast<char>(value.IntValue);
				if (ImGui::InputScalar(label, ImGuiDataType_S8, &typed))
				{
					value.IntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Byte:
			{
				uint8_t typed = static_cast<uint8_t>(value.UIntValue);
				if (ImGui::InputScalar(label, ImGuiDataType_U8, &typed))
				{
					value.UIntValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::String:
			{
				char buffer[1024];
				std::snprintf(buffer, sizeof(buffer), "%s", value.StringValue.c_str());
				if (ImGui::InputText(label, buffer, sizeof(buffer)))
				{
					value.StringValue = buffer;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Vec2:
			{
				glm::vec2 typed(value.VectorValue.x, value.VectorValue.y);
				if (ImGui::DragFloat2(label, glm::value_ptr(typed), 0.1f))
				{
					value.VectorValue = glm::vec4(typed.x, typed.y, value.VectorValue.z, value.VectorValue.w);
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Vec3:
			{
				glm::vec3 typed(value.VectorValue.x, value.VectorValue.y, value.VectorValue.z);
				if (ImGui::DragFloat3(label, glm::value_ptr(typed), 0.1f))
				{
					value.VectorValue = glm::vec4(typed.x, typed.y, typed.z, value.VectorValue.w);
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::Vec4:
			{
				glm::vec4 typed = value.VectorValue;
				if (ImGui::DragFloat4(label, glm::value_ptr(typed), 0.1f))
				{
					value.VectorValue = typed;
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::MaterialRef:
			case ScriptFieldType::MeshRef:
			case ScriptFieldType::TextureRef:
			case ScriptFieldType::PrefabRef:
			case ScriptFieldType::SoundRef:
			case ScriptFieldType::AssetHandle:
			{
				AssetHandle handle(value.UIntValue);
				bool picked = false;

				switch (type.Type)
				{
				case ScriptFieldType::MaterialRef:
					picked = AssetPicker::DrawAssetHandle(label, AssetType::Material, handle,
						"Search materials...");
					break;
				case ScriptFieldType::MeshRef:
					picked = AssetPicker::DrawAssetHandle(label, AssetType::Mesh, handle,
						"Search meshes...");
					break;
				case ScriptFieldType::TextureRef:
					picked = AssetPicker::DrawAssetHandle(label, AssetType::Texture2D, handle);
					break;
				case ScriptFieldType::PrefabRef:
					picked = AssetPicker::DrawAssetHandle(label, AssetType::Prefab, handle);
					break;
				case ScriptFieldType::SoundRef:
					picked = AssetPicker::DrawAssetHandle(label, AssetType::Sound, handle,
						"Search audio...");
					break;
				default:
					picked = AssetPicker::DrawAnyAssetHandle(label, handle);
					break;
				}

				if (picked)
				{
					value.UIntValue = static_cast<uint64_t>(handle);
					changed = true;
				}
				return changed;
			}
			case ScriptFieldType::EntityRef:
				return DrawEntityReference(label, scene, value);
			case ScriptFieldType::Array:
			{
				if (!type.Element)
				{
					ImGui::TextColored(kErrorColor, "%s: unsupported array element", label);
					return false;
				}

				ImGui::PushID(label);

				const bool open = ImGui::TreeNodeEx("##ArrayNode", ImGuiTreeNodeFlags_DefaultOpen,
					"%s [%zu]", label, value.Elements.size());
				ImGui::SameLine();
				if (ImGui::SmallButton("+ Add"))
				{
					value.Elements.push_back(MakeDefaultForType(*type.Element));
					changed = true;
				}

				if (open)
				{
					int removeIndex = -1;
					for (size_t index = 0; index < value.Elements.size(); ++index)
					{
						ImGui::PushID(static_cast<int>(index));

						if (ImGui::SmallButton("Remove"))
							removeIndex = static_cast<int>(index);

						ImGui::SameLine();
						const std::string elementLabel = std::format("{} {}",
							TypeShortName(*type.Element), index);

						if (DrawValueInternal(elementLabel.c_str(), *type.Element,
								value.Elements[index], scene))
							changed = true;

						ImGui::PopID();
					}

					if (removeIndex >= 0)
					{
						value.Elements.erase(value.Elements.begin() + removeIndex);
						changed = true;
					}

					ImGui::TreePop();
				}

				ImGui::PopID();
				return changed;
			}
			case ScriptFieldType::Struct:
			{
				SyncStructValue(value, type);

				ImGui::PushID(label);

				const bool open = ImGui::TreeNodeEx("##StructNode", ImGuiTreeNodeFlags_DefaultOpen,
					"%s", label);

				if (open)
				{
					for (size_t index = 0; index < type.Members.size(); ++index)
					{
						const auto& [memberName, memberType] = type.Members[index];
						ImGui::PushID(memberName.c_str());

						if (memberType)
						{
							if (DrawValueInternal(memberName.c_str(), *memberType,
									value.MemberValues[index], scene))
								changed = true;
						}
						else
						{
							ImGui::TextColored(kErrorColor, "%s: unsupported type",
								memberName.c_str());
						}

						ImGui::PopID();
					}

					ImGui::TreePop();
				}

				ImGui::PopID();
				return changed;
			}
			case ScriptFieldType::Dictionary:
			{
				if (!type.Key || !type.Value)
				{
					ImGui::TextColored(kErrorColor, "%s: unsupported dictionary type", label);
					return false;
				}

				ImGui::PushID(label);

				const bool open = ImGui::TreeNodeEx("##DictionaryNode", ImGuiTreeNodeFlags_DefaultOpen,
					"%s [%zu]", label, std::min(value.Keys.size(), value.Values.size()));
				ImGui::SameLine();
				if (ImGui::SmallButton("+ Add"))
				{
					value.Keys.push_back(MakeDefaultForType(*type.Key));
					value.Values.push_back(MakeDefaultForType(*type.Value));
					changed = true;
				}

				if (open)
				{
					int removeIndex = -1;
					const size_t entryCount = std::min(value.Keys.size(), value.Values.size());
					for (size_t index = 0; index < entryCount; ++index)
					{
						ImGui::PushID(static_cast<int>(index));

						if (ImGui::SmallButton("Remove"))
							removeIndex = static_cast<int>(index);

						ImGui::SameLine();
						if (ImGui::TreeNodeEx("##DictionaryEntry", ImGuiTreeNodeFlags_DefaultOpen,
								"Entry %zu", index))
						{
							if (DrawValueInternal("Key", *type.Key, value.Keys[index], scene))
								changed = true;
							if (DrawValueInternal("Value", *type.Value, value.Values[index], scene))
								changed = true;
							ImGui::TreePop();
						}

						ImGui::PopID();
					}

					if (removeIndex >= 0)
					{
						value.Keys.erase(value.Keys.begin() + removeIndex);
						value.Values.erase(value.Values.begin() + removeIndex);
						changed = true;
					}

					const size_t keyCount = std::min(value.Keys.size(), value.Values.size());
					std::vector<std::string> keys;
					keys.reserve(keyCount);
					bool duplicateKey = false;
					for (size_t index = 0; index < keyCount; ++index)
					{
						std::string key = ScriptFieldValue::WriteValueJson(value.Keys[index], *type.Key);
						if (std::find(keys.begin(), keys.end(), key) != keys.end())
							duplicateKey = true;
						keys.push_back(std::move(key));
					}
					if (duplicateKey)
						ImGui::TextColored(kErrorColor, "Duplicate dictionary keys are not allowed.");

					ImGui::TreePop();
				}

				ImGui::PopID();
				return changed;
			}
			}

			ImGui::TextColored(kErrorColor, "%s: unsupported field type", label);
			return false;
		}
	}

	bool IsComplexType(const ScriptFieldType type)
	{
		return type == ScriptFieldType::Array ||
			type == ScriptFieldType::Dictionary ||
			type == ScriptFieldType::Struct;
	}

	bool DrawValue(const char* label, const ScriptField& field, ScriptValue& value, Scene* scene)
	{
		if (!field.TypeInfo)
		{
			ImGui::TextColored(kErrorColor, "%s: missing script field schema", label);
			return false;
		}

		return DrawValueInternal(label, *field.TypeInfo, value, scene);
	}

	bool DrawComplexInitializerField(ScriptFieldInitializer& initializer, Scene* scene)
	{
		if (!IsComplexType(initializer.Field.Type) || !initializer.Field.TypeInfo)
		{
			ImGui::TextColored(kErrorColor, "%s: unsupported complex field",
				initializer.Field.Name.c_str());
			return false;
		}

		ScriptValue value;
		if (initializer.GetComplexJson().empty())
		{
			value = MakeDefaultForType(*initializer.Field.TypeInfo);
		}
		else
		{
			std::string error;
			if (!ScriptFieldValue::ParseValue(initializer.GetComplexJson(),
					*initializer.Field.TypeInfo, value, &error))
			{
				ImGui::TextColored(kErrorColor, "%s: invalid field data (%s)",
					initializer.Field.Name.c_str(), error.c_str());
				return false;
			}
		}

		if (!DrawValue(initializer.Field.Name.c_str(), initializer.Field, value, scene))
			return false;

		initializer.SetComplexJson(
			ScriptFieldValue::WriteValueJson(value, initializer.Field));
		return true;
	}

	bool DrawComplexLiveField(const Ref<ScriptInstance>& instance, const std::string& fieldName,
		const ScriptField& field, Scene* scene)
	{
		if (!instance || !IsComplexType(field.Type) || !field.TypeInfo)
		{
			ImGui::TextColored(kErrorColor, "%s: unsupported complex field", fieldName.c_str());
			return false;
		}

		std::string json;
		if (!instance->GetComplexFieldJson(fieldName, json))
		{
			ImGui::TextColored(kErrorColor, "%s: failed to read field value", fieldName.c_str());
			return false;
		}

		ScriptValue value;
		std::string error;
		if (!ScriptFieldValue::ParseValue(json, *field.TypeInfo, value, &error))
		{
			ImGui::TextColored(kErrorColor, "%s: invalid field data (%s)",
				fieldName.c_str(), error.c_str());
			return false;
		}

		if (!DrawValue(fieldName.c_str(), field, value, scene))
			return false;

		instance->SetComplexFieldJson(fieldName,
			ScriptFieldValue::WriteValueJson(value, field));
		return true;
	}
}
