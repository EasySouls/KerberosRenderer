#include "Automation/SettingsRegistry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Kerberos::Automation {

namespace {

constexpr std::string_view kBoolType = "bool";
constexpr std::string_view kIntType = "int";
constexpr std::string_view kFloatType = "float";
constexpr std::string_view kEnumType = "enum";

std::string ToLower(std::string value)
{
    std::ranges::transform(value, value.begin(), [](const unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string JoinLabels(const std::vector<std::string>& labels)
{
    std::string result;
    for (size_t index = 0; index < labels.size(); ++index)
    {
        if (index > 0)
            result += ", ";
        result += labels[index];
    }
    return result;
}

bool MatchesFilter(const SettingDescriptor& descriptor, const std::string_view filter)
{
    if (filter.empty())
        return true;

    const std::string loweredFilter = ToLower(std::string(filter));
    return ToLower(descriptor.Name).find(loweredFilter) != std::string::npos ||
        ToLower(descriptor.Category).find(loweredFilter) != std::string::npos;
}

std::string TypeName(const SettingType type)
{
    switch (type)
    {
    case SettingType::Bool:
        return std::string(kBoolType);
    case SettingType::Int:
        return std::string(kIntType);
    case SettingType::Float:
        return std::string(kFloatType);
    case SettingType::Enum:
        return std::string(kEnumType);
    }
    return "unknown";
}

bool GetNumber(const Json& value, double& out)
{
    if (value.is_number())
    {
        out = value.get<double>();
        return std::isfinite(out);
    }
    return false;
}

}

SettingsRegistry& SettingsRegistry::Get()
{
    static SettingsRegistry registry;
    return registry;
}

void SettingsRegistry::Add(SettingDescriptor descriptor)
{
    if (descriptor.Set == nullptr || descriptor.Get == nullptr)
        throw std::logic_error("Setting descriptor must provide get and set functions");

    descriptor.DefaultValue = descriptor.Get();

    const auto existing = std::ranges::find_if(m_Settings, [&descriptor](const SettingDescriptor& setting)
    {
        return setting.Name == descriptor.Name;
    });

    if (existing != m_Settings.end())
        *existing = std::move(descriptor);
    else
        m_Settings.push_back(std::move(descriptor));
}

void SettingsRegistry::AddBool(std::string name,
                               std::string category,
                               std::string description,
                               bool& target,
                               std::function<bool(std::string&)> isAvailable)
{
    Add(SettingDescriptor{
        .Name = std::move(name),
        .Category = std::move(category),
        .Description = std::move(description),
        .Type = SettingType::Bool,
        .Get = [&target]() -> Json { return target; },
        .Set = [&target](const Json& value, std::string& error)
        {
            if (!value.is_boolean())
            {
                error = "Expected a boolean value";
                return false;
            }
            target = value.get<bool>();
            return true;
        },
        .IsAvailable = std::move(isAvailable),
    });
}

void SettingsRegistry::AddInt(std::string name,
                              std::string category,
                              std::string description,
                              std::function<int()> get,
                              std::function<void(int)> set,
                              const int minimum,
                              const int maximum,
                              std::function<bool(std::string&)> isAvailable)
{
    Add(SettingDescriptor{
        .Name = std::move(name),
        .Category = std::move(category),
        .Description = std::move(description),
        .Type = SettingType::Int,
        .Minimum = minimum,
        .Maximum = maximum,
        .Get = [get = std::move(get)]() -> Json { return get(); },
        .Set = [set = std::move(set), minimum, maximum](const Json& value, std::string& error)
        {
            if (!value.is_number_integer())
            {
                error = "Expected an integer value";
                return false;
            }

            const int64_t parsed = value.get<int64_t>();
            if (parsed < minimum || parsed > maximum)
            {
                error = std::format("Value {} is outside the allowed range [{}, {}]", parsed, minimum, maximum);
                return false;
            }

            set(static_cast<int>(parsed));
            return true;
        },
        .IsAvailable = std::move(isAvailable),
    });
}

void SettingsRegistry::AddFloat(std::string name,
                                std::string category,
                                std::string description,
                                float& target,
                                const float minimum,
                                const float maximum,
                                std::function<bool(std::string&)> isAvailable)
{
    Add(SettingDescriptor{
        .Name = std::move(name),
        .Category = std::move(category),
        .Description = std::move(description),
        .Type = SettingType::Float,
        .Minimum = minimum,
        .Maximum = maximum,
        .Get = [&target]() -> Json { return target; },
        .Set = [&target, minimum, maximum](const Json& value, std::string& error)
        {
            double parsed = 0.0;
            if (!GetNumber(value, parsed))
            {
                error = "Expected a finite numeric value";
                return false;
            }

            if (parsed < minimum || parsed > maximum)
            {
                error = std::format("Value {} is outside the allowed range [{}, {}]", parsed, minimum, maximum);
                return false;
            }

            target = static_cast<float>(parsed);
            return true;
        },
        .IsAvailable = std::move(isAvailable),
    });
}

void SettingsRegistry::AddEnum(std::string name,
                               std::string category,
                               std::string description,
                               std::function<int()> get,
                               std::function<void(int)> set,
                               std::vector<std::string> values,
                               std::function<bool(std::string&)> isAvailable)
{
    if (values.empty())
        throw std::logic_error("Enum setting must provide at least one value");

    auto labelsForGet = values;
    auto labelsForSet = values;

    Add(SettingDescriptor{
        .Name = std::move(name),
        .Category = std::move(category),
        .Description = std::move(description),
        .Type = SettingType::Enum,
        .Minimum = 0,
        .Maximum = static_cast<double>(values.size() - 1),
        .EnumValues = std::move(values),
        .Get = [get = std::move(get), labels = std::move(labelsForGet)]() -> Json
        {
            const int value = get();
            if (value >= 0 && value < static_cast<int>(labels.size()))
                return labels[static_cast<size_t>(value)];
            return value;
        },
        .Set = [set = std::move(set), labels = std::move(labelsForSet)](const Json& value, std::string& error)
        {
            if (value.is_string())
            {
                const std::string requested = value.get<std::string>();
                const auto match = std::ranges::find(labels, requested);
                if (match == labels.end())
                {
                    error = std::format("Unknown enum value '{}'. Expected one of: {}",
                                        requested, JoinLabels(labels));
                    return false;
                }
                set(static_cast<int>(std::distance(labels.begin(), match)));
                return true;
            }

            if (value.is_number_integer())
            {
                const int64_t parsed = value.get<int64_t>();
                if (parsed < 0 || parsed >= static_cast<int64_t>(labels.size()))
                {
                    error = std::format("Enum index {} is outside [0, {}]", parsed, labels.size() - 1);
                    return false;
                }
                set(static_cast<int>(parsed));
                return true;
            }

            error = "Expected an enum label string or index";
            return false;
        },
        .IsAvailable = std::move(isAvailable),
    });
}

const SettingDescriptor* SettingsRegistry::Find(const std::string_view name) const
{
    const auto match = std::ranges::find_if(m_Settings, [name](const SettingDescriptor& descriptor)
    {
        return descriptor.Name == name;
    });
    return match == m_Settings.end() ? nullptr : &*match;
}

SettingDescriptor* SettingsRegistry::FindMutable(const std::string_view name)
{
    const auto match = std::ranges::find_if(m_Settings, [name](const SettingDescriptor& descriptor)
    {
        return descriptor.Name == name;
    });
    return match == m_Settings.end() ? nullptr : &*match;
}

std::vector<const SettingDescriptor*> SettingsRegistry::List(const std::string_view filter) const
{
    std::vector<const SettingDescriptor*> result;
    result.reserve(m_Settings.size());
    for (const SettingDescriptor& descriptor : m_Settings)
    {
        if (MatchesFilter(descriptor, filter))
            result.push_back(&descriptor);
    }
    return result;
}

Json SettingsRegistry::Describe(const SettingDescriptor& descriptor)
{
    Json result{
        { "name", descriptor.Name },
        { "category", descriptor.Category },
        { "description", descriptor.Description },
        { "type", TypeName(descriptor.Type) },
        { "value", descriptor.Get() },
        { "default", descriptor.DefaultValue },
        { "available", true },
    };

    if (descriptor.Minimum)
        result["min"] = *descriptor.Minimum;
    if (descriptor.Maximum)
        result["max"] = *descriptor.Maximum;
    if (!descriptor.EnumValues.empty())
        result["values"] = descriptor.EnumValues;

    if (descriptor.IsAvailable)
    {
        std::string reason;
        if (!descriptor.IsAvailable(reason))
        {
            result["available"] = false;
            result["unavailableReason"] = reason;
        }
    }

    return result;
}

Json SettingsRegistry::GetAll() const
{
    Json result = Json::object();
    for (const SettingDescriptor& descriptor : m_Settings)
        result[descriptor.Name] = descriptor.Get();
    return result;
}

Json SettingsRegistry::Snapshot() const
{
    return GetAll();
}

bool SettingsRegistry::SetValue(const std::string_view name, const Json& value, std::string& error) const
{
    const SettingDescriptor* descriptor = Find(name);
    if (descriptor == nullptr)
    {
        error = std::format("Unknown setting '{}'", name);
        return false;
    }

    if (descriptor->IsAvailable)
    {
        std::string reason;
        if (!descriptor->IsAvailable(reason))
        {
            error = std::format("Setting '{}' is unavailable: {}", name, reason);
            return false;
        }
    }

    if (!descriptor->Set(value, error))
    {
        error = std::format("{} ({})", error, name);
        return false;
    }

    return true;
}

bool SettingsRegistry::Restore(const Json& snapshot, Json& errors) const
{
    errors = Json::array();
    if (!snapshot.is_object())
    {
        errors.push_back("Settings snapshot must be a JSON object");
        return false;
    }

    bool success = true;
    for (const auto& [name, value] : snapshot.items())
    {
        // Unavailable settings were not changed by a benchmark, so they
        // are skipped rather than reported as restore failures.
        if (const SettingDescriptor* descriptor = Find(name);
            descriptor != nullptr && descriptor->IsAvailable)
        {
            std::string reason;
            if (!descriptor->IsAvailable(reason))
                continue;
        }

        std::string error;
        if (!SetValue(name, value, error))
        {
            success = false;
            errors.push_back(error);
        }
    }
    return success;
}

void SettingsRegistry::ResetToDefaults() const
{
    for (const SettingDescriptor& descriptor : m_Settings)
    {
        std::string error;
        descriptor.Set(descriptor.DefaultValue, error);
    }
}

void SettingsRegistry::Clear()
{
    m_Settings.clear();
}

}
