#include "Renderer/RendererSettings.hpp"

#include "Automation/SettingsRegistry.hpp"
#include "Renderer/Renderer.hpp"

#include <functional>
#include <string>

namespace Kerberos {

namespace {

std::function<bool(std::string&)> RayTracingAvailability()
{
    return [](std::string& reason)
    {
        if (!Renderer::IsRayTracingSupported())
        {
            reason = "Ray tracing is not supported by the active device";
            return false;
        }
        return true;
    };
}

std::function<bool(std::string&)> PointShadowAvailability()
{
    return [](std::string& reason)
    {
        if (!Renderer::IsPointShadowSupported())
        {
            reason = "Point shadows require cube-array image support";
            return false;
        }
        return true;
    };
}

}

void RegisterRendererSettings()
{
    using namespace Automation;
    
    static bool registered = false;
    if (registered)
        return;

    SettingsRegistry& registry = SettingsRegistry::Get();

    // Shadows and ray tracing
    registry.AddBool("renderer.ray_query_shadows", "Shadows",
                     "Replaces the raster shadow maps with ray-query shadows.",
                     Renderer::GetUseRayQueryBasedShadows(), RayTracingAvailability());
    registry.AddBool("renderer.ray_query_soft_shadows", "Shadows",
                     "Enables soft ray-query shadows (ignored without ray-query shadows).",
                     Renderer::GetUseRayQueryBasedSoftShadows(), RayTracingAvailability());
    registry.AddBool("renderer.ray_query_ao", "Ambient Occlusion",
                     "Traces ambient occlusion rays instead of sampling GTAO.",
                     Renderer::GetUseRayQueryAmbientOcclusion(), RayTracingAvailability());
    registry.AddBool("renderer.pcf_shadows", "Shadows",
                     "Enables PCF filtering for the directional shadow map (ignored with ray-query shadows).",
                     Renderer::GetIsPCFEnabledForShadowMap());

    auto& shadowBias = Renderer::GetShadowMapDepthBiasSettings();
    registry.AddFloat("renderer.shadows.bias_constant", "Shadows",
                      "Constant depth bias for the directional shadow map.",
                      shadowBias.ConstantFactor, 0.0f, 5.0f);
    registry.AddFloat("renderer.shadows.bias_clamp", "Shadows",
                      "Maximum clamp applied to the directional shadow depth bias.",
                      shadowBias.Clamp, 0.0f, 1.0f);
    registry.AddFloat("renderer.shadows.bias_slope", "Shadows",
                      "Slope-scaled depth bias for the directional shadow map.",
                      shadowBias.SlopeFactor, 0.0f, 10.0f);

    registry.AddBool("renderer.point_shadows.enabled", "Point Shadows",
                     "Enables the point-light cube-array shadow pass.",
                     Renderer::GetPointShadowsEnabled(), PointShadowAvailability());
    registry.AddInt("renderer.point_shadows.max_casters", "Point Shadows",
                    "Maximum number of point lights with a shadow slot.",
                    []() { return static_cast<int>(Renderer::GetMaxPointShadowCasters()); },
                    [](const int value) { Renderer::GetMaxPointShadowCasters() = static_cast<uint32_t>(value); },
                    0, static_cast<int>(Renderer::GetPointShadowCasterCapacity()),
                    PointShadowAvailability());
    registry.AddBool("renderer.point_shadows.wide_pcf", "Point Shadows",
                     "Uses a 3x3 PCF footprint for point-light shadows.",
                     Renderer::GetUseWidePointShadowPCF(), PointShadowAvailability());

    auto& pointBias = Renderer::GetPointShadowDepthBiasSettings();
    registry.AddFloat("renderer.point_shadows.bias_constant", "Point Shadows",
                      "Constant depth bias for point-light shadow faces.",
                      pointBias.ConstantFactor, 0.0f, 5.0f, PointShadowAvailability());
    registry.AddFloat("renderer.point_shadows.bias_clamp", "Point Shadows",
                      "Maximum clamp applied to point-light shadow depth bias.",
                      pointBias.Clamp, 0.0f, 1.0f, PointShadowAvailability());
    registry.AddFloat("renderer.point_shadows.bias_slope", "Point Shadows",
                      "Slope-scaled depth bias for point-light shadow faces.",
                      pointBias.SlopeFactor, 0.0f, 10.0f, PointShadowAvailability());

    // Ambient occlusion
    registry.AddBool("renderer.gtao.enabled", "Ambient Occlusion",
                     "Enables the GTAO compute pass.",
                     Renderer::GetUseGTAO());
    registry.AddBool("renderer.gtao.blur", "Ambient Occlusion",
                     "Blurs the GTAO result before it is sampled.",
                     Renderer::GetUseBlurForGTAO());
    auto& gtao = Renderer::GetGTAOConstants();
    registry.AddFloat("renderer.gtao.radius", "Ambient Occlusion",
                      "World-space GTAO sampling radius.",
                      gtao.radius, 0.01f, 10.0f);
    registry.AddFloat("renderer.gtao.falloff", "Ambient Occlusion",
                      "Distance falloff of the GTAO samples.",
                      gtao.falloff, 0.01f, 10.0f);
    registry.AddFloat("renderer.gtao.sample_count", "Ambient Occlusion",
                      "Samples per GTAO direction.",
                      gtao.sampleCount, 1.0f, 16.0f);
    registry.AddFloat("renderer.gtao.direction_count", "Ambient Occlusion",
                      "Number of GTAO sampling directions.",
                      gtao.directionCount, 1.0f, 8.0f);

    // Lighting and exposure
    registry.AddBool("renderer.clustered_lighting", "Lighting",
                     "Enables the Forward+ clustered light assignment grid.",
                     Renderer::GetUseClusteredLighting());
    registry.AddFloat("renderer.exposure.ev100", "Lighting",
                      "Camera exposure in EV100 (15 is approximately sunny 16).",
                      Renderer::GetExposureEV100(), -10.0f, 30.0f);
    registry.AddFloat("renderer.exposure.compensation", "Lighting",
                      "Exposure compensation in stops.",
                      Renderer::GetExposureCompensation(), -10.0f, 10.0f);

    // Upscaling and anti-aliasing
    registry.AddEnum("renderer.upscaling.mode", "Upscaling",
                     "Selects the presentation upscaler.",
                     []() { return static_cast<int>(Renderer::GetUpscalingMode()); },
                     [](const int value) { Renderer::SetUpscalingMode(static_cast<UpscalerType>(value)); },
                     { "native", "fsr3" });
    registry.AddEnum("renderer.upscaling.quality", "Upscaling",
                     "FSR3 quality preset, including 1.0x native AA.",
                     []() { return static_cast<int>(Renderer::GetUpscalingQuality()); },
                     [](const int value) { Renderer::SetUpscalingQuality(static_cast<UpscalerQuality>(value)); },
                     { "native_aa", "ultra_quality", "quality", "balanced", "performance", "ultra_performance" });
    registry.AddEnum("renderer.aa_mode", "Anti-aliasing",
                     "Spatial anti-aliasing pass used by native presentation.",
                     []() { return static_cast<int>(Renderer::GetAntiAliasingMode()); },
                     [](const int value) { Renderer::GetAntiAliasingMode() = static_cast<AntiAliasingMode>(value); },
                     { "none", "fxaa", "smaa" });

    // Tonemapping and bloom
    registry.AddEnum("renderer.tonemapping", "Post Processing",
                     "Tonemapping operator.",
                     []() { return static_cast<int>(Renderer::GetTonemappingOperator()); },
                     [](const int value) { Renderer::GetTonemappingOperator() = static_cast<TonemappingOperator>(value); },
                     { "uncharted2", "reinhard", "aces", "aces_fitted" });
    registry.AddFloat("renderer.bloom.intensity", "Post Processing",
                      "Bloom intensity.",
                      Renderer::GetBloomIntensity(), 0.0f, 1.0f);
    registry.AddEnum("renderer.bloom.mode", "Post Processing",
                     "Bloom extraction mode.",
                     []() { return static_cast<int>(Renderer::GetBloomMode()); },
                     [](const int value) { Renderer::GetBloomMode() = static_cast<BloomMode>(value); },
                     { "legacy", "bright_pass_prefilter" });
    registry.AddFloat("renderer.bloom.threshold", "Post Processing",
                      "Bright-pass bloom threshold in exposed units.",
                      Renderer::GetBloomThreshold(), 0.0f, 20.0f);
    registry.AddFloat("renderer.bloom.knee", "Post Processing",
                      "Bright-pass bloom threshold knee.",
                      Renderer::GetBloomKnee(), 0.0f, 5.0f);
    registry.AddFloat("renderer.bloom.max_brightness", "Post Processing",
                      "Maximum brightness contributed by bloom.",
                      Renderer::GetBloomMaxBrightness(), 0.0f, 1000.0f);

    // Visibility and debug overlays
    registry.AddBool("renderer.frustum_culling", "Visibility",
                     "Enables CPU frustum culling.",
                     Renderer::GetUseFrustumCulling());
    registry.AddBool("renderer.freeze_frustum", "Visibility",
                     "Freezes the culling frustum for debugging.",
                     Renderer::GetFreezeFrustum());
    registry.AddBool("renderer.debug.skybox", "Debug",
                     "Draws the environment skybox.",
                     Renderer::GetDisplaySkybox());
    registry.AddBool("renderer.debug.normals", "Debug",
                     "Shows view-space normals instead of shaded colour.",
                     Renderer::GetDisplayDebugNormals());
    registry.AddBool("renderer.debug.grass_lod", "Debug",
                     "Tints grass blades by LOD level.",
                     Renderer::GetDisplayGrassLODColoring());
    registry.AddBool("renderer.debug.physics_colliders", "Debug",
                     "Draws physics collider wireframes.",
                     Renderer::GetDisplayPhysicsColliders());
    registry.AddBool("renderer.debug.mesh_aabbs", "Debug",
                     "Draws world-space mesh bounding boxes.",
                     Renderer::GetDisplayMeshAABBs());
    registry.AddBool("renderer.debug.ai_perception", "Debug",
                     "Draws AI perception cones and target lines.",
                     Renderer::GetDisplayAIPerception());

    registered = true;
}

}
