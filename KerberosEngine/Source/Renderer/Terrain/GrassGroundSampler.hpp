#pragma once

#include "GrassFieldFootprint.hpp"

#include <glm/glm.hpp>

#include <string_view>

namespace Kerberos {

struct GrassGroundSample
{
    float Height = 0.0f;
    glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
    bool IsValid = false;
};

/**
 * Interface for sampling grass ground.
 */
class GrassGroundSampler
{
public:
    virtual ~GrassGroundSampler() = default;
    
    /**
     * Called once before baking.
     * Used to build for example acceleration structures.
     * @param footprint The footprint to prepare for.
     */
    virtual void Prepare([[maybe_unused]] const GrassFieldFootprint& footprint) {}
    
    /**
     * World space query.
     * @param worldXZ The X and Z coordinates of the world position.
     * @return The sampled grass ground sample.
     */
    virtual GrassGroundSample Sample(glm::vec2 worldXZ) const = 0;
    
    virtual std::string_view GetName() const = 0;
};

}