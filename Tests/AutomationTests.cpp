#include "Automation/MetricStats.hpp"
#include "Automation/SettingsRegistry.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace Kerberos::Automation::Tests {

TEST(SettingsRegistryTests, BoolRoundTrip)
{
    SettingsRegistry& registry = SettingsRegistry::Get();
    registry.Clear();
    bool value = false;
    registry.AddBool("test.bool", "Test", "A test boolean", value);

    std::string error;
    ASSERT_TRUE(registry.SetValue("test.bool", true, error)) << error;
    EXPECT_TRUE(value);
    EXPECT_EQ(registry.Find("test.bool")->Get(), true);

    EXPECT_FALSE(registry.SetValue("test.bool", "true", error));
    EXPECT_FALSE(error.empty());
}

TEST(SettingsRegistryTests, IntRangeAndFloatRange)
{
    SettingsRegistry& registry = SettingsRegistry::Get();
    registry.Clear();
    int integer = 2;
    registry.AddInt("test.int", "Test", "A test integer",
                    [&integer]() { return integer; },
                    [&integer](const int next) { integer = next; },
                    -5, 5);

    std::string error;
    ASSERT_TRUE(registry.SetValue("test.int", 4, error)) << error;
    EXPECT_EQ(integer, 4);
    EXPECT_FALSE(registry.SetValue("test.int", 6, error));
    EXPECT_FALSE(error.empty());

    float number = 1.5f;
    registry.AddFloat("test.float", "Test", "A test float", number, 0.0f, 2.0f);
    ASSERT_TRUE(registry.SetValue("test.float", 0.75, error)) << error;
    EXPECT_FLOAT_EQ(number, 0.75f);
    EXPECT_FALSE(registry.SetValue("test.float", -1.0, error));
}

TEST(SettingsRegistryTests, EnumUsesLabelsAndIndices)
{
    SettingsRegistry& registry = SettingsRegistry::Get();
    registry.Clear();
    int mode = 0;
    registry.AddEnum("test.enum", "Test", "A test enum",
                     [&mode]() { return mode; },
                     [&mode](const int next) { mode = next; },
                     { "off", "on", "auto" });

    std::string error;
    ASSERT_TRUE(registry.SetValue("test.enum", "auto", error)) << error;
    EXPECT_EQ(mode, 2);
    ASSERT_TRUE(registry.SetValue("test.enum", 1, error)) << error;
    EXPECT_EQ(mode, 1);
    EXPECT_FALSE(registry.SetValue("test.enum", "missing", error));
    EXPECT_FALSE(registry.SetValue("test.enum", 9, error));
}

TEST(SettingsRegistryTests, SnapshotRestoreAndUnavailable)
{
    SettingsRegistry& registry = SettingsRegistry::Get();
    registry.Clear();
    bool value = false;
    registry.AddBool("test.snapshot", "Test", "A snapshot boolean", value);
    registry.AddBool("test.unavailable", "Test", "An unavailable boolean", value,
                     [](std::string& reason)
                     {
                         reason = "not supported";
                         return false;
                     });

    std::string error;
    ASSERT_TRUE(registry.SetValue("test.snapshot", true, error)) << error;
    const Json snapshot = registry.Snapshot();
    ASSERT_TRUE(registry.SetValue("test.snapshot", false, error)) << error;

    Json errors;
    ASSERT_TRUE(registry.Restore(snapshot, errors)) << errors.dump();
    EXPECT_TRUE(value);

    EXPECT_FALSE(registry.SetValue("test.unavailable", true, error));
    EXPECT_NE(error.find("unavailable"), std::string::npos);
}

TEST(MetricStatsTests, ComputesSummaryStatistics)
{
    std::vector<double> values{ 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0 };
    const MetricStats stats = ComputeMetricStats(values);

    EXPECT_EQ(stats.Count, 10u);
    EXPECT_DOUBLE_EQ(stats.Mean, 5.5);
    EXPECT_DOUBLE_EQ(stats.Median, 5.0);
    EXPECT_DOUBLE_EQ(stats.P95, 10.0);
    EXPECT_DOUBLE_EQ(stats.P99, 10.0);
    EXPECT_DOUBLE_EQ(stats.Min, 1.0);
    EXPECT_DOUBLE_EQ(stats.Max, 10.0);
    EXPECT_GT(stats.StdDev, 0.0);
}

TEST(MetricStatsTests, IgnoresNonFiniteSamples)
{
    std::vector<double> values{ 2.0, std::numeric_limits<double>::quiet_NaN(), 4.0 };
    const MetricStats stats = ComputeMetricStats(values);

    EXPECT_EQ(stats.Count, 2u);
    EXPECT_DOUBLE_EQ(stats.Mean, 3.0);
    EXPECT_DOUBLE_EQ(stats.Min, 2.0);
    EXPECT_DOUBLE_EQ(stats.Max, 4.0);
}

}
