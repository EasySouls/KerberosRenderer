#include "Scripting/ScriptClass.hpp"
#include "Serialization/ScriptFieldSerializer.hpp"

#include <gtest/gtest.h>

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
