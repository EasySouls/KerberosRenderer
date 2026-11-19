#pragma once

#include "GrassGroundSampler.hpp"

#include <glm/glm.hpp>

#include <memory>
#include <string_view>
#include <vector>

namespace Kerberos {

/// World-space triangles for one mesh instance.
/// Positions are already transformed to world space and the count is a multiple of 3.
struct GrassMeshInstance
{
    std::vector<glm::vec3> WorldPositions;
};

/**
 * Heightmap source built from static mesh geometry. Raycasts downward and
 * keeps the highest hit. Static only, dynamic/skinned ground is not supported.
 */
class MeshGroundSampler final : public GrassGroundSampler
{
public:
    explicit MeshGroundSampler(std::vector<GrassMeshInstance> meshes);
    ~MeshGroundSampler() override;

    MeshGroundSampler(const MeshGroundSampler&) = delete;
    MeshGroundSampler& operator=(const MeshGroundSampler&) = delete;
    MeshGroundSampler(MeshGroundSampler&&) noexcept;
    MeshGroundSampler& operator=(MeshGroundSampler&&) noexcept;

    void Prepare(const GrassFieldFootprint& footprint) override;
    [[nodiscard]] GrassGroundSample Sample(glm::vec2 worldXZ) const override;
    [[nodiscard]] std::string_view GetName() const override;

    [[nodiscard]] size_t GetTriangleCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

}
