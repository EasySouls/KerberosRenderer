#pragma once

#include "Renderer/RendererMetricsTypes.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <vector>

namespace Kerberos::Profiling {

enum class FrameScope : uint8_t
{
    Update,
    SceneUpdate,
    EditorCamera,
    SceneRenderQueue,
    UiBuild,
    UiRender,
    Draw,
    VkWaitFences,
    VkAcquire,
    VkRecord,
    VkSubmit,
    Present,
    Count
};

inline constexpr size_t FrameScopeCount = static_cast<size_t>(FrameScope::Count);

struct FrameSample
{
    uint64_t FrameIndex = 0;
    double TimestampSeconds = 0.0;
    double FrameMilliseconds = 0.0;
    std::array<double, FrameScopeCount> ScopeMilliseconds{};
    GPUTimings Gpu{};
    uint64_t GpuSourceFrame = 0;
    RenderStatistics Render{};
    PipelineStatistics Pipeline{};
    double VramUsedMb = 0.0;
    double VramBudgetMb = 0.0;
};

/// Lightweight, opt-in frame timing for automated benchmarks. 
/// Disabled builds pay only an atomic load per scope. 
/// The GPU values are copied from the renderer's latest resolved timestamp results, 
/// so their source frame is exposed explicitly. 
/// They lag the CPU frame by frames-in-flight.
class FrameMetrics
{
public:
    static void SetEnabled(bool enabled);
    static bool IsEnabled();

    static void BeginFrame();
    static void EndFrame();

    static void BeginScope(FrameScope scope);
    static void EndScope(FrameScope scope);

    static const FrameSample* GetLastCompleted();
    static std::vector<FrameSample> ConsumeCompleted();
    static void ClearCompleted();

    static std::string_view ScopeName(FrameScope scope);
};

class FrameScopeTimer
{
public:
    explicit FrameScopeTimer(FrameScope scope);
    ~FrameScopeTimer();

    FrameScopeTimer(const FrameScopeTimer&) = delete;
    FrameScopeTimer& operator=(const FrameScopeTimer&) = delete;

private:
    FrameScope m_Scope;
    bool m_Active;
};

}

#define KBR_FRAME_SCOPE_COMBINE_INNER(A, B) A##B
#define KBR_FRAME_SCOPE_COMBINE(A, B) KBR_FRAME_SCOPE_COMBINE_INNER(A, B)
#define KBR_FRAME_SCOPE(scope) \
    ::Kerberos::Profiling::FrameScopeTimer KBR_FRAME_SCOPE_COMBINE(kbrFrameScope, __LINE__)(scope)
