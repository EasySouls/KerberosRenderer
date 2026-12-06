#include "ScriptInstance.hpp"

#include "ScriptClass.hpp"
#include "ScriptEngine.hpp"
#include "Profiling/Profilers.hpp"

import Kerberos;

namespace Kerberos
{
	char ScriptInstance::s_FieldValueBuffer[maxFieldSize] = {};
	char ScriptInstance::s_StringFieldValueBuffer[stringFieldMaxSize] = {};

	ScriptInstance::ScriptInstance(const Ref<ScriptClass>& scriptClass, const Entity entity, const std::unordered_map<std::string, ScriptFieldInitializer>& initialFieldValues)
		: m_Entity(entity), m_EntityID(entity.GetUUID()), m_ScriptClass(scriptClass)
	{
		KBR_TRACY_FUNCTION();

		/// Create managed instance via the ScriptGlue bridge
		const bool created = ScriptEngine::CreateManagedInstance(
			static_cast<uint64_t>(m_EntityID),
			m_ScriptClass->GetFullName());

		KBRAssert(created, "Failed to create managed instance for entity!");

		/// Set initial field values after creating the instance
		InitializeFieldValues(initialFieldValues);
	}

	void ScriptInstance::InvokeOnCreate() const
	{
		ScriptEngine::InvokeManagedOnCreate(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName());
	}

	void ScriptInstance::InvokeOnUpdate(const float deltaTime) const
	{
		ScriptEngine::InvokeManagedOnUpdate(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), deltaTime);
	}

	void ScriptInstance::InvokeOnPauseUpdate(const float deltaTime) const
	{
		ScriptEngine::InvokeManagedOnPauseUpdate(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), deltaTime);
	}

	void ScriptInstance::InvokeOnCollisionEnter(const CollisionEvent& event) const 
	{
		ScriptEngine::InvokeManagedOnCollisionEnter(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), event);
	}

	void ScriptInstance::InvokeOnCollisionPersist(const CollisionEvent& event) const 
	{
		ScriptEngine::InvokeManagedOnCollisionPersist(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), event);
	}

	void ScriptInstance::InvokeOnCollisionExit(const CollisionEvent& event) const 
	{
		ScriptEngine::InvokeManagedOnCollisionExit(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), event);
	}

	void ScriptInstance::InvokeOnAnimationEvent(const DispatchedAnimationEvent& event) const
	{
		ScriptEngine::InvokeManagedOnAnimationEvent(static_cast<uint64_t>(m_EntityID), m_ScriptClass->GetFullName(), event);
	}

	void ScriptInstance::InitializeFieldValues(
		const std::unordered_map<std::string, ScriptFieldInitializer>& initialFieldValues) const
	{
		for (const auto& [name, initializer] : initialFieldValues)
		{
			if (!m_ScriptClass->m_SerializedFields.contains(name))
			{
				Log::CoreTrace("Skipping stale script field {0}.{1}", m_ScriptClass->GetFullName(), name);
				continue;
			}
		    
		    if (initializer.Field.Type == ScriptFieldType::String)
            {
                SetStringFieldValue(name, initializer.GetValue<std::string>());
                continue;
            }

			if (initializer.Field.Type == ScriptFieldType::Array ||
				initializer.Field.Type == ScriptFieldType::Dictionary ||
				initializer.Field.Type == ScriptFieldType::Struct)
			{
				if (!initializer.GetComplexJson().empty())
					SetComplexFieldJson(name, initializer.GetComplexJson());
				continue;
			}

			SetFieldValueInternal(name, initializer.m_Data.data());
		}
	}

	bool ScriptInstance::GetFieldValueInternal(const std::string& name, void* buffer) const
	{
		if (!m_ScriptClass->m_SerializedFields.contains(name))
		{
			KBRAssert("Field {0} not found in class {1}", name, m_ScriptClass->GetFullName());
			return false;
		}

		return ScriptEngine::GetManagedFieldValue(
			static_cast<uint64_t>(m_EntityID),
			m_ScriptClass->GetFullName(),
			name, buffer, maxFieldSize);
	}

	void ScriptInstance::SetFieldValueInternal(const std::string& name, const void* value) const
	{
		if (!m_ScriptClass->m_SerializedFields.contains(name))
		{
			KBRAssert("Field {0} not found in class {1}", name, m_ScriptClass->GetFullName());
			return;
		}

		ScriptEngine::SetManagedFieldValue(
			static_cast<uint64_t>(m_EntityID),
			m_ScriptClass->GetFullName(),
			name, const_cast<void*>(value), maxFieldSize);
	}

    bool ScriptInstance::GetStringFieldValue(const std::string& name, std::string& out) const
    {
	    const auto fieldIt = m_ScriptClass->m_SerializedFields.find(name);
	    if (fieldIt == m_ScriptClass->m_SerializedFields.end() ||
	        fieldIt->second.Type != ScriptFieldType::String)
	    {
	        KBRAssert("Field {0} is not a string field in class {1}", name, m_ScriptClass->GetFullName());
	        return false;
	    }

	    const bool success =  ScriptEngine::GetManagedFieldValue(
            static_cast<uint64_t>(m_EntityID),
            m_ScriptClass->GetFullName(),
            name, s_StringFieldValueBuffer, stringFieldMaxSize);
	    
	    if (!success)
	    {
	        KBRAssert("Failed to get string field value for {0} in class {1}", name, m_ScriptClass->GetFullName());
            return false;
	    }

        out = s_StringFieldValueBuffer;
        return true;
    }

    void ScriptInstance::SetStringFieldValue(const std::string& name, const std::string& value) const
    {
	    const auto fieldIt = m_ScriptClass->m_SerializedFields.find(name);
	    if (fieldIt == m_ScriptClass->m_SerializedFields.end() ||
	        fieldIt->second.Type != ScriptFieldType::String)
	    {
	        KBRAssert("Field {0} is not a string field in class {1}", name, m_ScriptClass->GetFullName());
	        return;
	    }

	    ScriptEngine::SetManagedFieldValue(
            static_cast<uint64_t>(m_EntityID),
            m_ScriptClass->GetFullName(),
            name, const_cast<char*>(value.c_str()), static_cast<int>(value.size() + 1));
    }

	bool ScriptInstance::GetComplexFieldJson(const std::string& name, std::string& outJson) const
	{
		const auto fieldIt = m_ScriptClass->m_SerializedFields.find(name);
		if (fieldIt == m_ScriptClass->m_SerializedFields.end() ||
			(fieldIt->second.Type != ScriptFieldType::Array &&
			 fieldIt->second.Type != ScriptFieldType::Dictionary &&
			 fieldIt->second.Type != ScriptFieldType::Struct))
		{
			KBRAssert("Field {0} is not a complex field in class {1}",
				name, m_ScriptClass->GetFullName());
			return false;
		}

		return ScriptEngine::GetManagedFieldValueJson(
			static_cast<uint64_t>(m_EntityID),
			m_ScriptClass->GetFullName(),
			name, outJson);
	}

	void ScriptInstance::SetComplexFieldJson(const std::string& name, const std::string_view json) const
	{
		const auto fieldIt = m_ScriptClass->m_SerializedFields.find(name);
		if (fieldIt == m_ScriptClass->m_SerializedFields.end() ||
			(fieldIt->second.Type != ScriptFieldType::Array &&
			 fieldIt->second.Type != ScriptFieldType::Dictionary &&
			 fieldIt->second.Type != ScriptFieldType::Struct))
		{
			KBRAssert("Field {0} is not a complex field in class {1}",
				name, m_ScriptClass->GetFullName());
			return;
		}

		ScriptEngine::SetManagedFieldValueJson(
			static_cast<uint64_t>(m_EntityID),
			m_ScriptClass->GetFullName(),
			name, json);
	}
}