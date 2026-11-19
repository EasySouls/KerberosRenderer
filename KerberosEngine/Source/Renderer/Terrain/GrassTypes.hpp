#pragma once

#include <glm/vec4.hpp>

#include <cstdint>

namespace Kerberos
{
    enum class GrassGroundSource : uint8_t
    {
        Auto,
        Plane,
        Heightmap,
        Mesh
    };

    /// GPU-facing grass chunk metadata
    struct GrassChunk
    {
        glm::vec4 CenterAndRadius; /// xyz = world center, w = bounding radius
        glm::vec4 BoundsMin;       /// xyz = world min, w = average density
        glm::vec4 BoundsMax;       /// xyz = world max, w = candidate blade count
        glm::vec4 Params;          /// x seed, y blade count, z lod0, w lod1
    };

    static_assert(sizeof(GrassChunk) == 64, "GrassChunk must be 64 bytes");
}
