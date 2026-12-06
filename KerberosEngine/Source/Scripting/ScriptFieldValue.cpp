#include "ScriptFieldValue.hpp"

#include <json.hpp>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace Kerberos::ScriptFieldValue
{
	namespace
	{
		using Json = nlohmann::json;

		constexpr int kMaxDepth = 32;

		std::string_view KindName(const ScriptFieldType type)
		{
			switch (type)
			{
			case ScriptFieldType::Short:		return "Short";
			case ScriptFieldType::Int:			return "Int";
			case ScriptFieldType::Long:			return "Long";
			case ScriptFieldType::UShort:		return "UShort";
			case ScriptFieldType::UInt:			return "UInt";
			case ScriptFieldType::ULong:		return "ULong";
			case ScriptFieldType::Float:		return "Float";
			case ScriptFieldType::Double:		return "Double";
			case ScriptFieldType::Bool:			return "Bool";
			case ScriptFieldType::Char:			return "Char";
			case ScriptFieldType::Byte:			return "Byte";
			case ScriptFieldType::String:		return "String";
			case ScriptFieldType::Vec2:			return "Vector2";
			case ScriptFieldType::Vec3:			return "Vector3";
			case ScriptFieldType::Vec4:			return "Vector4";
			case ScriptFieldType::MaterialRef:	return "MaterialRef";
			case ScriptFieldType::MeshRef:		return "MeshRef";
			case ScriptFieldType::TextureRef:	return "TextureRef";
			case ScriptFieldType::AssetHandle:	return "AssetHandle";
			case ScriptFieldType::PrefabRef:	return "PrefabRef";
			case ScriptFieldType::EntityRef:	return "EntityRef";
			case ScriptFieldType::SoundRef:		return "SoundRef";
			case ScriptFieldType::Array:		return "Array";
			case ScriptFieldType::Dictionary:	return "Dictionary";
			case ScriptFieldType::Struct:		return "Struct";
			}

			return "Char";
		}

		ScriptFieldType ParseKind(const std::string_view kind)
		{
			if (kind == "Short")		return ScriptFieldType::Short;
			if (kind == "Int")			return ScriptFieldType::Int;
			if (kind == "Long")			return ScriptFieldType::Long;
			if (kind == "UShort")		return ScriptFieldType::UShort;
			if (kind == "UInt")			return ScriptFieldType::UInt;
			if (kind == "ULong")		return ScriptFieldType::ULong;
			if (kind == "Float")		return ScriptFieldType::Float;
			if (kind == "Double")		return ScriptFieldType::Double;
			if (kind == "Bool")			return ScriptFieldType::Bool;
			if (kind == "Char")			return ScriptFieldType::Char;
			if (kind == "Byte")			return ScriptFieldType::Byte;
			if (kind == "String")		return ScriptFieldType::String;
			if (kind == "Vec2" || kind == "Vector2")	return ScriptFieldType::Vec2;
			if (kind == "Vec3" || kind == "Vector3")	return ScriptFieldType::Vec3;
			if (kind == "Vec4" || kind == "Vector4")	return ScriptFieldType::Vec4;
			if (kind == "MaterialRef")	return ScriptFieldType::MaterialRef;
			if (kind == "MeshRef")		return ScriptFieldType::MeshRef;
			if (kind == "TextureRef")	return ScriptFieldType::TextureRef;
			if (kind == "AssetHandle")	return ScriptFieldType::AssetHandle;
			if (kind == "PrefabRef")	return ScriptFieldType::PrefabRef;
			if (kind == "EntityRef")	return ScriptFieldType::EntityRef;
			if (kind == "SoundRef")		return ScriptFieldType::SoundRef;
			if (kind == "Array")		return ScriptFieldType::Array;
			if (kind == "Dictionary")	return ScriptFieldType::Dictionary;
			if (kind == "Struct")		return ScriptFieldType::Struct;

			return ScriptFieldType::Char;
		}

		std::string BuildSignature(const ScriptTypeInfo& type)
		{
			switch (type.Type)
			{
			case ScriptFieldType::Array:
				return type.Element ? "Array<" + BuildSignature(*type.Element) + ">" : "Array<?>";
			case ScriptFieldType::Dictionary:
				return "Dictionary<" +
					(type.Key ? BuildSignature(*type.Key) : std::string("?")) + "," +
					(type.Value ? BuildSignature(*type.Value) : std::string("?")) + ">";
			case ScriptFieldType::Struct:
			{
				std::string signature = "Struct(" + type.TypeName + "){";
				for (const auto& [name, memberType] : type.Members)
				{
					signature += name;
					signature += ':';
					signature += memberType ? BuildSignature(*memberType) : std::string("?");
					signature += ';';
				}
				signature += '}';
				return signature;
			}
			default:
				return std::string(KindName(type.Type));
			}
		}

		std::shared_ptr<const ScriptTypeInfo> ParseType(const Json& node, std::string& error, int depth);

		std::shared_ptr<const ScriptTypeInfo> ParseTypeKind(const std::string& kind, const Json& node,
			std::string& error, int depth)
		{
			auto type = std::make_shared<ScriptTypeInfo>();
			type->Type = ParseKind(kind);

			switch (type->Type)
			{
			case ScriptFieldType::Array:
				if (const auto it = node.find("element"); it != node.end())
					type->Element = ParseType(*it, error, depth + 1);
				break;
			case ScriptFieldType::Dictionary:
				if (const auto it = node.find("key"); it != node.end())
					type->Key = ParseType(*it, error, depth + 1);
				if (const auto it = node.find("value"); it != node.end())
					type->Value = ParseType(*it, error, depth + 1);
				break;
			case ScriptFieldType::Struct:
			{
				type->TypeName = node.value("typeName", std::string{});
				if (const auto it = node.find("members"); it != node.end() && it->is_array())
				{
					for (const Json& memberNode : *it)
					{
						const std::string memberName = memberNode.value("name", std::string{});
						if (memberName.empty())
							continue;

						std::shared_ptr<const ScriptTypeInfo> memberType;
						if (const auto typeIt = memberNode.find("type"); typeIt != memberNode.end())
							memberType = ParseType(*typeIt, error, depth + 1);

						type->Members.emplace_back(memberName, std::move(memberType));
					}
				}
				break;
			}
			default:
				break;
			}

			type->Signature = BuildSignature(*type);
			return type;
		}

		std::shared_ptr<const ScriptTypeInfo> ParseType(const Json& node, std::string& error, const int depth)
		{
			if (depth > kMaxDepth)
			{
				error = "Script field type nesting is too deep.";
				auto fallback = std::make_shared<ScriptTypeInfo>();
				fallback->Type = ScriptFieldType::Char;
				fallback->Signature = BuildSignature(*fallback);
				return fallback;
			}

			if (!node.is_object())
			{
				error = "Script field type schema node is not an object.";
				auto fallback = std::make_shared<ScriptTypeInfo>();
				fallback->Type = ScriptFieldType::Char;
				fallback->Signature = BuildSignature(*fallback);
				return fallback;
			}

			return ParseTypeKind(node.value("kind", std::string("Char")), node, error, depth);
		}

		bool TryReadSigned(const Json& json, int64_t& out)
		{
			if (json.is_number_unsigned())
			{
				out = static_cast<int64_t>(json.get<uint64_t>());
				return true;
			}
			if (json.is_number_integer())
			{
				out = json.get<int64_t>();
				return true;
			}
			if (json.is_number_float())
			{
				out = static_cast<int64_t>(json.get<double>());
				return true;
			}
			return false;
		}

		bool TryReadUnsigned(const Json& json, uint64_t& out)
		{
			if (json.is_number_unsigned())
			{
				out = json.get<uint64_t>();
				return true;
			}
			if (json.is_number_integer())
			{
				out = static_cast<uint64_t>(json.get<int64_t>());
				return true;
			}
			if (json.is_number_float())
			{
				out = static_cast<uint64_t>(json.get<double>());
				return true;
			}
			return false;
		}

		bool TryReadNumber(const Json& json, double& out)
		{
			if (json.is_number())
			{
				out = json.get<double>();
				return true;
			}
			return false;
		}

		bool ParseValueInternal(const Json& json, const ScriptTypeInfo& type, ScriptValue& out,
			std::string& error, int depth)
		{
			if (depth > kMaxDepth)
			{
				error = "Script field value nesting is too deep.";
				return false;
			}

			out = ScriptValue{};
			out.Kind = type.Type;

			switch (type.Type)
			{
			case ScriptFieldType::Short:
			case ScriptFieldType::Int:
			case ScriptFieldType::Long:
			{
				int64_t value = 0;
				if (!TryReadSigned(json, value))
				{
					error = "Expected an integer value.";
					return false;
				}
				out.IntValue = value;
				return true;
			}
			case ScriptFieldType::UShort:
			case ScriptFieldType::UInt:
			case ScriptFieldType::ULong:
			case ScriptFieldType::Byte:
			case ScriptFieldType::MaterialRef:
			case ScriptFieldType::MeshRef:
			case ScriptFieldType::TextureRef:
			case ScriptFieldType::AssetHandle:
			case ScriptFieldType::PrefabRef:
			case ScriptFieldType::EntityRef:
			case ScriptFieldType::SoundRef:
			{
				uint64_t value = 0;
				if (!TryReadUnsigned(json, value))
				{
					error = "Expected an unsigned integer value.";
					return false;
				}
				out.UIntValue = value;
				return true;
			}
			case ScriptFieldType::Float:
			case ScriptFieldType::Double:
			{
				double value = 0.0;
				if (!TryReadNumber(json, value))
				{
					error = "Expected a numeric value.";
					return false;
				}
				out.DoubleValue = value;
				return true;
			}
			case ScriptFieldType::Bool:
				if (!json.is_boolean())
				{
					error = "Expected a boolean value.";
					return false;
				}
				out.BoolValue = json.get<bool>();
				return true;
			case ScriptFieldType::Char:
				if (json.is_string())
				{
					const std::string text = json.get<std::string>();
					out.IntValue = text.empty() ? 0 : static_cast<int64_t>(
						static_cast<unsigned char>(text.front()));
					return true;
				}
				{
					int64_t value = 0;
					if (!TryReadSigned(json, value))
					{
						error = "Expected a character value.";
						return false;
					}
					out.IntValue = value;
					return true;
				}
			case ScriptFieldType::String:
				if (json.is_null())
				{
					out.StringValue.clear();
					return true;
				}
				if (!json.is_string())
				{
					error = "Expected a string value.";
					return false;
				}
				out.StringValue = json.get<std::string>();
				return true;
			case ScriptFieldType::Vec2:
			case ScriptFieldType::Vec3:
			case ScriptFieldType::Vec4:
			{
				if (json.is_null())
					return true;

				if (!json.is_array())
				{
					error = "Expected a vector sequence.";
					return false;
				}

				const int expected = type.Type == ScriptFieldType::Vec2 ? 2
					: type.Type == ScriptFieldType::Vec3 ? 3 : 4;
				for (int i = 0; i < expected && i < static_cast<int>(json.size()); ++i)
				{
					double component = 0.0;
					if (!TryReadNumber(json[static_cast<size_t>(i)], component))
					{
						error = "Vector component is not numeric.";
						return false;
					}
					out.VectorValue[i] = static_cast<float>(component);
				}
				return true;
			}
			case ScriptFieldType::Array:
			{
				if (json.is_null())
					return true;

				if (!json.is_array())
				{
					error = "Expected an array value.";
					return false;
				}

				const ScriptTypeInfo* elementType = type.Element.get();
				out.Elements.reserve(json.size());
				for (const Json& elementJson : json)
				{
					ScriptValue element;
					if (elementType)
					{
						if (!ParseValueInternal(elementJson, *elementType, element, error, depth + 1))
							return false;
					}
					out.Elements.push_back(std::move(element));
				}
				return true;
			}
			case ScriptFieldType::Dictionary:
			{
				if (json.is_null())
					return true;

				if (!json.is_array())
				{
					error = "Expected a dictionary entry array.";
					return false;
				}

				const ScriptTypeInfo* keyType = type.Key.get();
				const ScriptTypeInfo* valueType = type.Value.get();
				out.Keys.reserve(json.size());
				out.Values.reserve(json.size());
				for (const Json& entryJson : json)
				{
					if (!entryJson.is_object())
					{
						error = "Dictionary entry is not an object.";
						return false;
					}

					ScriptValue key;
					ScriptValue value;
					if (keyType)
					{
						const auto keyIt = entryJson.find("Key");
						const Json missing;
						if (!ParseValueInternal(keyIt != entryJson.end() ? *keyIt : missing,
								*keyType, key, error, depth + 1))
							return false;
					}
					if (valueType)
					{
						const auto valueIt = entryJson.find("Value");
						const Json missing;
						if (!ParseValueInternal(valueIt != entryJson.end() ? *valueIt : missing,
								*valueType, value, error, depth + 1))
							return false;
					}

					out.Keys.push_back(std::move(key));
					out.Values.push_back(std::move(value));
				}
				return true;
			}
			case ScriptFieldType::Struct:
			{
				if (json.is_null())
					out = MakeDefaultValue(type);
				else if (!json.is_object())
				{
					error = "Expected a struct object value.";
					return false;
				}

				out.Kind = ScriptFieldType::Struct;
				out.MemberNames.clear();
				out.MemberValues.clear();
				out.MemberNames.reserve(type.Members.size());
				out.MemberValues.reserve(type.Members.size());

				for (const auto& [memberName, memberType] : type.Members)
				{
					ScriptValue memberValue = memberType
						? MakeDefaultValue(*memberType)
						: ScriptValue{};

					if (json.is_object() && memberType)
					{
						if (const auto memberIt = json.find(memberName);
							memberIt != json.end() && !ParseValueInternal(*memberIt, *memberType, memberValue, error, depth + 1))
							return false;
					}

					out.MemberNames.push_back(memberName);
					out.MemberValues.push_back(std::move(memberValue));
				}
				return true;
			}
			}

			error = "Unsupported script field type.";
			return false;
		}

		const ScriptValue* FindMemberValue(const ScriptValue& value, const std::string& name)
		{
			const size_t count = std::min(value.MemberNames.size(), value.MemberValues.size());
			for (size_t i = 0; i < count; ++i)
			{
				if (value.MemberNames[i] == name)
					return &value.MemberValues[i];
			}
			return nullptr;
		}

		Json WriteValueInternal(const ScriptValue& value, const ScriptTypeInfo& type, int depth)
		{
			if (depth > kMaxDepth)
				return Json();

			switch (type.Type)
			{
			case ScriptFieldType::Short:
			case ScriptFieldType::Int:
			case ScriptFieldType::Long:
				return value.IntValue;
			case ScriptFieldType::UShort:
			case ScriptFieldType::UInt:
			case ScriptFieldType::ULong:
			case ScriptFieldType::Byte:
			case ScriptFieldType::MaterialRef:
			case ScriptFieldType::MeshRef:
			case ScriptFieldType::TextureRef:
			case ScriptFieldType::AssetHandle:
			case ScriptFieldType::PrefabRef:
			case ScriptFieldType::EntityRef:
			case ScriptFieldType::SoundRef:
				return value.UIntValue;
			case ScriptFieldType::Float:
			case ScriptFieldType::Double:
				return value.DoubleValue;
			case ScriptFieldType::Bool:
				return value.BoolValue;
			case ScriptFieldType::Char:
				return static_cast<int64_t>(value.IntValue);
			case ScriptFieldType::String:
				return value.StringValue;
			case ScriptFieldType::Vec2:
			case ScriptFieldType::Vec3:
			case ScriptFieldType::Vec4:
			{
				const int count = type.Type == ScriptFieldType::Vec2 ? 2
					: type.Type == ScriptFieldType::Vec3 ? 3 : 4;
				Json array = Json::array();
				for (int i = 0; i < count; ++i)
					array.push_back(value.VectorValue[i]);
				return array;
			}
			case ScriptFieldType::Array:
			{
				Json array = Json::array();
				const ScriptTypeInfo* elementType = type.Element.get();
				for (const ScriptValue& element : value.Elements)
				{
					if (elementType)
						array.push_back(WriteValueInternal(element, *elementType, depth + 1));
					else
						array.push_back(Json());
				}
				return array;
			}
			case ScriptFieldType::Dictionary:
			{
				Json entries = Json::array();
				const ScriptTypeInfo* keyType = type.Key.get();
				const ScriptTypeInfo* valueType = type.Value.get();
				const size_t count = std::min(value.Keys.size(), value.Values.size());
				for (size_t i = 0; i < count; ++i)
				{
					Json entry = Json::object();
					entry["Key"] = keyType
						? WriteValueInternal(value.Keys[i], *keyType, depth + 1) : Json();
					entry["Value"] = valueType
						? WriteValueInternal(value.Values[i], *valueType, depth + 1) : Json();
					entries.push_back(std::move(entry));
				}
				return entries;
			}
			case ScriptFieldType::Struct:
			{
				Json object = Json::object();
				for (const auto& [memberName, memberType] : type.Members)
				{
					const ScriptValue* memberValue = FindMemberValue(value, memberName);
					object[memberName] = memberType
						? WriteValueInternal(memberValue ? *memberValue : MakeDefaultValue(*memberType),
							*memberType, depth + 1)
						: Json();
				}
				return object;
			}
			}

			return Json();
		}
	}

	bool ParseClassSchema(const std::string_view schemaJson,
						  std::vector<ScriptField>& outFields,
						  std::string* error)
	{
		outFields.clear();

		try
		{
			const Json root = Json::parse(schemaJson.begin(), schemaJson.end());
			const auto fieldsIt = root.find("fields");
			if (fieldsIt == root.end() || !fieldsIt->is_array())
			{
				if (error)
					*error = "Class schema has no fields array.";
				return false;
			}

			std::string parseError;
			for (const Json& fieldNode : *fieldsIt)
			{
				if (!fieldNode.is_object())
					continue;

				const std::string name = fieldNode.value("name", std::string{});
				if (name.empty())
					continue;

				std::shared_ptr<const ScriptTypeInfo> typeInfo;
				if (const auto typeIt = fieldNode.find("type"); typeIt != fieldNode.end())
					typeInfo = ParseType(*typeIt, parseError, 0);

				ScriptField field;
				field.Name = name;
				field.Type = typeInfo ? typeInfo->Type : ScriptFieldType::Char;
				field.Signature = typeInfo ? typeInfo->Signature : std::string("Char");
				field.TypeInfo = std::move(typeInfo);
				outFields.push_back(std::move(field));
			}

			if (!parseError.empty() && error)
				*error = parseError;
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error)
				*error = exception.what();
			return false;
		}
	}

	ScriptValue MakeDefaultValue(const ScriptTypeInfo& type)
	{
		ScriptValue value;
		value.Kind = type.Type;

		switch (type.Type)
		{
		case ScriptFieldType::Array:
		case ScriptFieldType::Dictionary:
			break;
		case ScriptFieldType::Struct:
			value.MemberNames.reserve(type.Members.size());
			value.MemberValues.reserve(type.Members.size());
			for (const auto& [name, memberType] : type.Members)
			{
				value.MemberNames.push_back(name);
				value.MemberValues.push_back(memberType
					? MakeDefaultValue(*memberType) : ScriptValue{});
			}
			break;
		default:
			break;
		}

		return value;
	}

	bool ParseValue(const std::string_view json,
					const ScriptTypeInfo& type,
					ScriptValue& out,
					std::string* error)
	{
		try
		{
			const Json root = Json::parse(json.begin(), json.end());
			std::string parseError;
			if (!ParseValueInternal(root, type, out, parseError, 0))
			{
				if (error)
					*error = parseError;
				return false;
			}
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error)
				*error = exception.what();
			return false;
		}
	}

	std::string WriteValueJson(const ScriptValue& value, const ScriptTypeInfo& type)
	{
		return WriteValueInternal(value, type, 0).dump();
	}
}
