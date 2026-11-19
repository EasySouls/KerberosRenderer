#include "GrassFieldFootprint.hpp"
#include "Profiling/TracyInstrumentation.hpp"

#include <algorithm>
#include <cmath>

namespace Kerberos {

namespace {

constexpr float kMinAxisLengthSq = 1.0e-12f;
constexpr float kMinFieldSize = 1.0e-6f;

glm::vec2 SafeNormalize(const glm::vec2 value, const glm::vec2 fallback)
{
    const float lengthSq = glm::dot(value, value);
    if (lengthSq <= kMinAxisLengthSq)
        return fallback;

    return value / std::sqrt(lengthSq);
}

}

glm::vec2 GrassFieldFootprint::LocalUVToWorldXZ(const glm::vec2 uv) const
{
    KBR_TRACY_FUNCTION();

    const glm::vec2 centered = uv - 0.5f;
    return Center + AxisX * (centered.x * Size.x) + AxisZ * (centered.y * Size.y);
}

glm::vec2 GrassFieldFootprint::WorldXZToLocalUV(const glm::vec2 worldXZ) const
{
    KBR_TRACY_FUNCTION();

    const glm::vec2 delta = worldXZ - Center;
    const glm::vec2 safeSize(
        std::max(std::abs(Size.x), kMinFieldSize),
        std::max(std::abs(Size.y), kMinFieldSize));

    return glm::vec2(
        glm::dot(delta, AxisX) / safeSize.x + 0.5f,
        glm::dot(delta, AxisZ) / safeSize.y + 0.5f);
}

bool GrassFieldFootprint::ContainsWorldXZ(const glm::vec2 worldXZ, const float margin) const
{
    KBR_TRACY_FUNCTION();

    const glm::vec2 uv = WorldXZToLocalUV(worldXZ);
    const glm::vec2 safeSize(
        std::max(std::abs(Size.x), kMinFieldSize),
        std::max(std::abs(Size.y), kMinFieldSize));
    const float safeMargin = std::max(margin, 0.0f);
    const glm::vec2 marginUV = glm::vec2(safeMargin) / safeSize;

    return uv.x >= -marginUV.x && uv.x <= 1.0f + marginUV.x &&
           uv.y >= -marginUV.y && uv.y <= 1.0f + marginUV.y;
}

GrassFieldFootprint GrassFieldFootprint::MakeFootprint(const glm::mat4& world, const glm::vec2 localSize)
{
    KBR_TRACY_FUNCTION();

    GrassFieldFootprint footprint;

    footprint.Center = glm::vec2(world[3].x, world[3].z);

    const glm::vec2 xAxis(world[0].x, world[0].z);
    const glm::vec2 zAxis(world[2].x, world[2].z);
    const float xScale = std::sqrt(std::max(glm::dot(xAxis, xAxis), 0.0f));
    const float zScale = std::sqrt(std::max(glm::dot(zAxis, zAxis), 0.0f));

    footprint.AxisX = SafeNormalize(xAxis, glm::vec2(1.0f, 0.0f));
    footprint.AxisZ = SafeNormalize(zAxis, glm::vec2(0.0f, 1.0f));
    footprint.Size = glm::vec2(
        std::max(std::abs(xScale) * std::abs(localSize.x), kMinFieldSize),
        std::max(std::abs(zScale) * std::abs(localSize.y), kMinFieldSize));

    return footprint;
}

}
