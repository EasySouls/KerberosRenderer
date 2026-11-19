#pragma once

#include "GrassGroundSampler.hpp"
#include "GrassHeightField.hpp"
#include "GrassTypes.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Kerberos {

struct GrassBakeParams
{
    /// Local field size in meters. The world footprint comes from the transform.
    glm::vec2 Size{ 100.0f, 100.0f };
    uint32_t Seed = 0;

    /// Target blades per square meter at full mask density.
    float Density = 20.0f;

    /// Rejects grass on ground steeper than this.
    float SlopeLimitDegrees = 45.0f;

    /// Fraction of the field edge that fades density to zero.
    float EdgeFalloffFraction = 0.08f;

    /// Longest-axis bake resolution.
    uint32_t MaxResolution = 512;
    uint32_t MinResolution = 2;
    uint32_t MaxResolutionLimit = 2048;

    /// Averages 2x2 ground samples per texel when true.
    bool Supersample = true;

    float DensityNoiseScale = 0.15f;
    uint32_t DensityNoiseOctaves = 3;

    uint32_t ChunkSizeMeters = 8;

    float Lod0Distance = 35.0f;
    float Lod1Distance = 100.0f;
};

struct GrassBakedField
{
    GrassHeightField Heightfield;

    /// R = density, G = variation, B = tint, A = validity.
    std::vector<uint8_t> DensityRGBA8;

    std::vector<GrassChunk> Chunks;

    uint32_t TotalCandidateBlades = 0;
    double BakeMilliseconds = 0.0;

    bool Success = false;
    std::string Error;
};

/**
 * Bakes the canonical heightfield, density mask and chunk metadata from any
 * GrassGroundSampler. The sampler is prepared with the derived footprint.
 */
[[nodiscard]] GrassBakedField BakeGrassField(const glm::mat4& worldTransform,
                                             const GrassBakeParams& params,
                                             GrassGroundSampler& sampler);

}
