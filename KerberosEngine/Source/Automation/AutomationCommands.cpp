#include "Automation/AutomationCommands.hpp"

#include "Application.hpp"
#include "Automation/RemoteControlServer.hpp"
#include "Automation/SettingsRegistry.hpp"
#include "Profiling/FrameMetrics.hpp"
#include "Renderer/Renderer.hpp"
#include "VulkanContext.hpp"

#include <GLFW/glfw3.h>

#include <array>
#include <filesystem>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>

import Kerberos;

namespace Kerberos::Automation {

namespace {
    
Json Vector2ToJson(const glm::vec2& value)
{
    return Json::array({ value.x, value.y });
}

Json GpuTimingsToJson(const GPUTimings& timings)
{
    return Json{
        { "valid", timings.IsValid },
        { "frame_ms", timings.FrameMilliseconds },
        { "depth_prepass_ms", timings.DepthPrePassMilliseconds },
        { "shadow_ms", timings.ShadowPassMilliseconds },
        { "omni_shadow_ms", timings.OmniShadowPassMilliseconds },
        { "light_culling_ms", timings.LightCullingPassMilliseconds },
        { "opaque_ms", timings.OpaquePassMilliseconds },
        { "grass_ms", timings.GrassPassMilliseconds },
        { "particles_simulate_ms", timings.ParticlesSimulateMilliseconds },
        { "particles_draw_ms", timings.ParticlesDrawMilliseconds },
        { "transparent_ms", timings.TransparentPassMilliseconds },
        { "transparency_resolve_ms", timings.TransparencyResolvePassMilliseconds },
        { "bloom_ms", timings.BloomPassMilliseconds },
        { "ao_ms", timings.AmbientOcclusionPassMilliseconds },
        { "tonemap_ms", timings.TonemappingPassMilliseconds },
        { "aa_ms", timings.AntialiasingPassMilliseconds },
        { "upscale_ms", timings.UpscalingPassMilliseconds },
        { "game_ui_ms", timings.GameUIPassMilliseconds },
    };
}

Json RenderStatsToJson(const RenderStatistics& statistics)
{
    return Json{
        { "valid", statistics.IsValid },
        { "objects", statistics.RenderObjectCount },
        { "unique_materials", statistics.UniqueMaterialCount },
        { "vertices", statistics.VertexCount },
        { "indices", statistics.IndexCount },
        { "faces", statistics.FaceCount },
        { "debug_line_vertices", statistics.ColliderLineVertexCount },
        { "point_shadow_candidates", statistics.PointShadowCandidateCount },
        { "point_shadow_casters", statistics.PointShadowCasterCount },
    };
}

Json PipelineStatsToJson(const PipelineStatistics& statistics)
{
    return Json{
        { "valid", statistics.IsValid },
        { "input_assembly_vertices", statistics.InputAssemblyVertices },
        { "input_assembly_primitives", statistics.InputAssemblyPrimitives },
        { "vertex_shader_invocations", statistics.VertexShaderInvocations },
        { "fragment_shader_invocations", statistics.FragmentShaderInvocations },
        { "task_shader_invocations", statistics.TaskShaderInvocations },
        { "mesh_shader_invocations", statistics.MeshShaderInvocations },
    };
}

Json DescriptorAllocatorsToJson()
{
    Json allocators = Json::array();
    for (const DescriptorAllocatorStats& usage : Renderer::GetDescriptorAllocatorStats())
    {
        allocators.push_back(Json{
            { "name", usage.Name },
            { "descriptor_buffers", usage.UsesDescriptorBuffers },
            { "capacity_bytes", usage.CapacityBytes },
            { "used_bytes", usage.UsedBytes },
            { "peak_bytes", usage.PeakBytes },
        });
    }
    return allocators;
}

Json FrameSampleToJson(const Profiling::FrameSample& sample)
{
    Json scopes = Json::object();
    for (size_t index = 0; index < Profiling::FrameScopeCount; ++index)
        scopes[std::string(Profiling::FrameMetrics::ScopeName(static_cast<Profiling::FrameScope>(index)))] =
            sample.ScopeMilliseconds[index];

    return Json{
        { "frame_index", sample.FrameIndex },
        { "timestamp", sample.TimestampSeconds },
        { "frame_ms", sample.FrameMilliseconds },
        { "cpu_scopes", scopes },
        { "gpu_source_frame", sample.GpuSourceFrame },
        { "gpu", GpuTimingsToJson(sample.Gpu) },
        { "render", RenderStatsToJson(sample.Render) },
        { "pipeline", PipelineStatsToJson(sample.Pipeline) },
        { "vram_used_mb", sample.VramUsedMb },
        { "vram_budget_mb", sample.VramBudgetMb },
    };
}

Json BuildAppInfo()
{
    const Application& app = Application::Get();
    const ApplicationSpecification& specification = app.GetSpecification();
    VulkanContext& context = VulkanContext::Get();
    const vk::PhysicalDeviceProperties properties = context.GetProperties().properties;
    const MemoryBudgetInfo memory = context.GetMemoryBudgetInfo();

    int windowWidth = 0;
    int windowHeight = 0;
    if (app.GetWindow() != nullptr)
        glfwGetWindowSize(app.GetWindow(), &windowWidth, &windowHeight);

    const std::string apiVersion = std::format("{}.{}.{}",
                                               VK_API_VERSION_MAJOR(properties.apiVersion),
                                               VK_API_VERSION_MINOR(properties.apiVersion),
                                               VK_API_VERSION_PATCH(properties.apiVersion));

    Json fixedDeltaTime = nullptr;
    if (app.GetFixedDeltaTime())
        fixedDeltaTime = *app.GetFixedDeltaTime();

    return Json{
        { "application", specification.Name },
        { "build",
#ifdef KBR_DEBUG
            "Debug"
#else
            "Release"
#endif
        },
        { "project", specification.StartupProjectPath.generic_string() },
        { "working_directory", std::filesystem::current_path().generic_string() },
        { "engine_root", specification.EngineRoot.generic_string() },
        { "automation_port", specification.AutomationPort },
        { "fixed_delta_time", fixedDeltaTime },
        { "window_size", Json::array({ windowWidth, windowHeight }) },
        { "device", std::string(properties.deviceName.data()) },
        { "device_type", vk::to_string(properties.deviceType) },
        { "api_version", apiVersion },
        { "driver_version", properties.driverVersion },
        { "timestamp_period_ns", properties.limits.timestampPeriod },
        { "present_mode", vk::to_string(context.GetPresentMode()) },
        { "swapchain_extent", Json::array({ context.GetSwapchainExtent().width,
                                            context.GetSwapchainExtent().height }) },
        { "frame_count", context.GetFrameCount() },
        { "output_size", Vector2ToJson(Renderer::GetOutputImageSize()) },
        { "render_size", Vector2ToJson(Renderer::GetRenderImageSize()) },
        { "gpu_timings_supported", Renderer::SupportsGPUTimings() },
        { "point_shadows_supported", Renderer::IsPointShadowSupported() },
        { "ray_tracing_supported", Renderer::IsRayTracingSupported() },
        { "mesh_shaders_supported", context.SupportsMeshShaders() },
        { "descriptor_buffers", context.UseDescriptorBuffers() },
        { "descriptor_allocators", DescriptorAllocatorsToJson() },
        { "vram_used_mb", static_cast<double>(memory.DeviceMemoryTotalUsage) / (1024.0 * 1024.0) },
        { "vram_budget_mb", static_cast<double>(memory.DeviceMemoryTotalBudget) / (1024.0 * 1024.0) },
    };
}

Json BuildProfilerSnapshot()
{
    const Profiling::FrameSample* sample = Profiling::FrameMetrics::GetLastCompleted();
    Json result{
        { "enabled", Profiling::FrameMetrics::IsEnabled() },
        { "latest_gpu", GpuTimingsToJson(Renderer::GetLatestGPUTimings()) },
        { "render", RenderStatsToJson(Renderer::GetLatestRenderStatistics()) },
        { "pipeline", PipelineStatsToJson(Renderer::GetLatestPipelineStatistics()) },
        { "frame_count", VulkanContext::Get().GetFrameCount() },
    };

    if (sample != nullptr)
        result["frame"] = FrameSampleToJson(*sample);
    else
        result["frame"] = nullptr;

    return result;
}

const Json& RequireObject(const Json& args, const std::string_view name)
{
    if (!args.is_object())
        throw std::runtime_error("Command arguments must be an object");
    const auto match = args.find(name);
    if (match == args.end() || !match->is_object())
        throw std::runtime_error(std::format("Missing object argument '{}'", name));
    return *match;
}

}

void RegisterAutomationCommands(RemoteControlServer& server)
{
    server.RegisterCommand("app.info", "Returns build, device, window and renderer information.",
                           [](const Json&)
                           {
                               return Json{ { "ok", true }, { "result", BuildAppInfo() } };
                           });

    server.RegisterCommand("app.quit", "Closes the editor after replying to this command.",
                           [](const Json&)
                           {
                               Application::Get().SubmitToMainThreadQueue([]()
                               {
                                   Application::Get().Close();
                               });
                               return Json{ { "ok", true }, { "result", Json{ { "closing", true } } } };
                           });

    server.RegisterCommand("app.fixed_timestep", "Overrides the delta time used by the frame loop.",
                           [](const Json& args)
                           {
                               if (!args.is_object())
                                   throw std::runtime_error("Command arguments must be an object");

                               const bool enabled = args.value("enabled", false);
                               if (!enabled)
                               {
                                   Application::Get().SetFixedDeltaTime(std::nullopt);
                               }
                               else
                               {
                                   if (!args.contains("delta_time") || !args["delta_time"].is_number())
                                       throw std::runtime_error("'delta_time' must be a number");
                                   const float deltaTime = args["delta_time"].get<float>();
                                   if (deltaTime <= 0.0f || deltaTime > 1.0f)
                                       throw std::runtime_error("'delta_time' must be in (0, 1]");
                                   Application::Get().SetFixedDeltaTime(deltaTime);
                               }

                               const std::optional<float> current = Application::Get().GetFixedDeltaTime();
                               return Json{
                                   { "ok", true },
                                   { "result", Json{
                                       { "enabled", current.has_value() },
                                       { "delta_time", current.value_or(0.0f) },
                                   } },
                               };
                           });

    server.RegisterCommand("settings.list", "Lists registered renderer settings and their current values.",
                           [](const Json& args)
                           {
                               const std::string filter = args.value("filter", std::string{});
                               Json result = Json::array();
                               for (const SettingDescriptor* descriptor : SettingsRegistry::Get().List(filter))
                                   result.push_back(SettingsRegistry::Get().Describe(*descriptor));
                               return Json{ { "ok", true }, { "result", result } };
                           });

    server.RegisterCommand("settings.get", "Returns the current value of one or more settings.",
                           [](const Json& args)
                           {
                               Json values = Json::object();
                               Json errors = Json::array();

                               if (args.contains("names") && args["names"].is_array())
                               {
                                   for (const Json& name : args["names"])
                                   {
                                       if (!name.is_string())
                                       {
                                           errors.push_back("Setting names must be strings");
                                           continue;
                                       }
                                       const std::string settingName = name.get<std::string>();
                                       const SettingDescriptor* descriptor = SettingsRegistry::Get().Find(settingName);
                                       if (descriptor == nullptr)
                                       {
                                           errors.push_back(std::format("Unknown setting '{}'", settingName));
                                           continue;
                                       }
                                       values[settingName] = descriptor->Get();
                                   }
                               }
                               else
                               {
                                   values = SettingsRegistry::Get().Snapshot();
                               }

                               return Json{
                                   { "ok", errors.empty() },
                                   { "result", Json{ { "values", values }, { "errors", errors } } },
                               };
                           });

    server.RegisterCommand("settings.set", "Applies one or more setting values.",
                           [](const Json& args)
                           {
                               const Json& values = RequireObject(args, "values");
                               Json applied = Json::array();
                               Json errors = Json::array();

                               for (const auto& [name, value] : values.items())
                               {
                                   std::string error;
                                   if (SettingsRegistry::Get().SetValue(name, value, error))
                                       applied.push_back(name);
                                   else
                                       errors.push_back(error);
                               }

                               return Json{
                                   { "ok", errors.empty() },
                                   { "result", Json{
                                       { "success", errors.empty() },
                                       { "applied", applied },
                                       { "errors", errors },
                                   } },
                               };
                           });

    server.RegisterCommand("settings.snapshot", "Returns every registered setting as a JSON object.",
                           [](const Json&)
                           {
                               return Json{ { "ok", true }, { "result", SettingsRegistry::Get().Snapshot() } };
                           });

    server.RegisterCommand("settings.restore", "Restores a snapshot produced by settings.snapshot.",
                           [](const Json& args)
                           {
                               const Json snapshot = args.contains("values") ? args["values"] : args;
                               Json errors;
                               const bool success = SettingsRegistry::Get().Restore(snapshot, errors);
                               return Json{
                                   { "ok", success },
                                   { "result", Json{ { "success", success }, { "errors", errors } } },
                               };
                           });

    server.RegisterCommand("settings.reset", "Restores every setting to its registered default.",
                           [](const Json&)
                           {
                               SettingsRegistry::Get().ResetToDefaults();
                               return Json{ { "ok", true }, { "result", SettingsRegistry::Get().Snapshot() } };
                           });

    server.RegisterCommand("profiler.snapshot", "Returns the latest CPU/GPU/render profiling snapshot.",
                           [](const Json&)
                           {
                               return Json{ { "ok", true }, { "result", BuildProfilerSnapshot() } };
                           });
}

}
