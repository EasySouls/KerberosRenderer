#pragma once

#include <string>
#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace Kerberos {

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
		EntityRef,
		SoundRef,

		/// Complex fields are stored as managed JSON in ScriptFieldInitializer.
		Array,
		Dictionary,
		Struct
	};

	/// Recursive description of a script field type. Complex kinds reference
	/// nested element/key/value types, struct kinds carry their ordered public
	/// member list.
	struct ScriptTypeInfo
	{
		ScriptFieldType Type = ScriptFieldType::Int;
		std::string TypeName;
		std::shared_ptr<const ScriptTypeInfo> Element;	// Array element
		std::shared_ptr<const ScriptTypeInfo> Key;		// Dictionary key
		std::shared_ptr<const ScriptTypeInfo> Value;	// Dictionary value
		std::vector<std::pair<std::string, std::shared_ptr<const ScriptTypeInfo>>> Members;
		std::string Signature;
	};

	struct ScriptField
	{
		std::string Name;
		ScriptFieldType Type = ScriptFieldType::Int;
		std::shared_ptr<const ScriptTypeInfo> TypeInfo;
		/// Stable representation of the full (nested) type. Used to detect
		/// retyped fields such as List<int> -> List<EnemyWaveInfo>.
		std::string Signature;
	};

	/// Generic authored value used by the editor and the serializer for
	/// arrays, dictionaries, and user-defined structs. Scalars are stored in
	/// the matching member; complex kinds use the vectors below.
	struct ScriptValue
	{
		ScriptFieldType Kind = ScriptFieldType::Int;

		bool BoolValue = false;
		int64_t IntValue = 0;
		uint64_t UIntValue = 0;
		double DoubleValue = 0.0;
		std::string StringValue;
		glm::vec4 VectorValue{ 0.0f };

		/// Array elements.
		std::vector<ScriptValue> Elements;

		/// Struct members. MemberNames is parallel to MemberValues and mirrors
		/// the schema member order.
		std::vector<std::string> MemberNames;
		std::vector<ScriptValue> MemberValues;

		/// Dictionary entries. Keys and Values are parallel.
		std::vector<ScriptValue> Keys;
		std::vector<ScriptValue> Values;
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
			m_ComplexJson.clear();
		}

		/// Replaces the raw value buffer with the given bytes. Used when a
		/// newly added field is seeded from its managed default value.
		void SetRawValue(const void* data, const size_t size)
		{
			ResetValue();
			if (data == nullptr || size == 0)
				return;

			std::memcpy(m_Data.data(), data, std::min(size, m_Data.size()));
		}

		const std::string& GetComplexJson() const { return m_ComplexJson; }
		void SetComplexJson(std::string json)
		{
			ResetValue();
			m_ComplexJson = std::move(json);
		}
		bool HasComplexValue() const { return !m_ComplexJson.empty(); }

	private:
		std::array<std::byte, maxFieldSize> m_Data = { static_cast<std::byte>('0') };
	    std::string m_StringData{};
		std::string m_ComplexJson{};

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
		const std::vector<std::string>& GetSerializedFieldOrder() const { return m_SerializedFieldOrder; }

	private:
		std::string m_ClassNamespace;
		std::string m_ClassName;
		std::string m_FullName;

		/// Fields that should be serialized and visible in the editor
		std::unordered_map<std::string, ScriptField> m_SerializedFields;
		/// Field names in C# declaration order, for stable inspector order.
		std::vector<std::string> m_SerializedFieldOrder;

		friend class ScriptEngine;
		friend class ScriptInstance;
	};
}
