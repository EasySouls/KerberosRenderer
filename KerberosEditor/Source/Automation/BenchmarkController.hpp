#pragma once

#include "Automation/Json.hpp"
#include "Profiling/FrameMetrics.hpp"

#include <glm/vec2.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kerberos {

class EditorLayer;

namespace Automation {

/// Drives a single reproducible benchmark run: applies scene/camera/
/// settings, discards warmup frames, samples CPU and GPU timings, then
/// writes per-frame CSV data and aggregate statistics.
class BenchmarkController
{
public:
    explicit BenchmarkController(EditorLayer& owner);
    ~BenchmarkController() = default;

    BenchmarkController(const BenchmarkController&) = delete;
    BenchmarkController& operator=(const BenchmarkController&) = delete;

    void Start(const Json& arguments);
    void Cancel(const std::string& reason = "cancelled");
    void Tick();

    [[nodiscard]] bool IsRunning() const;
    [[nodiscard]] Json GetStatus() const;
    [[nodiscard]] Json GetResult() const;
    [[nodiscard]] const std::string& GetLastError() const { return m_LastError; }

private:
    enum class State
    {
        Idle,
        Settling,
        Warming,
        Sampling,
        Done,
        Error
    };

    void Finish();
    void RestoreRunState(Json& warnings) const;
    void ApplyCamera(const Json& camera, Json& warnings) const;
    void ApplySettings(const Json& settings);
    bool ApplyMode(const std::string& mode, std::string& error) const;
    [[nodiscard]] static std::filesystem::path ResolveScenePath(const std::string& scene);

    [[nodiscard]] static std::string StateName(State state);
    [[nodiscard]] static bool PathsEqual(const std::filesystem::path& left,
                                         const std::filesystem::path& right);

    EditorLayer& m_Owner;

    State m_State = State::Idle;
    std::string m_LastError;
    std::string m_RunId = "run";
    std::string m_Label = "run";
    std::string m_Scene = "current";
    std::string m_Variant = "default";
    std::string m_Mode = "edit";
    int m_Repeat = 0;
    uint32_t m_WarmupFrames = 120;
    uint32_t m_SampleFrames = 600;
    uint32_t m_SettleFrames = 8;
    uint32_t m_WarmupSeen = 0;
    uint32_t m_SettleRemaining = 0;
    uint32_t m_InvalidGpuSamples = 0;
    bool m_HadGpuTimings = false;

    std::vector<Profiling::FrameSample> m_Samples;
    Json m_Metadata = Json::object();
    Json m_SettingsSnapshot = Json::object();
    Json m_AppliedSettings = Json::object();
    Json m_Result = nullptr;

    std::optional<glm::ivec2> m_PreviousRenderSizeOverride;
    std::optional<float> m_PreviousFixedDeltaTime;
    std::string m_OutputCsv;
    std::string m_StartedAt;

    std::chrono::steady_clock::time_point m_SamplingStart{};
    std::chrono::steady_clock::time_point m_RunStart{};
    uint64_t m_ProcessUserStart100ns = 0;
    uint64_t m_ProcessKernelStart100ns = 0;
    uint64_t m_ProcessUserEnd100ns = 0;
    uint64_t m_ProcessKernelEnd100ns = 0;
};

}

}
