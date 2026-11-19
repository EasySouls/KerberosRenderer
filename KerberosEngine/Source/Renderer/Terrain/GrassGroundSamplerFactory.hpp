#pragma once

#include "Renderer/Terrain/GrassGroundSampler.hpp"
#include "Renderer/Terrain/GrassTypes.hpp"
#include "Renderer/Terrain/HeightmapGroundSampler.hpp"
#include "Renderer/Terrain/MeshGroundSampler.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Kerberos {

/// Resolved inputs for one ground source. The caller decides how assets are
/// loaded and provides plain CPU data, so this layer stays independent of the
/// asset manager and the ECS.
struct GrassGroundSamplerDesc
{
    GrassGroundSource Source = GrassGroundSource::Auto;

    float PlaneY = 0.0f;

    HeightmapData Heightmap;
    HeightmapGroundSamplerDesc HeightmapDesc;

    std::vector<GrassMeshInstance> Meshes;
};

/**
 * Creates the concrete sampler for the requested source.
 *
 * Auto prefers Heightmap when valid data is present, then Mesh when triangles
 * exist, then Plane. Explicit Heightmap/Mesh requests fail with a descriptive
 * error when their data is missing.
 *
 * @param desc Resolved source data. Heightmap data and mesh instances are moved.
 * @param error Optional error message on failure.
 * @return The sampler, or nullptr on failure.
 */
[[nodiscard]] std::unique_ptr<GrassGroundSampler> CreateGroundSampler(
    GrassGroundSamplerDesc desc,
    std::string* error = nullptr);

}
