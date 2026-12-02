#pragma once

#include <glm/glm.hpp>

#include <cstdint>

namespace Kerberos {

struct DepthBias
{
    float ConstantFactor = 1.25f;
    float SlopeFactor = 1.75f;
    float Clamp = 0.0f;
};

/// Constants for the ground-truth ambient occlusion compute pass.
/// Mirrored by `gtao.slang`.
/// The projection-dependent fields are refreshed per frame.
struct GTAOConstants
{
    glm::mat4 projectionMatrix{ 0.0f };
    glm::mat4 invProjectionMatrix{ 0.0f };
    glm::vec2 viewportSize{ 0.0f };
    float radius = 1.0f;         // World space radius of AO
    float falloff = 1.0f;        // Distance falloff
    float sampleCount = 8.0f;    // Steps per direction (usually 4-8)
    float directionCount = 4.0f; // Number of directions (usually 2-4)
    float temporalIndex = 1.0f;  // For jittering over time
};

enum class AntiAliasingMode : std::uint8_t
{
    None = 0,
    FXAA = 1,
    SMAA = 2,
    TAA = 3
};

enum class TonemappingOperator : std::uint8_t
{
    Uncharted = 0,
    Reinhard = 1,
    ACES = 2,
    ACESFitted = 3
};

enum class BloomMode : std::uint8_t
{
    Legacy = 0,
    BrightPassPrefilter = 1
};

/// Registers the renderer's runtime-changeable globals in the automation
/// settings registry. Called once at the end of Renderer::Init.
void RegisterRendererSettings();

}
