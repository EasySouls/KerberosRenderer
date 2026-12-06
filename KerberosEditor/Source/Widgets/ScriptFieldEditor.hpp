#pragma once

#include "Core/Core.hpp"
#include "Scripting/ScriptClass.hpp"

#include <string>

namespace Kerberos
{
	class Scene;
	class ScriptInstance;
	struct ScriptFieldInitializer;

	namespace Editor::ScriptFieldEditor
	{
		bool IsComplexType(ScriptFieldType type);

		/// Draws one complex initializer field and writes the updated JSON back
		/// into the initializer when the user changes it.
		bool DrawComplexInitializerField(ScriptFieldInitializer& initializer, Scene* scene);

		/// Fetches a live complex field from the managed instance, draws it, and
		/// pushes the updated JSON back when the user changes it.
		bool DrawComplexLiveField(const Ref<ScriptInstance>& instance,
								  const std::string& fieldName,
								  const ScriptField& field,
								  Scene* scene);

		/// Recursive value editor used for arrays, dictionaries, and structs.
		bool DrawValue(const char* label, const ScriptField& field, ScriptValue& value, Scene* scene);
	}
}
