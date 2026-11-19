#pragma once

#include "GrassGroundSampler.hpp"
#include "Renderer/Textures/HeightmapLoader.hpp"

#include <glm/glm.hpp>

#include <string_view>

namespace Kerberos {

struct HeightmapGroundSamplerDesc
{
    /// World XZ of UV (0,0).
    glm::vec2 Origin{ 0.0f };
    /// World XZ size of the full heightmap.
    glm::vec2 WorldSize{ 100.0f };

    /// height = raw * HeightScale + HeightOffset.
    float HeightScale = 1.0f;
    float HeightOffset = 0.0f;

    /// Flips V before sampling to reconcile authored orientation with the
    /// engine's texture import convention.
    bool FlipY = false;

    /// Outside the map: repeat the edge texel when true, otherwise invalid.
    bool ClampToEdge = true;
};

/**
 * Samples grass ground from CPU heightmap data. The final normal is derived
 * from the baked height grid, so every source behaves consistently.
 */
class HeightmapGroundSampler : public GrassGroundSampler
{
public:
    HeightmapGroundSampler(HeightmapData data, const HeightmapGroundSamplerDesc& desc);

    [[nodiscard]] GrassGroundSample Sample(glm::vec2 worldXZ) const override;
    [[nodiscard]] std::string_view GetName() const override;

    [[nodiscard]] const HeightmapData& GetData() const { return m_Data; }
    [[nodiscard]] const HeightmapGroundSamplerDesc& GetDesc() const { return m_Desc; }

private:
    [[nodiscard]] float SampleRaw(glm::vec2 uv) const;

    HeightmapData m_Data;
    HeightmapGroundSamplerDesc m_Desc;
};

}
