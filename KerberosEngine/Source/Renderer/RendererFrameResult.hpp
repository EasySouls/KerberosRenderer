#pragma once

#include "RendererMetricsTypes.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace Kerberos {

/// Immutable snapshot of the measurements produced by one scene submission.
///
/// The render thread publishes one result after the scene submit. Main reads a
/// copy instead of live renderer fields. Every measurement keeps its own
/// source information because GPU timings and mouse picking lag the scene
/// frame independently.
struct RendererFrameResult
{
    bool IsValid = false;

    uint32_t FrameNumber = 0;
    uint32_t FrameSlot = 0;
    uint64_t SceneValue = 0;

    GPUTimings Timings{};
    uint64_t GpuSourceFrame = 0;

    RenderStatistics Statistics{};

    PipelineStatistics Pipeline{};
    bool PipelineValid = false;

    std::optional<uint32_t> PickedEntityID;
    uint64_t PickedSourceFrame = 0;
};

/// Small double-reader-safe publication point for the latest completed result.
class RendererFrameResultStore final
{
public:
    void Publish(RendererFrameResult result)
    {
        std::scoped_lock lock{ m_Mutex };
        m_Latest = std::move(result);
    }

    [[nodiscard]] RendererFrameResult Get() const
    {
        std::scoped_lock lock{ m_Mutex };
        return m_Latest;
    }

private:
    mutable std::mutex m_Mutex;
    RendererFrameResult m_Latest{};
};

}
