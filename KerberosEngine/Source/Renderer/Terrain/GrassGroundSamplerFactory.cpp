#include "GrassGroundSamplerFactory.hpp"

#include "Renderer/Terrain/PlaneGroundSampler.hpp"

#include <utility>

namespace Kerberos {

std::unique_ptr<GrassGroundSampler> CreateGroundSampler(GrassGroundSamplerDesc desc,
                                                        std::string* error)
{
    const auto fail = [error](std::string message) -> std::unique_ptr<GrassGroundSampler>
    {
        if (error)
            *error = std::move(message);
        return nullptr;
    };

    const auto makeHeightmap = [&]() -> std::unique_ptr<GrassGroundSampler>
    {
        if (!desc.Heightmap.IsValid())
            return fail("Grass ground source 'Heightmap' requires valid CPU heightmap data.");
        return std::make_unique<HeightmapGroundSampler>(std::move(desc.Heightmap), desc.HeightmapDesc);
    };

    const auto makeMesh = [&]() -> std::unique_ptr<GrassGroundSampler>
    {
        if (desc.Meshes.empty())
            return fail("Grass ground source 'Mesh' requires at least one mesh instance.");
        return std::make_unique<MeshGroundSampler>(std::move(desc.Meshes));
    };

    switch (desc.Source)
    {
    case GrassGroundSource::Plane:
        return std::make_unique<PlaneGroundSampler>(desc.PlaneY);

    case GrassGroundSource::Heightmap:
        return makeHeightmap();

    case GrassGroundSource::Mesh:
        return makeMesh();

    case GrassGroundSource::Auto:
        if (desc.Heightmap.IsValid())
            return makeHeightmap();
        if (!desc.Meshes.empty())
            return makeMesh();
        return std::make_unique<PlaneGroundSampler>(desc.PlaneY);
    }

    return fail("Grass ground source is invalid.");
}

}
