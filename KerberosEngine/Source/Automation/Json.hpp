#pragma once

#include <json.hpp>

namespace Kerberos::Automation {

/// Single aliasing point for the JSON implementation. tinygltf ships
/// nlohmann/json as a header-only dependency, so the automation layer can
/// use strict JSON without adding another third-party dependency.
using Json = nlohmann::json;

}
