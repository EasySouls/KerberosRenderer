#include "Automation/BenchmarkController.hpp"

#include "Application.hpp"
#include "Automation/MetricStats.hpp"
#include "Automation/SettingsRegistry.hpp"
#include "EditorLayer.hpp"
#include "Project/Project.hpp"
#include "Renderer/Renderer.hpp"
#include "Scene/AABB.hpp"
#include "Scene/Camera/FirstPersonCamera.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <iomanip>
#include <locale>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

#ifdef KBR_PLATFORM_WINDOWS
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#endif

import Kerberos;

namespace Kerberos::Automation {

namespace {

constexpr uint32_t kMinimumSamples = 1;
constexpr uint32_t kMaximumSamples = 1'000'000;

uint32_t ClampFrameCount(const int64_t value, const uint32_t fallback)
{
    if (value < 0 || value > static_cast<int64_t>(kMaximumSamples))
        return fallback;
    return static_cast<uint32_t>(value);
}

std::string FormatTimestamp()
{
    return std::format("{:%Y-%m-%dT%H:%M:%S}",
                       std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}

double SafeRatio(const double numerator, const double denominator)
{
    return denominator > 0.0 ? numerator / denominator : 0.0;
}

Json StatsToJson(const MetricStats& stats)
{
    return Json{
        { "count", stats.Count },
        { "mean", stats.Mean },
        { "median", stats.Median },
        { "p95", stats.P95 },
        { "p99", stats.P99 },
        { "min", stats.Min },
        { "max", stats.Max },
        { "stddev", stats.StdDev },
    };
}

std::pair<uint64_t, uint64_t> ReadProcessCpuTimes100ns()
{
#ifdef KBR_PLATFORM_WINDOWS
    FILETIME creationTime{};
    FILETIME exitTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};
    if (GetProcessTimes(GetCurrentProcess(), &creationTime, &exitTime, &kernelTime, &userTime) == 0)
        return { 0, 0 };
    
    const auto to100ns = [](const FILETIME& time)
    {
        return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return { to100ns(userTime), to100ns(kernelTime) };
#else
    return { 0, 0 };
#endif
}

std::string JoinErrors(const Json& errors)
{
    std::string result;
    for (const Json& error : errors)
    {
        if (!result.empty())
            result += "; ";
        if (error.is_string())
            result += error.get<std::string>();
        else
            result += error.dump();
    }
    return result;
}

std::string GetString(const Json& object, const char* key, const std::string& fallback)
{
    if (!object.contains(key) || !object[key].is_string())
        return fallback;
    return object[key].get<std::string>();
}

}

BenchmarkController::BenchmarkController(EditorLayer& owner)
    : m_Owner(owner)
{
}

std::string BenchmarkController::StateName(const State state)
{
    switch (state)
    {
    case State::Idle: return "idle";
    case State::Settling: return "settling";
    case State::Warming: return "warming";
    case State::Sampling: return "sampling";
    case State::Done: return "done";
    case State::Error: return "error";
    }
    return "unknown";
}

bool BenchmarkController::PathsEqual(const std::filesystem::path& left, const std::filesystem::path& right)
{
    std::error_code errorCode;
    if (std::filesystem::exists(left, errorCode) && std::filesystem::exists(right, errorCode))
        return std::filesystem::equivalent(left, right, errorCode);

    return std::filesystem::weakly_canonical(left, errorCode).lexically_normal() ==
        std::filesystem::weakly_canonical(right, errorCode).lexically_normal();
}

std::filesystem::path BenchmarkController::ResolveScenePath(const std::string& scene)
{
    const std::filesystem::path requested(scene);
    if (requested.is_absolute())
        return requested;

    if (Project::GetActive() != nullptr)
    {
        const std::filesystem::path assetPath = Project::GetAssetDirectory() / requested;
        if (std::filesystem::exists(assetPath))
            return assetPath;

        const std::filesystem::path projectPath = Project::GetProjectDirectory() / requested;
        if (std::filesystem::exists(projectPath))
            return projectPath;
    }

    return requested;
}

bool BenchmarkController::IsRunning() const
{
    return m_State == State::Settling || m_State == State::Warming || m_State == State::Sampling;
}

void BenchmarkController::Start(const Json& arguments)
{
    if (IsRunning())
        throw std::runtime_error("A benchmark is already running; cancel it before starting another one");

    if (!arguments.is_object())
        throw std::runtime_error("benchmark.start arguments must be an object");

    m_LastError.clear();
    m_Result = nullptr;
    m_Samples.clear();
    m_WarmupSeen = 0;
    m_InvalidGpuSamples = 0;
    m_HadGpuTimings = false;
    m_SettingsSnapshot = SettingsRegistry::Get().Snapshot();

    m_RunId = GetString(arguments, "runId", GetString(arguments, "label", "run"));
    m_Label = GetString(arguments, "label", m_RunId);
    m_Scene = GetString(arguments, "scene", "current");
    m_Variant = GetString(arguments, "variant", "default");
    m_Mode = GetString(arguments, "mode", "edit");
    m_Repeat = arguments.value("repeat", 0);
    m_WarmupFrames = ClampFrameCount(arguments.value("warmupFrames", 120), 120);
    m_SampleFrames = std::max(kMinimumSamples, ClampFrameCount(arguments.value("sampleFrames", 600), 600));
    m_SettleFrames = std::max(1u, ClampFrameCount(arguments.value("settleFrames", 8), 8));
    m_OutputCsv = GetString(arguments, "outputCsv", "");
    m_Metadata = arguments.contains("metadata") && arguments["metadata"].is_object()
        ? arguments["metadata"]
        : Json::object();
    m_StartedAt = FormatTimestamp();

    m_PreviousRenderSizeOverride = m_Owner.m_RenderSizeOverride;
    m_PreviousFixedDeltaTime = Application::Get().GetFixedDeltaTime();

    try
    {
        if (m_Scene != "current" && !m_Scene.empty())
        {
            const std::filesystem::path scenePath = ResolveScenePath(m_Scene);
            if (!std::filesystem::exists(scenePath))
                throw std::runtime_error(std::format("Scene '{}' does not exist", scenePath.string()));

            const bool reloadScene = arguments.value("reloadScene", false);
            if (reloadScene || m_Owner.m_ActiveScenePath.empty() ||
                !PathsEqual(m_Owner.m_ActiveScenePath, scenePath))
            {
                m_Owner.OpenScene(scenePath);
                if (m_Owner.m_ActiveScenePath.empty() || !PathsEqual(m_Owner.m_ActiveScenePath, scenePath))
                    throw std::runtime_error(std::format("Failed to open scene '{}'", scenePath.string()));
            }
        }

        if (m_Owner.m_ActiveScene == nullptr)
            throw std::runtime_error("No active scene to benchmark");

        if (arguments.contains("resolution") && arguments["resolution"].is_array() &&
            arguments["resolution"].size() == 2)
        {
            const int width = arguments["resolution"][0].get<int>();
            const int height = arguments["resolution"][1].get<int>();
            if (width < 64 || height < 64 || width > 16384 || height > 16384)
                throw std::runtime_error("Resolution must be between 64x64 and 16384x16384");
            m_Owner.m_RenderSizeOverride = glm::ivec2(width, height);
        }
        else if (arguments.contains("resolution"))
        {
            throw std::runtime_error("'resolution' must be an array of two integers");
        }

        if (arguments.contains("fixedDeltaTime") && !arguments["fixedDeltaTime"].is_null())
        {
            const double fixedDeltaTime = arguments["fixedDeltaTime"].get<double>();
            if (fixedDeltaTime <= 0.0 || fixedDeltaTime > 1.0)
                throw std::runtime_error("'fixedDeltaTime' must be in (0, 1]");
            Application::Get().SetFixedDeltaTime(static_cast<float>(fixedDeltaTime));
        }

        Json settings = Json::object();
        if (arguments.contains("settings"))
        {
            if (!arguments["settings"].is_object())
                throw std::runtime_error("'settings' must be an object");
            settings = arguments["settings"];
        }

        if (!settings.empty())
            ApplySettings(settings);

        Json warnings = Json::array();
        if (arguments.contains("camera") && !arguments["camera"].is_null())
            ApplyCamera(arguments["camera"], warnings);

        std::string modeError;
        if (!ApplyMode(m_Mode, modeError))
            throw std::runtime_error(modeError);

        m_AppliedSettings = SettingsRegistry::Get().Snapshot();
        m_State = State::Settling;
        m_SettleRemaining = m_SettleFrames;
        m_RunStart = std::chrono::steady_clock::now();

        Profiling::FrameMetrics::SetEnabled(true);
        Profiling::FrameMetrics::ClearCompleted();

        Log::EditorInfo("Benchmark '{}' started: scene='{}' variant='{}' mode='{}' warmup={} samples={}",
                        m_RunId, m_Scene, m_Variant, m_Mode, m_WarmupFrames, m_SampleFrames);
    }
    catch (...)
    {
        if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
            m_Owner.OnSceneStop();

        Json ignored = Json::array();
        RestoreRunState(ignored);
        m_State = State::Idle;
        throw;
    }
}

void BenchmarkController::ApplySettings(const Json& settings)
{
    Json errors = Json::array();
    for (const auto& [name, value] : settings.items())
    {
        std::string error;
        if (!SettingsRegistry::Get().SetValue(name, value, error))
            errors.push_back(error);
    }

    if (!errors.empty())
        throw std::runtime_error(std::format("Benchmark settings could not be applied: {}", JoinErrors(errors)));
}

void BenchmarkController::ApplyCamera(const Json& camera, Json& warnings) const
{
    if (m_Owner.m_EditorCamera == nullptr)
        throw std::runtime_error("Editor camera is not initialized");

    if (m_Mode == "play")
    {
        warnings.push_back("Camera overrides are ignored in Play mode; the scene's primary camera is used.");
        return;
    }

    if (!camera.is_object())
        throw std::runtime_error("'camera' must be an object");

    if (camera.value("mode", std::string{}) == "auto" || camera.value("frame", false))
    {
        AABB bounds;
        if (!m_Owner.ComputeSceneBounds(bounds))
            throw std::runtime_error("Cannot auto-frame the camera: the scene has no mesh bounds");

        const float padding = camera.value("padding", 1.2f);
        const float fov = m_Owner.m_EditorCamera->GetFov();
        const float radius = std::max(glm::length(bounds.GetSize()) * 0.5f, 0.5f);
        const float distance = radius / std::max(std::sin(glm::radians(fov) * 0.5f), 0.1f) * padding;

        glm::vec3 direction(1.0f, 0.6f, 1.0f);
        if (camera.contains("direction") && camera["direction"].is_array() && camera["direction"].size() == 3)
        {
            direction = glm::vec3(camera["direction"][0].get<float>(),
                                  camera["direction"][1].get<float>(),
                                  camera["direction"][2].get<float>());
        }
        if (glm::length(direction) < 1.0e-5f)
            throw std::runtime_error("'camera.direction' must not be zero");
        direction = glm::normalize(direction);

        const glm::vec3 center = bounds.GetCenter();
        const float pitch = glm::degrees(std::asin(std::clamp(-direction.y, -1.0f, 1.0f)));
        const float yaw = glm::degrees(std::atan2(-direction.z, -direction.x));
        m_Owner.m_EditorCamera->SetPosition(center + direction * distance);
        m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));
        if (camera.contains("fov"))
            m_Owner.m_EditorCamera->SetFov(camera["fov"].get<float>());
        return;
    }

    glm::vec3 position = m_Owner.m_EditorCamera->GetPosition();
    if (camera.contains("position"))
    {
        if (!camera["position"].is_array() || camera["position"].size() != 3)
            throw std::runtime_error("'camera.position' must be an array of three numbers");
        position = glm::vec3(camera["position"][0].get<float>(),
                             camera["position"][1].get<float>(),
                             camera["position"][2].get<float>());
    }

    const bool hasTarget = camera.contains("target") || camera.contains("lookAt");
    if (hasTarget)
    {
        const Json& targetValue = camera.contains("target") ? camera["target"] : camera["lookAt"];
        if (!targetValue.is_array() || targetValue.size() != 3)
            throw std::runtime_error("'camera.target' must be an array of three numbers");

        const glm::vec3 target(targetValue[0].get<float>(),
                               targetValue[1].get<float>(),
                               targetValue[2].get<float>());
        glm::vec3 direction = target - position;
        if (glm::length(direction) < 1.0e-5f)
            throw std::runtime_error("Camera position and target are identical");
        direction = glm::normalize(direction);

        const float pitch = glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
        const float yaw = glm::degrees(std::atan2(direction.z, direction.x));
        m_Owner.m_EditorCamera->SetPosition(position);
        m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));
    }
    else
    {
        const float pitch = camera.value("pitch", m_Owner.m_EditorCamera->GetPitch());
        const float yaw = camera.value("yaw", m_Owner.m_EditorCamera->GetYaw());
        m_Owner.m_EditorCamera->SetPosition(position);
        m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));
    }

    if (camera.contains("fov"))
    {
        const float fov = camera["fov"].get<float>();
        if (fov <= 1.0f || fov >= 179.0f)
            throw std::runtime_error("'camera.fov' must be between 1 and 179 degrees");
        m_Owner.m_EditorCamera->SetFov(fov);
    }
}

bool BenchmarkController::ApplyMode(const std::string& mode, std::string& error) const
{
    if (mode != "edit" && mode != "simulate" && mode != "play")
    {
        error = std::format("Unknown benchmark mode '{}' (expected edit, simulate or play)", mode);
        return false;
    }

    if (mode == "edit")
    {
        if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
            m_Owner.OnSceneStop();
        return true;
    }

    if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
        m_Owner.OnSceneStop();

    if (mode == "simulate")
    {
        m_Owner.OnSceneSimulate();
        return true;
    }

    if (!m_Owner.m_ActiveScene->GetPrimaryCameraEntity())
    {
        error = "Cannot benchmark in Play mode: the scene has no primary camera";
        return false;
    }

    m_Owner.m_CameraEntity = m_Owner.m_ActiveScene->GetPrimaryCameraEntity();
    m_Owner.OnScenePlay();
    return true;
}

void BenchmarkController::Tick()
{
    if (m_State != State::Settling && m_State != State::Warming && m_State != State::Sampling)
        return;

    if (m_State == State::Settling)
    {
        if (m_SettleRemaining > 0)
            --m_SettleRemaining;
        if (m_SettleRemaining == 0)
        {
            m_State = State::Warming;
            Profiling::FrameMetrics::ClearCompleted();
        }
        return;
    }

    if (m_State == State::Warming)
    {
        const std::vector<Profiling::FrameSample> completed = Profiling::FrameMetrics::ConsumeCompleted();
        m_WarmupSeen += static_cast<uint32_t>(completed.size());
        if (m_WarmupSeen >= m_WarmupFrames)
        {
            m_State = State::Sampling;
            m_Samples.clear();
            m_InvalidGpuSamples = 0;
            Profiling::FrameMetrics::ClearCompleted();
            m_SamplingStart = std::chrono::steady_clock::now();
            const auto [userTime, kernelTime] = ReadProcessCpuTimes100ns();
            m_ProcessUserStart100ns = userTime;
            m_ProcessKernelStart100ns = kernelTime;
        }
        return;
    }

    const std::vector<Profiling::FrameSample> completed = Profiling::FrameMetrics::ConsumeCompleted();
    for (const Profiling::FrameSample& sample : completed)
    {
        m_Samples.push_back(sample);
        m_HadGpuTimings = m_HadGpuTimings || sample.Gpu.IsValid;
        if (!sample.Gpu.IsValid)
            ++m_InvalidGpuSamples;

        if (m_Samples.size() >= m_SampleFrames)
            break;
    }

    if (m_Samples.size() >= m_SampleFrames)
        Finish();
}

void BenchmarkController::Finish()
{
    const auto finishTime = std::chrono::steady_clock::now();
    const auto [userTime, kernelTime] = ReadProcessCpuTimes100ns();
    m_ProcessUserEnd100ns = userTime;
    m_ProcessKernelEnd100ns = kernelTime;

    Profiling::FrameMetrics::SetEnabled(false);
    Profiling::FrameMetrics::ClearCompleted();
    m_AppliedSettings = SettingsRegistry::Get().Snapshot();

    const glm::vec2 renderSize = Renderer::GetRenderImageSize();
    const glm::vec2 outputSize = Renderer::GetOutputImageSize();

    Json warnings = Json::array();
    RestoreRunState(warnings);

    if (!Renderer::SupportsGPUTimings())
        warnings.push_back("GPU timestamp queries are not supported by the active device; GPU metrics are invalid.");
    else if (m_InvalidGpuSamples > 0)
        warnings.push_back(std::format("{} of {} sampled frames had invalid GPU timings.",
                                       m_InvalidGpuSamples, m_Samples.size()));
    if (VulkanContext::Get().GetPresentMode() == vk::PresentModeKHR::eFifo)
        warnings.push_back("The swapchain uses FIFO presentation, so CPU frame time can be capped by vblank.");
    if (m_Samples.size() < m_SampleFrames)
        warnings.push_back(std::format("Only {} of the requested {} samples were collected.",
                                       m_Samples.size(), m_SampleFrames));

    const double durationSeconds = std::chrono::duration<double>(finishTime - m_SamplingStart).count();
    const double processCpuMs =
        (static_cast<double>(m_ProcessUserEnd100ns) - static_cast<double>(m_ProcessUserStart100ns) +
         static_cast<double>(m_ProcessKernelEnd100ns) - static_cast<double>(m_ProcessKernelStart100ns)) / 10000.0;

    Json metrics = Json::object();

    const auto addStat = [&metrics](const std::string_view name, const std::vector<double>& values)
    {
        std::vector<double> copy = values;
        metrics[std::string(name)] = StatsToJson(ComputeMetricStats(copy));
    };

    const auto collect = [this](const std::function<double(const Profiling::FrameSample&)>& getter)
    {
        std::vector<double> values;
        values.reserve(m_Samples.size());
        for (const Profiling::FrameSample& sample : m_Samples)
            values.push_back(getter(sample));
        return values;
    };

    addStat("cpu.frame_ms", collect([](const auto& sample) { return sample.FrameMilliseconds; }));
    for (size_t index = 0; index < Profiling::FrameScopeCount; ++index)
    {
        const std::string name = std::format("cpu.{}_ms",
            Profiling::FrameMetrics::ScopeName(static_cast<Profiling::FrameScope>(index)));
        addStat(name, collect([index](const auto& sample) { return sample.ScopeMilliseconds[index]; }));
    }
    addStat("cpu.active_ms", collect([](const auto& sample)
    {
        const auto& scopes = sample.ScopeMilliseconds;
        const double draw = scopes[static_cast<size_t>(Profiling::FrameScope::Draw)];
        const double wait = scopes[static_cast<size_t>(Profiling::FrameScope::VkWaitFences)];
        const double acquire = scopes[static_cast<size_t>(Profiling::FrameScope::VkAcquire)];
        return scopes[static_cast<size_t>(Profiling::FrameScope::Update)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::UiBuild)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::UiRender)] +
            std::max(0.0, draw - wait - acquire) +
            scopes[static_cast<size_t>(Profiling::FrameScope::Present)];
    }));
    addStat("cpu.active_no_ui_ms", collect([](const auto& sample)
    {
        const auto& scopes = sample.ScopeMilliseconds;
        const double draw = scopes[static_cast<size_t>(Profiling::FrameScope::Draw)];
        const double wait = scopes[static_cast<size_t>(Profiling::FrameScope::VkWaitFences)];
        const double acquire = scopes[static_cast<size_t>(Profiling::FrameScope::VkAcquire)];
        return std::max(0.0,
            scopes[static_cast<size_t>(Profiling::FrameScope::Update)] +
            std::max(0.0, draw - wait - acquire) +
            scopes[static_cast<size_t>(Profiling::FrameScope::Present)]);
    }));
    addStat("cpu.unaccounted_ms", collect([](const auto& sample)
    {
        const auto& scopes = sample.ScopeMilliseconds;
        const double measured = scopes[static_cast<size_t>(Profiling::FrameScope::Update)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::UiBuild)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::UiRender)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::Draw)] +
            scopes[static_cast<size_t>(Profiling::FrameScope::Present)];
        return std::max(0.0, sample.FrameMilliseconds - measured);
    }));
    addStat("cpu.fps", collect([](const auto& sample) { return 1000.0 / std::max(sample.FrameMilliseconds, 1.0e-6); }));

    addStat("gpu.frame_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.FrameMilliseconds); }));
    addStat("gpu.depth_prepass_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.DepthPrePassMilliseconds); }));
    addStat("gpu.shadow_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.ShadowPassMilliseconds); }));
    addStat("gpu.omni_shadow_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.OmniShadowPassMilliseconds); }));
    addStat("gpu.light_culling_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.LightCullingPassMilliseconds); }));
    addStat("gpu.opaque_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.OpaquePassMilliseconds); }));
    addStat("gpu.grass_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.GrassPassMilliseconds); }));
    addStat("gpu.particles_simulate_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.ParticlesSimulateMilliseconds); }));
    addStat("gpu.particles_draw_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.ParticlesDrawMilliseconds); }));
    addStat("gpu.transparent_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.TransparentPassMilliseconds); }));
    addStat("gpu.transparency_resolve_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.TransparencyResolvePassMilliseconds); }));
    addStat("gpu.bloom_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.BloomPassMilliseconds); }));
    addStat("gpu.ao_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.AmbientOcclusionPassMilliseconds); }));
    addStat("gpu.aa_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.AntialiasingPassMilliseconds); }));
    addStat("gpu.tonemap_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.TonemappingPassMilliseconds); }));
    addStat("gpu.upscale_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.UpscalingPassMilliseconds); }));
    addStat("gpu.game_ui_ms", collect([](const auto& sample) { return static_cast<double>(sample.Gpu.GameUIPassMilliseconds); }));
    addStat("gpu.untimed_ms", collect([](const auto& sample)
    {
        const double timed = sample.Gpu.DepthPrePassMilliseconds + sample.Gpu.ShadowPassMilliseconds +
            sample.Gpu.OmniShadowPassMilliseconds + sample.Gpu.LightCullingPassMilliseconds +
            sample.Gpu.OpaquePassMilliseconds + sample.Gpu.GrassPassMilliseconds +
            sample.Gpu.ParticlesSimulateMilliseconds + sample.Gpu.ParticlesDrawMilliseconds +
            sample.Gpu.TransparentPassMilliseconds + sample.Gpu.TransparencyResolvePassMilliseconds +
            sample.Gpu.BloomPassMilliseconds + sample.Gpu.AmbientOcclusionPassMilliseconds +
            sample.Gpu.AntialiasingPassMilliseconds + sample.Gpu.TonemappingPassMilliseconds +
            sample.Gpu.UpscalingPassMilliseconds + sample.Gpu.GameUIPassMilliseconds;
        return std::max(0.0, static_cast<double>(sample.Gpu.FrameMilliseconds) - timed);
    }));
    addStat("gpu.fps", collect([](const auto& sample)
    {
        return sample.Gpu.FrameMilliseconds > 0.0f ? 1000.0 / sample.Gpu.FrameMilliseconds : 0.0;
    }));

    addStat("render.objects", collect([](const auto& sample) { return static_cast<double>(sample.Render.RenderObjectCount); }));
    addStat("render.unique_materials", collect([](const auto& sample) { return static_cast<double>(sample.Render.UniqueMaterialCount); }));
    addStat("render.vertices", collect([](const auto& sample) { return static_cast<double>(sample.Render.VertexCount); }));
    addStat("render.indices", collect([](const auto& sample) { return static_cast<double>(sample.Render.IndexCount); }));
    addStat("render.faces", collect([](const auto& sample) { return static_cast<double>(sample.Render.FaceCount); }));
    addStat("render.debug_line_vertices", collect([](const auto& sample) { return static_cast<double>(sample.Render.ColliderLineVertexCount); }));
    addStat("render.point_shadow_candidates", collect([](const auto& sample) { return static_cast<double>(sample.Render.PointShadowCandidateCount); }));
    addStat("render.point_shadow_casters", collect([](const auto& sample) { return static_cast<double>(sample.Render.PointShadowCasterCount); }));
    addStat("pipeline.fragment_invocations", collect([](const auto& sample) { return static_cast<double>(sample.Pipeline.FragmentShaderInvocations); }));
    addStat("memory.vram_used_mb", collect([](const auto& sample) { return sample.VramUsedMb; }));
    addStat("memory.vram_budget_mb", collect([](const auto& sample) { return sample.VramBudgetMb; }));

    const double p99Frame = metrics["cpu.frame_ms"].value("p99", 0.0);
    metrics["fps.1pct_low"] = Json{
        { "count", 1 },
        { "mean", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "median", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "p95", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "p99", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "min", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "max", p99Frame > 0.0 ? 1000.0 / p99Frame : 0.0 },
        { "stddev", 0.0 },
    };

    if (!m_OutputCsv.empty())
    {
        std::error_code errorCode;
        const std::filesystem::path outputPath(m_OutputCsv);
        if (outputPath.has_parent_path())
            std::filesystem::create_directories(outputPath.parent_path(), errorCode);

        std::ofstream csv(outputPath);
        if (!csv.is_open())
        {
            warnings.push_back(std::format("Could not write benchmark CSV '{}'", outputPath.string()));
        }
        else
        {
            csv.imbue(std::locale::classic());
            csv << std::fixed << std::setprecision(6);
            csv << "run_id,label,scene,variant,repeat,mode,frame,frame_index,timestamp,gpu_valid,gpu_source_frame";
            for (size_t index = 0; index < Profiling::FrameScopeCount; ++index)
                csv << ",cpu_" << Profiling::FrameMetrics::ScopeName(static_cast<Profiling::FrameScope>(index)) << "_ms";
            csv << ",cpu_frame_ms,cpu_active_ms,cpu_unaccounted_ms,cpu_fps";
            csv << ",gpu_frame_ms,gpu_depth_prepass_ms,gpu_shadow_ms,gpu_omni_shadow_ms,gpu_light_culling_ms"
                   ",gpu_opaque_ms,gpu_grass_ms,gpu_particles_simulate_ms,gpu_particles_draw_ms"
                   ",gpu_transparent_ms,gpu_transparency_resolve_ms,gpu_bloom_ms,gpu_ao_ms,gpu_aa_ms"
                   ",gpu_tonemap_ms,gpu_upscale_ms,gpu_game_ui_ms,gpu_untimed_ms,gpu_fps";
            csv << ",render_objects,render_unique_materials,render_vertices,render_indices,render_faces"
                   ",render_debug_line_vertices,render_point_shadow_candidates,render_point_shadow_casters"
                   ",pipeline_fragment_invocations,vram_used_mb,vram_budget_mb\n";

            for (size_t frame = 0; frame < m_Samples.size(); ++frame)
            {
                const Profiling::FrameSample& sample = m_Samples[frame];
                const auto& scopes = sample.ScopeMilliseconds;
                const double active = scopes[static_cast<size_t>(Profiling::FrameScope::Update)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::UiBuild)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::UiRender)] +
                    std::max(0.0, scopes[static_cast<size_t>(Profiling::FrameScope::Draw)] -
                                  scopes[static_cast<size_t>(Profiling::FrameScope::VkWaitFences)] -
                                  scopes[static_cast<size_t>(Profiling::FrameScope::VkAcquire)]) +
                    scopes[static_cast<size_t>(Profiling::FrameScope::Present)];
                const double measured = scopes[static_cast<size_t>(Profiling::FrameScope::Update)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::UiBuild)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::UiRender)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::Draw)] +
                    scopes[static_cast<size_t>(Profiling::FrameScope::Present)];
                const double timed = sample.Gpu.DepthPrePassMilliseconds + sample.Gpu.ShadowPassMilliseconds +
                    sample.Gpu.OmniShadowPassMilliseconds + sample.Gpu.LightCullingPassMilliseconds +
                    sample.Gpu.OpaquePassMilliseconds + sample.Gpu.GrassPassMilliseconds +
                    sample.Gpu.ParticlesSimulateMilliseconds + sample.Gpu.ParticlesDrawMilliseconds +
                    sample.Gpu.TransparentPassMilliseconds + sample.Gpu.TransparencyResolvePassMilliseconds +
                    sample.Gpu.BloomPassMilliseconds + sample.Gpu.AmbientOcclusionPassMilliseconds +
                    sample.Gpu.AntialiasingPassMilliseconds + sample.Gpu.TonemappingPassMilliseconds +
                    sample.Gpu.UpscalingPassMilliseconds + sample.Gpu.GameUIPassMilliseconds;

                csv << m_RunId << ',' << m_Label << ',' << m_Scene << ',' << m_Variant << ',' << m_Repeat << ','
                    << m_Mode << ',' << frame << ',' << sample.FrameIndex << ',' << sample.TimestampSeconds << ','
                    << (sample.Gpu.IsValid ? 1 : 0) << ',' << sample.GpuSourceFrame;
                for (size_t index = 0; index < Profiling::FrameScopeCount; ++index)
                    csv << ',' << scopes[index];
                csv << ',' << sample.FrameMilliseconds << ',' << active << ','
                    << std::max(0.0, sample.FrameMilliseconds - measured) << ','
                    << 1000.0 / std::max(sample.FrameMilliseconds, 1.0e-6);
                csv << ',' << sample.Gpu.FrameMilliseconds
                    << ',' << sample.Gpu.DepthPrePassMilliseconds
                    << ',' << sample.Gpu.ShadowPassMilliseconds
                    << ',' << sample.Gpu.OmniShadowPassMilliseconds
                    << ',' << sample.Gpu.LightCullingPassMilliseconds
                    << ',' << sample.Gpu.OpaquePassMilliseconds
                    << ',' << sample.Gpu.GrassPassMilliseconds
                    << ',' << sample.Gpu.ParticlesSimulateMilliseconds
                    << ',' << sample.Gpu.ParticlesDrawMilliseconds
                    << ',' << sample.Gpu.TransparentPassMilliseconds
                    << ',' << sample.Gpu.TransparencyResolvePassMilliseconds
                    << ',' << sample.Gpu.BloomPassMilliseconds
                    << ',' << sample.Gpu.AmbientOcclusionPassMilliseconds
                    << ',' << sample.Gpu.AntialiasingPassMilliseconds
                    << ',' << sample.Gpu.TonemappingPassMilliseconds
                    << ',' << sample.Gpu.UpscalingPassMilliseconds
                    << ',' << sample.Gpu.GameUIPassMilliseconds
                    << ',' << std::max(0.0, static_cast<double>(sample.Gpu.FrameMilliseconds) - timed)
                    << ',' << (sample.Gpu.FrameMilliseconds > 0.0f ? 1000.0 / sample.Gpu.FrameMilliseconds : 0.0);
                csv << ',' << sample.Render.RenderObjectCount
                    << ',' << sample.Render.UniqueMaterialCount
                    << ',' << sample.Render.VertexCount
                    << ',' << sample.Render.IndexCount
                    << ',' << sample.Render.FaceCount
                    << ',' << sample.Render.ColliderLineVertexCount
                    << ',' << sample.Render.PointShadowCandidateCount
                    << ',' << sample.Render.PointShadowCasterCount
                    << ',' << sample.Pipeline.FragmentShaderInvocations
                    << ',' << sample.VramUsedMb
                    << ',' << sample.VramBudgetMb << '\n';
            }
        }
    }

    m_Result = Json{
        { "runId", m_RunId },
        { "label", m_Label },
        { "scene", m_Scene },
        { "variant", m_Variant },
        { "repeat", m_Repeat },
        { "mode", m_Mode },
        { "warmupFrames", m_WarmupFrames },
        { "sampleFrames", m_SampleFrames },
        { "sampledFrames", m_Samples.size() },
        { "durationSeconds", durationSeconds },
        { "processCpuMs", processCpuMs },
        { "processCpuCores", SafeRatio(processCpuMs, durationSeconds * 1000.0) },
        { "settings", m_AppliedSettings },
        { "renderSize", Json::array({ renderSize.x, renderSize.y }) },
        { "outputSize", Json::array({ outputSize.x, outputSize.y }) },
        { "invalidGpuSamples", m_InvalidGpuSamples },
        { "gpuTimingsAvailable", m_HadGpuTimings },
        { "warnings", warnings },
        { "metrics", metrics },
        { "csvPath", m_OutputCsv },
        { "metadata", m_Metadata },
        { "startedAt", m_StartedAt },
        { "finishedAt", FormatTimestamp() },
    };

    m_State = State::Done;
    Log::EditorInfo("Benchmark '{}' finished with {} samples ({} invalid GPU samples)",
                    m_RunId, m_Samples.size(), m_InvalidGpuSamples);
}

void BenchmarkController::RestoreRunState(Json& warnings) const
{
    Profiling::FrameMetrics::SetEnabled(false);
    Profiling::FrameMetrics::ClearCompleted();
    m_Owner.m_RenderSizeOverride = m_PreviousRenderSizeOverride;
    Application::Get().SetFixedDeltaTime(m_PreviousFixedDeltaTime);

    Json restoreErrors = Json::array();
    if (!m_SettingsSnapshot.is_null() && !m_SettingsSnapshot.empty())
    {
        if (!SettingsRegistry::Get().Restore(m_SettingsSnapshot, restoreErrors))
        {
            for (const Json& error : restoreErrors)
                warnings.push_back(error);
        }
    }
}

void BenchmarkController::Cancel(const std::string& reason)
{
    if (!IsRunning())
        return;

    Json warnings = Json::array();
    RestoreRunState(warnings);
    m_LastError = reason;
    m_State = State::Idle;
    Log::EditorInfo("Benchmark '{}' cancelled: {}", m_RunId, reason);
}

Json BenchmarkController::GetStatus() const
{
    Json status{
        { "state", StateName(m_State) },
        { "running", IsRunning() },
        { "runId", m_RunId },
        { "label", m_Label },
        { "scene", m_Scene },
        { "variant", m_Variant },
        { "mode", m_Mode },
        { "warmupFrames", m_WarmupFrames },
        { "sampleFrames", m_SampleFrames },
        { "warmupSeen", m_WarmupSeen },
        { "samples", m_Samples.size() },
        { "invalidGpuSamples", m_InvalidGpuSamples },
        { "progress", m_State == State::Sampling && m_SampleFrames > 0
            ? static_cast<double>(m_Samples.size()) / static_cast<double>(m_SampleFrames)
            : 0.0 },
        { "lastError", m_LastError },
        { "resultAvailable", !m_Result.is_null() },
    };
    return Json{ { "ok", true }, { "result", status } };
}

Json BenchmarkController::GetResult() const
{
    if (m_Result.is_null())
        throw std::runtime_error("No benchmark result is available yet");
    return Json{ { "ok", true }, { "result", m_Result } };
}

}
