#include "Scripting/ScriptClass.hpp"
#include "Scripting/ScriptFieldValue.hpp"
#include "Serialization/ScriptFieldSerializer.hpp"

#include <gtest/gtest.h>
#include <json.hpp>

#include <yaml-cpp/yaml.h>

#include <string>
#include <unordered_map>
#include <utility>

namespace {

Kerberos::ScriptFieldInitializer MakeStringInitializer(const std::string& value)
{
	Kerberos::ScriptFieldInitializer initializer;
	initializer.Field.Name = "Message";
	initializer.Field.Type = Kerberos::ScriptFieldType::String;
	initializer.SetValue<std::string>(value);
	return initializer;
}

}

TEST(ScriptFieldTest, StringSetGetRoundTrip)
{
	const Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer("Hello, Kerberos!");
	EXPECT_EQ(initializer.GetValue<std::string>(), "Hello, Kerberos!");
}

TEST(ScriptFieldTest, EmptyStringRoundTrip)
{
	const Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer("");
	EXPECT_TRUE(initializer.GetValue<std::string>().empty());
}

TEST(ScriptFieldTest, CopyAndMovePreserveString)
{
	const Kerberos::ScriptFieldInitializer original = MakeStringInitializer("original value");

	const Kerberos::ScriptFieldInitializer copy = original;
	EXPECT_EQ(copy.GetValue<std::string>(), "original value");

	Kerberos::ScriptFieldInitializer movable = copy;
	const Kerberos::ScriptFieldInitializer moved = std::move(movable);
	EXPECT_EQ(moved.GetValue<std::string>(), "original value");
}

TEST(ScriptFieldTest, ResetValueClearsString)
{
	Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer("clear me");
	initializer.ResetValue();

	EXPECT_TRUE(initializer.GetValue<std::string>().empty());
}

TEST(ScriptFieldTest, ResetValueKeepsNonStringBehaviour)
{
	Kerberos::ScriptFieldInitializer initializer;
	initializer.Field.Type = Kerberos::ScriptFieldType::Int;
	initializer.SetValue<int>(1234);

	ASSERT_EQ(initializer.GetValue<int>(), 1234);

	initializer.ResetValue();
	EXPECT_EQ(initializer.GetValue<int>(), 0);
}

TEST(ScriptFieldTest, SetRawValueSeedsAndClearsStringStorage)
{
	Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer("stale");
	initializer.Field.Type = Kerberos::ScriptFieldType::Float;

	const float defaultValue = 0.003f;
	initializer.SetRawValue(&defaultValue, sizeof(defaultValue));

	EXPECT_EQ(initializer.GetValue<float>(), defaultValue);
	EXPECT_TRUE(initializer.GetValue<std::string>().empty());

	const char truncated[4] = { 1, 2, 3, 4 };
	initializer.Field.Type = Kerberos::ScriptFieldType::Int;
	initializer.SetRawValue(truncated, sizeof(truncated));

	EXPECT_EQ(initializer.GetValue<int>(), 0x04030201);
}

TEST(ScriptFieldTest, YamlRoundTripPreservesString)
{
	const Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer("A string with spaces");

	YAML::Emitter out;
	out << YAML::BeginMap;
	Kerberos::ScriptFieldSerializer::Serialize(out, initializer);
	out << YAML::EndMap;
	ASSERT_TRUE(out.good());

	const YAML::Node node = YAML::Load(out.c_str());

	Kerberos::ScriptFieldInitializer loaded;
	loaded.Field = initializer.Field;
	Kerberos::ScriptFieldSerializer::Deserialize(node, loaded);

	EXPECT_EQ(loaded.GetValue<std::string>(), "A string with spaces");
}

TEST(ScriptFieldTest, YamlRoundTripPreservesLongString)
{
	const std::string longValue(1024, 'x');
	const Kerberos::ScriptFieldInitializer initializer = MakeStringInitializer(longValue);

	YAML::Emitter out;
	out << YAML::BeginMap;
	Kerberos::ScriptFieldSerializer::Serialize(out, initializer);
	out << YAML::EndMap;
	ASSERT_TRUE(out.good());

	const YAML::Node node = YAML::Load(out.c_str());

	Kerberos::ScriptFieldInitializer loaded;
	loaded.Field = initializer.Field;
	Kerberos::ScriptFieldSerializer::Deserialize(node, loaded);

	EXPECT_EQ(loaded.GetValue<std::string>(), longValue);
}

TEST(ScriptFieldTest, CopiedInitializerMapsKeepDistinctStrings)
{
	const std::unordered_map<std::string, Kerberos::ScriptFieldInitializer> firstEntity{
		{ "Message", MakeStringInitializer("first entity") }
	};
	const std::unordered_map<std::string, Kerberos::ScriptFieldInitializer> secondEntity{
		{ "Message", MakeStringInitializer("second entity") }
	};

	const auto copiedEntity = firstEntity;

	ASSERT_EQ(copiedEntity.at("Message").GetValue<std::string>(), "first entity");
	ASSERT_EQ(secondEntity.at("Message").GetValue<std::string>(), "second entity");
}

namespace {

std::shared_ptr<Kerberos::ScriptTypeInfo> MakePrimitiveType(Kerberos::ScriptFieldType type)
{
	auto info = std::make_shared<Kerberos::ScriptTypeInfo>();
	info->Type = type;
	return info;
}

std::shared_ptr<Kerberos::ScriptTypeInfo> MakeEnemyWaveInfoType()
{
	auto info = std::make_shared<Kerberos::ScriptTypeInfo>();
	info->Type = Kerberos::ScriptFieldType::Struct;
	info->TypeName = "StarsOfRedemption.EnemyWaveInfo";
	info->Members.emplace_back("PrefabID", MakePrimitiveType(Kerberos::ScriptFieldType::PrefabRef));
	info->Members.emplace_back("SpawnPos", MakePrimitiveType(Kerberos::ScriptFieldType::Vec3));
	return info;
}

std::shared_ptr<Kerberos::ScriptTypeInfo> MakeWaveArrayType()
{
	auto info = std::make_shared<Kerberos::ScriptTypeInfo>();
	info->Type = Kerberos::ScriptFieldType::Array;
	info->Element = MakeEnemyWaveInfoType();
	return info;
}

std::shared_ptr<Kerberos::ScriptTypeInfo> MakeWavesArrayType()
{
	auto info = std::make_shared<Kerberos::ScriptTypeInfo>();
	info->Type = Kerberos::ScriptFieldType::Array;
	info->Element = MakeWaveArrayType();
	return info;
}

}

TEST(ScriptFieldValueTest, ParsesNestedArrayOfStructs)
{
	const auto type = MakeWavesArrayType();
	const std::string json = R"([[{"PrefabID":42,"SpawnPos":[1.0,2.0,3.0]}]])";

	Kerberos::ScriptValue value;
	std::string error;
	ASSERT_TRUE(Kerberos::ScriptFieldValue::ParseValue(json, *type, value, &error)) << error;

	ASSERT_EQ(value.Elements.size(), 1u);
	ASSERT_EQ(value.Elements[0].Elements.size(), 1u);

	const Kerberos::ScriptValue& enemy = value.Elements[0].Elements[0];
	ASSERT_EQ(enemy.Kind, Kerberos::ScriptFieldType::Struct);
	ASSERT_EQ(enemy.MemberValues.size(), 2u);
	EXPECT_EQ(enemy.MemberValues[0].UIntValue, 42u);
	EXPECT_FLOAT_EQ(enemy.MemberValues[1].VectorValue.x, 1.0f);
	EXPECT_FLOAT_EQ(enemy.MemberValues[1].VectorValue.y, 2.0f);
	EXPECT_FLOAT_EQ(enemy.MemberValues[1].VectorValue.z, 3.0f);
}

TEST(ScriptFieldValueTest, WritesNestedArrayOfStructs)
{
	const auto type = MakeWavesArrayType();
	const std::string json = R"([[{"PrefabID":42,"SpawnPos":[1.0,2.0,3.0]}]])";

	Kerberos::ScriptValue value;
	ASSERT_TRUE(Kerberos::ScriptFieldValue::ParseValue(json, *type, value, nullptr));

	const std::string written = Kerberos::ScriptFieldValue::WriteValueJson(value, *type);
	const auto roundTrip = nlohmann::json::parse(written);
	const auto original = nlohmann::json::parse(json);
	EXPECT_EQ(roundTrip, original);
}

TEST(ScriptFieldValueTest, ParsesClassSchema)
{
	const std::string schema = R"({
		"fields": [
			{
				"name": "Waves",
				"type": {
					"kind": "Array",
					"element": {
						"kind": "Array",
						"element": {
							"kind": "Struct",
							"typeName": "StarsOfRedemption.EnemyWaveInfo",
							"members": [
								{ "name": "PrefabID", "type": { "kind": "PrefabRef" } },
								{ "name": "SpawnPos", "type": { "kind": "Vector3" } }
							]
						}
					}
				}
			}
		]
	})";

	std::vector<Kerberos::ScriptField> fields;
	std::string error;
	ASSERT_TRUE(Kerberos::ScriptFieldValue::ParseClassSchema(schema, fields, &error)) << error;
	ASSERT_EQ(fields.size(), 1u);
	EXPECT_EQ(fields[0].Name, "Waves");
	EXPECT_EQ(fields[0].Type, Kerberos::ScriptFieldType::Array);
	ASSERT_TRUE(fields[0].TypeInfo);
	ASSERT_TRUE(fields[0].TypeInfo->Element);
	EXPECT_EQ(fields[0].TypeInfo->Element->Type, Kerberos::ScriptFieldType::Array);
	ASSERT_TRUE(fields[0].TypeInfo->Element->Element);
	EXPECT_EQ(fields[0].TypeInfo->Element->Element->Type, Kerberos::ScriptFieldType::Struct);
	EXPECT_EQ(fields[0].TypeInfo->Element->Element->Members.size(), 2u);
	EXPECT_FALSE(fields[0].Signature.empty());
}

TEST(ScriptFieldValueTest, DefaultValueIncludesStructMembers)
{
	const auto type = MakeWavesArrayType();
	const Kerberos::ScriptValue value = Kerberos::ScriptFieldValue::MakeDefaultValue(*type);
	EXPECT_EQ(value.Kind, Kerberos::ScriptFieldType::Array);
	EXPECT_TRUE(value.Elements.empty());
}

TEST(ScriptFieldValueTest, ParsesIntegerKeyedDictionary)
{
	auto type = std::make_shared<Kerberos::ScriptTypeInfo>();
	type->Type = Kerberos::ScriptFieldType::Dictionary;
	type->Key = MakePrimitiveType(Kerberos::ScriptFieldType::Int);
	type->Value = MakePrimitiveType(Kerberos::ScriptFieldType::String);

	const std::string json = R"([{"Key":1,"Value":"one"},{"Key":2,"Value":"two"}])";
	Kerberos::ScriptValue value;
	std::string error;
	ASSERT_TRUE(Kerberos::ScriptFieldValue::ParseValue(json, *type, value, &error)) << error;
	ASSERT_EQ(value.Keys.size(), 2u);
	EXPECT_EQ(value.Keys[0].IntValue, 1);
	EXPECT_EQ(value.Values[1].StringValue, "two");

	const std::string written = Kerberos::ScriptFieldValue::WriteValueJson(value, *type);
	EXPECT_TRUE(nlohmann::json::parse(written) == nlohmann::json::parse(json));
}

TEST(ScriptFieldValueTest, DefaultStructValueHasSchemaMembers)
{
	const auto type = MakeEnemyWaveInfoType();
	const Kerberos::ScriptValue value = Kerberos::ScriptFieldValue::MakeDefaultValue(*type);
	ASSERT_EQ(value.MemberNames.size(), 2u);
	ASSERT_EQ(value.MemberValues.size(), 2u);
	EXPECT_EQ(value.MemberNames[0], "PrefabID");
	EXPECT_EQ(value.MemberValues[0].Kind, Kerberos::ScriptFieldType::PrefabRef);
	EXPECT_EQ(value.MemberValues[0].UIntValue, 0u);
	EXPECT_EQ(value.MemberValues[1].Kind, Kerberos::ScriptFieldType::Vec3);
}

TEST(ScriptFieldTest, ComplexYamlRoundTripPreservesJson)
{
	Kerberos::ScriptFieldInitializer initializer;
	initializer.Field.Name = "Waves";
	initializer.Field.Type = Kerberos::ScriptFieldType::Array;
	initializer.Field.TypeInfo = MakeWavesArrayType();
	initializer.SetComplexJson(R"([[{"PrefabID":7,"SpawnPos":[1.0,2.0,3.0]}]])");

	YAML::Emitter out;
	out << YAML::BeginMap;
	Kerberos::ScriptFieldSerializer::Serialize(out, initializer);
	out << YAML::EndMap;
	ASSERT_TRUE(out.good());

	const YAML::Node node = YAML::Load(out.c_str());

	Kerberos::ScriptFieldInitializer loaded;
	loaded.Field.Name = initializer.Field.Name;
	loaded.Field.Type = Kerberos::ScriptFieldType::Array;
	loaded.Field.TypeInfo = initializer.Field.TypeInfo;
	Kerberos::ScriptFieldSerializer::Deserialize(node, loaded);

	EXPECT_EQ(loaded.GetComplexJson(), initializer.GetComplexJson());

	Kerberos::ScriptValue value;
	ASSERT_TRUE(Kerberos::ScriptFieldValue::ParseValue(
		loaded.GetComplexJson(), *loaded.Field.TypeInfo, value, nullptr));
	ASSERT_EQ(value.Elements.size(), 1u);
}

TEST(ScriptFieldTest, ResetValueClearsComplexJson)
{
	Kerberos::ScriptFieldInitializer initializer;
	initializer.Field.Type = Kerberos::ScriptFieldType::Array;
	initializer.SetComplexJson("[]");
	EXPECT_TRUE(initializer.HasComplexValue());

	initializer.ResetValue();
	EXPECT_FALSE(initializer.HasComplexValue());
	EXPECT_TRUE(initializer.GetComplexJson().empty());
}

TEST(ScriptFieldTest, SoundRefYamlRoundTrip)
{
	Kerberos::ScriptFieldInitializer initializer;
	initializer.Field.Name = "HitSound";
	initializer.Field.Type = Kerberos::ScriptFieldType::SoundRef;
	initializer.SetValue<uint64_t>(0x123456789ABCDEF0ull);

	YAML::Emitter out;
	out << YAML::BeginMap;
	Kerberos::ScriptFieldSerializer::Serialize(out, initializer);
	out << YAML::EndMap;
	ASSERT_TRUE(out.good());

	const YAML::Node node = YAML::Load(out.c_str());

	Kerberos::ScriptFieldInitializer loaded;
	loaded.Field = initializer.Field;
	Kerberos::ScriptFieldSerializer::Deserialize(node, loaded);

	EXPECT_EQ(loaded.GetValue<uint64_t>(), 0x123456789ABCDEF0ull);
}
