#pragma once

#include "ScriptClass.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace Kerberos::ScriptFieldValue
{
	/// Parses the managed class schema JSON into ordered ScriptField entries.
	/// Returns false only when the document itself is malformed.
	/// Individual fields that cannot be represented still produce a fallback entry.
	bool ParseClassSchema(std::string_view schemaJson, std::vector<ScriptField>& outFields,
		std::string* error = nullptr);

	/// Builds a zero/default value for the given type.
	/// Struct members are recursively created in schema order.
	ScriptValue MakeDefaultValue(const ScriptTypeInfo& type);

	/// Parses a managed JSON value into the generic script value tree.
	bool ParseValue(std::string_view json, const ScriptTypeInfo& type, ScriptValue& out,
		std::string* error = nullptr);

	/// Serializes a generic script value back to managed JSON using the schema.
	std::string WriteValueJson(const ScriptValue& value, const ScriptTypeInfo& type);

	inline std::string WriteValueJson(const ScriptValue& value, const ScriptField& field)
	{
		if (!field.TypeInfo)
			return "null";
		return WriteValueJson(value, *field.TypeInfo);
	}
}
