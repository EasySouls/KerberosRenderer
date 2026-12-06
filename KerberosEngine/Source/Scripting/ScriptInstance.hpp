#pragma once

#include "ScriptClass.hpp"
#include "Scene/Entity.hpp"

#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>


namespace Kerberos
{
	class ScriptClass;
	struct DispatchedAnimationEvent;

	class ScriptInstance
	{
	public:
		ScriptInstance(const Ref<ScriptClass>& scriptClass, Entity entity, const std::unordered_map<std::string, ScriptFieldInitializer>& initialFieldValues);

		void InvokeOnCreate() const;
		void InvokeOnUpdate(float deltaTime) const;
		void InvokeOnPauseUpdate(float deltaTime) const;
		void InvokeOnCollisionEnter(const CollisionEvent& event) const;
		void InvokeOnCollisionPersist(const CollisionEvent& event) const;
		void InvokeOnCollisionExit(const CollisionEvent& event) const;
		void InvokeOnAnimationEvent(const DispatchedAnimationEvent& event) const;

		template<typename T>
		T GetFieldValue(const std::string& name) const
		{
		    if constexpr (std::is_same_v<T, std::string>)
			{
		        std::string value;
		        if (!GetStringFieldValue(name, value))
		            return T();

		        return value;
			}
		    else
		    {
			    static_assert(sizeof(T) <= maxFieldSize, "ScriptInstance can only get field types of size 40 or smaller");
			    if (!GetFieldValueInternal(name, s_FieldValueBuffer)) {
				    return T();
			    }
			    return *reinterpret_cast<T*>(s_FieldValueBuffer);
		    }
		}

		template<typename T>
		void SetFieldValue(const std::string& name, const T& value) const
		{
			if constexpr (std::is_same_v<T, std::string>)
			{
				SetStringFieldValue(name, value);
			}
			else
			{
				static_assert(sizeof(T) <= maxFieldSize, "ScriptInstance can only set field types of size 40 or smaller");
				SetFieldValueInternal(name, &value);
			}
		}

		/// Complex fields (arrays, dictionaries, user structs) are exchanged
		/// as managed JSON, not raw fixed-size buffers.
		bool GetComplexFieldJson(const std::string& name, std::string& outJson) const;
		void SetComplexFieldJson(const std::string& name, std::string_view json) const;

		const Ref<ScriptClass>& GetScriptClass() const { return m_ScriptClass; }

	private:
		void InitializeFieldValues(const std::unordered_map<std::string, ScriptFieldInitializer>& initialFieldValues) const;

		bool GetFieldValueInternal(const std::string& name, void* buffer) const;
		void SetFieldValueInternal(const std::string& name, const void* value) const;
	    
	    bool GetStringFieldValue(const std::string& name, std::string& out) const;
	    void SetStringFieldValue(const std::string& name, const std::string& value) const;

	private:
		Entity m_Entity{};
		UUID m_EntityID = UUID::Invalid();
		Ref<ScriptClass> m_ScriptClass = nullptr;

		/// Buffer for fixed-size primitive fields. Strings and complex fields
		/// (arrays, dictionaries, structs) use their own owned/JSON paths.
		static char s_FieldValueBuffer[maxFieldSize];
	    
	    static char s_StringFieldValueBuffer[stringFieldMaxSize];
	};
}
