#pragma once

#include <string>
#include <array>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <unordered_map>

namespace Kerberos
{
	class ScriptEngine;
	class ScriptInstance;

	// Usable field types in the editor for script components
	enum class ScriptFieldType : uint8_t
	{
		Short,
		Int,
		Long,
		UShort,
		UInt,
		ULong,
		Float,
		Double,
		Bool,
		Char,
		Byte,
		String,

		Vec2,
		Vec3,
		Vec4,

		MaterialRef,
		MeshRef,
		TextureRef,
		AssetHandle,
		PrefabRef,
		EntityRef
	};

	struct ScriptField
	{
		std::string Name;
		ScriptFieldType Type = ScriptFieldType::Int;
	};

	// 40 is the size of std::string on MSVC, which is the largest field type we have
	constexpr static size_t maxFieldSize = 40;
    constexpr static size_t stringFieldMaxSize = 4096;

	struct ScriptFieldInitializer
	{
	public:
		ScriptField Field;

		template<typename T>
		T GetValue() const
		{
		    if constexpr (std::is_same_v<T, std::string>)
			{
				return m_StringData;
			}
		    else
		    {
			    static_assert(sizeof(T) <= maxFieldSize,
			                  "ScriptFieldInitializer can only store field types of size 40 or smaller");
			    return *reinterpret_cast<const T*>(m_Data.data());
		    }
		}

		template<typename T>
		void SetValue(const T& value)
		{
			if constexpr (std::is_same_v<T, std::string>)
			{
				m_StringData = value;
			}
			else
			{
				static_assert(sizeof(T) <= maxFieldSize,
				              "ScriptFieldInitializer can only store field types of size 40 or smaller");
				std::memcpy(m_Data.data(), &value, sizeof(T));
			}
		}

		void ResetValue()
        {
			m_Data.fill(std::byte{ 0 });
		    m_StringData.clear();
		}

	private:
		std::array<std::byte, maxFieldSize> m_Data = { static_cast<std::byte>('0') };
	    std::string m_StringData{};

		friend class ScriptInstance;
	};

	/*
	* Represent a C# class in the scripting system.
	* In the .NET hosting model, class operations are delegated to the managed ScriptGlue bridge.
	*/
	class ScriptClass
	{
	public:
		ScriptClass() = default;
		ScriptClass(std::string classNamespace, std::string className, std::string fullName);

		const std::string& GetFullName() const { return m_FullName; }
		const std::unordered_map<std::string, ScriptField>& GetSerializedFields() const { return m_SerializedFields; }

	private:
		std::string m_ClassNamespace;
		std::string m_ClassName;
		std::string m_FullName;

		/// Fields that should be serialized and visible in the editor
		std::unordered_map<std::string, ScriptField> m_SerializedFields;

		friend class ScriptEngine;
		friend class ScriptInstance;
	};
}