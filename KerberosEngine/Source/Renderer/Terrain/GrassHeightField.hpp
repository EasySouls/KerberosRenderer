#pragma once

#include "GrassFieldFootprint.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace Kerberos {

/// Canonical baked heightfield used by the runtime. The runtime never needs
/// to know which ground source produced it.
struct GrassHeightField
{
    uint32_t Width = 0;
    uint32_t Height = 0;
    GrassFieldFootprint Footprint;

    /// x = world height, yzw = world normal.
    std::vector<glm::vec4> Texels;

    float MinHeight = 0.0f;
    float MaxHeight = 0.0f;

    [[nodiscard]] bool IsValid() const;

    /// Bilinear sample returning (height, normal.xyz). Re-normalizes the normal.
    [[nodiscard]] glm::vec4 SampleHeightNormal(glm::vec2 uv) const;

    /// Converts world XZ through the footprint and samples.
    [[nodiscard]] glm::vec4 SampleWorld(glm::vec2 worldXZ) const;

    [[nodiscard]] float SampleHeight(glm::vec2 uv) const;
    [[nodiscard]] glm::vec3 SampleNormal(glm::vec2 uv) const;
};

}
