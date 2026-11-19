#pragma once

#include <glm/glm.hpp>

namespace Kerberos {

/// Maps the field's local [0,1]^2 UV space to world XZ.
/// AxisX/AxisZ are unit vectors. Size includes the entity scale.
struct GrassFieldFootprint
{
    glm::vec2 Center{ 0.0f };
    glm::vec2 AxisX{ 1.0f, 0.0f };
    glm::vec2 AxisZ{ 0.0f, 1.0f };
    glm::vec2 Size{ 1.0f };

    [[nodiscard]] glm::vec2 LocalUVToWorldXZ(glm::vec2 uv) const;
    [[nodiscard]] glm::vec2 WorldXZToLocalUV(glm::vec2 worldXZ) const;
    [[nodiscard]] bool ContainsWorldXZ(glm::vec2 worldXZ, float margin = 0.0f) const;

    [[nodiscard]] static GrassFieldFootprint MakeFootprint(const glm::mat4& world, glm::vec2 localSize);
};

}
