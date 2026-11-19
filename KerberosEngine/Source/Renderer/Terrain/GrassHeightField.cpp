#include "GrassHeightField.hpp"

#include "Profiling/TracyInstrumentation.hpp"

#include <algorithm>
#include <cmath>

namespace Kerberos {

namespace {
constexpr float kMinNormalLengthSq = 1.0e-12f;
}

bool GrassHeightField::IsValid() const
{
    return Width > 0 && Height > 0 &&
           Texels.size() == static_cast<size_t>(Width) * static_cast<size_t>(Height);
}

glm::vec4 GrassHeightField::SampleHeightNormal(glm::vec2 uv) const
{
    KBR_TRACY_FUNCTION();
    
    if (!IsValid())
        return glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);

    // Clamp to half-texel centers, not [0, 1], to avoid edge extrapolation.
    const glm::vec2 texelSize(1.0f / static_cast<float>(Width),
                              1.0f / static_cast<float>(Height));
    const glm::vec2 halfTexel = texelSize * 0.5f;
    uv = glm::clamp(uv, halfTexel, glm::vec2(1.0f) - halfTexel);

    const float x = uv.x * static_cast<float>(Width) - 0.5f;
    const float y = uv.y * static_cast<float>(Height) - 0.5f;

    const int x0 = std::max(static_cast<int>(std::floor(x)), 0);
    const int y0 = std::max(static_cast<int>(std::floor(y)), 0);
    const int x1 = std::min(x0 + 1, static_cast<int>(Width) - 1);
    const int y1 = std::min(y0 + 1, static_cast<int>(Height) - 1);

    const float tx = x - std::floor(x);
    const float ty = y - std::floor(y);

    const glm::vec4 a = Texels[static_cast<size_t>(y0) * Width + x0];
    const glm::vec4 b = Texels[static_cast<size_t>(y0) * Width + x1];
    const glm::vec4 c = Texels[static_cast<size_t>(y1) * Width + x0];
    const glm::vec4 d = Texels[static_cast<size_t>(y1) * Width + x1];

    glm::vec4 result = glm::mix(glm::mix(a, b, tx), glm::mix(c, d, tx), ty);

    const glm::vec3 normal(result.y, result.z, result.w);
    const float normalLengthSq = glm::dot(normal, normal);
    const glm::vec3 normalizedNormal = normalLengthSq > kMinNormalLengthSq
        ? normal / std::sqrt(normalLengthSq)
        : glm::vec3(0.0f, 1.0f, 0.0f);

    return glm::vec4(result.x, normalizedNormal.x, normalizedNormal.y, normalizedNormal.z);
}

glm::vec4 GrassHeightField::SampleWorld(const glm::vec2 worldXZ) const
{
    KBR_TRACY_FUNCTION();
    
    return SampleHeightNormal(Footprint.WorldXZToLocalUV(worldXZ));
}

float GrassHeightField::SampleHeight(const glm::vec2 uv) const
{
    KBR_TRACY_FUNCTION();
    
    return SampleHeightNormal(uv).x;
}

glm::vec3 GrassHeightField::SampleNormal(const glm::vec2 uv) const
{
    KBR_TRACY_FUNCTION();
    
    const glm::vec4 sample = SampleHeightNormal(uv);
    return glm::vec3(sample.y, sample.z, sample.w);
}

}
