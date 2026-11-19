#include "HeightmapGroundSampler.hpp"
#include "Profiling/TracyInstrumentation.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Kerberos {

namespace {
constexpr float kMinWorldSize = 1.0e-4f;
}

HeightmapGroundSampler::HeightmapGroundSampler(HeightmapData data,
                                               const HeightmapGroundSamplerDesc& desc)
    : m_Data(std::move(data))
    , m_Desc(desc)
{
}

float HeightmapGroundSampler::SampleRaw(const glm::vec2 uv) const
{
    KBR_TRACY_FUNCTION();
    
    if (!m_Data.IsValid())
        return 0.0f;

    const glm::vec2 texelSize(1.0f / static_cast<float>(m_Data.Width),
                              1.0f / static_cast<float>(m_Data.Height));
    const glm::vec2 halfTexel = texelSize * 0.5f;
    const glm::vec2 clampedUV = glm::clamp(uv, halfTexel, glm::vec2(1.0f) - halfTexel);

    const float x = clampedUV.x * static_cast<float>(m_Data.Width) - 0.5f;
    const float y = clampedUV.y * static_cast<float>(m_Data.Height) - 0.5f;

    const int x0 = std::max(static_cast<int>(std::floor(x)), 0);
    const int y0 = std::max(static_cast<int>(std::floor(y)), 0);
    const int x1 = std::min(x0 + 1, static_cast<int>(m_Data.Width) - 1);
    const int y1 = std::min(y0 + 1, static_cast<int>(m_Data.Height) - 1);

    const float tx = x - std::floor(x);
    const float ty = y - std::floor(y);

    const auto at = [&](const int px, const int py) -> float
    {
        return m_Data.Values[static_cast<size_t>(py) * m_Data.Width + px];
    };

    const float a = at(x0, y0);
    const float b = at(x1, y0);
    const float c = at(x0, y1);
    const float d = at(x1, y1);

    return glm::mix(glm::mix(a, b, tx), glm::mix(c, d, tx), ty);
}

GrassGroundSample HeightmapGroundSampler::Sample(const glm::vec2 worldXZ) const
{
    KBR_TRACY_FUNCTION();
    
    if (!m_Data.IsValid())
        return {};

    const glm::vec2 safeSize(
        std::max(std::abs(m_Desc.WorldSize.x), kMinWorldSize),
        std::max(std::abs(m_Desc.WorldSize.y), kMinWorldSize));

    glm::vec2 uv = (worldXZ - m_Desc.Origin) / safeSize;
    if (m_Desc.FlipY)
        uv.y = 1.0f - uv.y;

    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f)
    {
        if (!m_Desc.ClampToEdge)
            return {};

        uv = glm::clamp(uv, glm::vec2(0.0f), glm::vec2(1.0f));
    }

    const float raw = SampleRaw(uv);
    const float height = m_Desc.HeightOffset + raw * m_Desc.HeightScale;

    // The baker derives the final normal from the baked height grid.
    return { .Height = height, .Normal = glm::vec3(0.0f, 1.0f, 0.0f), .IsValid = true };
}

std::string_view HeightmapGroundSampler::GetName() const
{
    return "Heightmap";
}

}
