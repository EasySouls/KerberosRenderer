#pragma once

#include "../RendererSettings.hpp"
#include "../Upscaling/UpscalerTypes.hpp"

#include <cstdint>

namespace Kerberos {

/// Value copy of every renderer setting that affects a scene frame.
///
/// The settings getters still expose `bool&`/`float&` for the editor and the
/// automation registry, but a render packet must not read those references
/// while recording: capture them once on the calling thread and let the
/// recording path consume this snapshot instead.
struct RenderSettingsSnapshot
{
    bool DisplayDebugNormals = false;
    bool DisplayGrassLODColoring = false;
    bool DisplayPhysicsColliders = false;
    bool DisplayAIPerception = false;
    bool DisplayMeshAABBs = false;
    bool DisplaySkybox = true;

    bool UseGTAO = true;
    bool UseBlurredGTAO = true;
    bool UseRayQueryBasedShadows = false;
    bool UseRayQueryBasedSoftShadows = false;
    bool UseRayQueryAmbientOcclusion = false;
    bool UseFrustumCulling = true;
    bool FreezeFrustum = false;
    bool UseClusteredLighting = true;

    bool PointShadowsEnabled = true;
    bool UseWidePointShadowPCF = true;
    bool UsePCF = true;
    uint32_t PointShadowMaxCasters = 16;
    DepthBias ShadowDepthBias{};
    DepthBias PointShadowDepthBias{};

    float ExposureEV100 = 15.0f;
    float ExposureCompensation = 0.0f;

    uint32_t BloomMipLevels = 5;
    float BloomIntensity = 0.05f;
    float BloomThreshold = 1.0f;
    float BloomKnee = 0.1f;
    float BloomMaxBrightness = 20.0f;
    BloomMode Bloom = BloomMode::BrightPassPrefilter;

    AntiAliasingMode AntiAliasing = AntiAliasingMode::SMAA;
    TonemappingOperator Tonemapping = TonemappingOperator::ACESFitted;
    UpscalerType Upscaling = UpscalerType::Native;
    UpscalerQuality UpscalingQuality = UpscalerQuality::UltraQuality;

    GTAOConstants GTAO{};
};

}
