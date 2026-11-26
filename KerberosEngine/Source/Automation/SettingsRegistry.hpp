#pragma once

#include "Automation/Json.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kerberos::Automation {

enum class SettingType
{
    Bool,
    Int,
    Float,
    Enum
};

struct SettingDescriptor
{
    std::string Name;
    std::string Category;
    std::string Description;
    SettingType Type = SettingType::Float;
    Json DefaultValue = nullptr;
    std::optional<double> Minimum;
    std::optional<double> Maximum;
    std::vector<std::string> EnumValues;
    std::function<Json()> Get;
    std::function<bool(const Json&, std::string&)> Set;
    /// Returns false with a human-readable reason when the setting exists
    /// but the active device cannot use it.
    std::function<bool(std::string&)> IsAvailable;
};

/// Process-wide registry of runtime-changeable settings. It stores typed
/// accessors that point at the renderer's existing globals, so the editor
/// debug window and automation commands always observe the same value.
class SettingsRegistry
{
public:
    static SettingsRegistry& Get();

    void AddBool(std::string name,
                 std::string category,
                 std::string description,
                 bool& target,
                 std::function<bool(std::string&)> isAvailable = {});

    void AddInt(std::string name,
                std::string category,
                std::string description,
                std::function<int()> get,
                std::function<void(int)> set,
                int minimum,
                int maximum,
                std::function<bool(std::string&)> isAvailable = {});

    void AddFloat(std::string name,
                  std::string category,
                  std::string description,
                  float& target,
                  float minimum,
                  float maximum,
                  std::function<bool(std::string&)> isAvailable = {});

    void AddEnum(std::string name,
                 std::string category,
                 std::string description,
                 std::function<int()> get,
                 std::function<void(int)> set,
                 std::vector<std::string> values,
                 std::function<bool(std::string&)> isAvailable = {});

    [[nodiscard]] const SettingDescriptor* Find(std::string_view name) const;
    [[nodiscard]] std::vector<const SettingDescriptor*> List(std::string_view filter = {}) const;

    [[nodiscard]] static Json Describe(const SettingDescriptor& descriptor);
    [[nodiscard]] Json GetAll() const;
    [[nodiscard]] Json Snapshot() const;

    /// Applies one value. The setting's availability and the value's type,
    /// range and enum membership are validated before the setter runs.
    bool SetValue(std::string_view name, const Json& value, std::string& error) const;
    bool Restore(const Json& snapshot, Json& errors) const;
    void ResetToDefaults() const;

    /// Removes all registrations. Intended for tests. 
    /// The production registry lives for the process lifetime.
    void Clear();

private:
    void Add(SettingDescriptor descriptor);
    [[nodiscard]] SettingDescriptor* FindMutable(std::string_view name);

    std::vector<SettingDescriptor> m_Settings;
};

}
