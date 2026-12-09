#include "Profiling/FrameMetrics.hpp"

#include "Renderer/Renderer.hpp"
#include "VulkanContext.hpp"

#include <algorithm>
#include <atomic>
#include <utility>
#include <deque>

namespace Kerberos::Profiling {

namespace {

constexpr size_t kMaxCompletedSamples = 32;

std::atomic_bool s_Enabled = false;

bool s_InFrame = false;
uint64_t s_FrameIndex = 0;
std::chrono::steady_clock::time_point s_FrameStart{};
std::array<bool, FrameScopeCount> s_ScopeActive{};
std::array<std::chrono::steady_clock::time_point, FrameScopeCount> s_ScopeStart{};
std::array<double, FrameScopeCount> s_ScopeMilliseconds{};
std::deque<FrameSample> s_Completed;

constexpr std::array<std::string_view, FrameScopeCount> kScopeNames = {
    "update",
    "scene_update",
    "editor_camera",
    "scene_render_queue",
    "ui_build",
    "ui_render",
    "draw",
    "vk_wait_fences",
    "vk_acquire",
    "vk_record",
    "vk_submit",
    "present",
};

}

void FrameMetrics::SetEnabled(const bool enabled)
{
    if (s_Enabled.exchange(enabled) == enabled)
        return;

    s_InFrame = false;
    s_ScopeActive.fill(false);
    s_ScopeMilliseconds.fill(0.0);
    s_Completed.clear();
}

bool FrameMetrics::IsEnabled()
{
    return s_Enabled.load(std::memory_order_relaxed);
}

void FrameMetrics::BeginFrame()
{
    if (!s_Enabled.load(std::memory_order_relaxed))
        return;

    s_InFrame = true;
    ++s_FrameIndex;
    s_FrameStart = std::chrono::steady_clock::now();
    s_ScopeActive.fill(false);
    s_ScopeMilliseconds.fill(0.0);
}

void FrameMetrics::EndFrame()
{
    if (!s_Enabled.load(std::memory_order_relaxed) || !s_InFrame)
        return;

    const auto now = std::chrono::steady_clock::now();
    const auto toMilliseconds = [](const std::chrono::steady_clock::duration duration)
    {
        return std::chrono::duration<double, std::milli>(duration).count();
    };

    FrameSample sample{};
    sample.FrameIndex = s_FrameIndex;
    sample.TimestampSeconds = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    sample.FrameMilliseconds = toMilliseconds(now - s_FrameStart);
    sample.ScopeMilliseconds = s_ScopeMilliseconds;
    const RendererFrameResult frameResult = Renderer::GetLatestFrameResult();
    sample.Gpu = frameResult.Timings;
    sample.GpuSourceFrame = frameResult.GpuSourceFrame;
    sample.Render = frameResult.Statistics;
    sample.Pipeline = frameResult.Pipeline;

    const MemoryBudgetInfo memoryInfo = VulkanContext::Get().GetMemoryBudgetInfo();
    sample.VramUsedMb = static_cast<double>(memoryInfo.DeviceMemoryTotalUsage) / (1024.0 * 1024.0);
    sample.VramBudgetMb = static_cast<double>(memoryInfo.DeviceMemoryTotalBudget) / (1024.0 * 1024.0);

    s_Completed.push_back(std::move(sample));
    while (s_Completed.size() > kMaxCompletedSamples)
        s_Completed.pop_front();

    s_InFrame = false;
}

void FrameMetrics::BeginScope(const FrameScope scope)
{
    if (!s_Enabled.load(std::memory_order_relaxed) || !s_InFrame ||
        static_cast<uint8_t>(scope) >= static_cast<uint8_t>(FrameScope::Count))
        return;

    const size_t index = static_cast<size_t>(scope);
    s_ScopeActive[index] = true;
    s_ScopeStart[index] = std::chrono::steady_clock::now();
}

void FrameMetrics::EndScope(const FrameScope scope)
{
    if (!s_Enabled.load(std::memory_order_relaxed) || !s_InFrame ||
        static_cast<uint8_t>(scope) >= static_cast<uint8_t>(FrameScope::Count))
        return;

    const size_t index = static_cast<size_t>(scope);
    if (!s_ScopeActive[index])
        return;

    const auto duration = std::chrono::steady_clock::now() - s_ScopeStart[index];
    s_ScopeMilliseconds[index] += std::chrono::duration<double, std::milli>(duration).count();
    s_ScopeActive[index] = false;
}

const FrameSample* FrameMetrics::GetLastCompleted()
{
    return s_Completed.empty() ? nullptr : &s_Completed.back();
}

std::vector<FrameSample> FrameMetrics::ConsumeCompleted()
{
    std::vector<FrameSample> result;
    result.reserve(s_Completed.size());
    while (!s_Completed.empty())
    {
        result.push_back(std::move(s_Completed.front()));
        s_Completed.pop_front();
    }
    return result;
}

void FrameMetrics::ClearCompleted()
{
    s_Completed.clear();
}

std::string_view FrameMetrics::ScopeName(const FrameScope scope)
{
    const size_t index = static_cast<size_t>(scope);
    return index < kScopeNames.size() ? kScopeNames[index] : std::string_view{};
}

FrameScopeTimer::FrameScopeTimer(const FrameScope scope)
    : m_Scope(scope)
    , m_Active(FrameMetrics::IsEnabled())
{
    if (m_Active)
        FrameMetrics::BeginScope(m_Scope);
}

FrameScopeTimer::~FrameScopeTimer()
{
    if (m_Active)
        FrameMetrics::EndScope(m_Scope);
}

}
