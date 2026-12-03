#include "PresentPacing.hpp"

#include <algorithm>
#include <cstdlib>

import Kerberos;

namespace Kerberos {

namespace {

constexpr uint64_t PresentWaitTimeoutNanoseconds = 1'000'000'000ull; // 1 s

}

std::optional<PresentPacing::Mode> PresentPacing::ForcedModeFromEnvironment()
{
    const char* value = std::getenv("KBR_PRESENT_PACING");
    if (value == nullptr)
        return std::nullopt;

    const std::string_view text{ value };
    if (text == "none")
        return Mode::None;
    if (text == "fence")
        return Mode::PresentFence;
    if (text == "wait")
        return Mode::PresentWait;

    Log::CoreWarn("Unknown KBR_PRESENT_PACING value '{}', using automatic selection", text);
    return std::nullopt;
}

PresentPacing::Mode PresentPacing::SelectMode(const Capabilities capabilities,
                                              const std::optional<Mode> forcedMode)
{
    if (forcedMode.has_value())
    {
        switch (*forcedMode)
        {
        case Mode::None:
            return Mode::None;
        case Mode::PresentWait:
            if (capabilities.PresentId && capabilities.PresentWait)
                return Mode::PresentWait;
            Log::CoreWarn("KBR_PRESENT_PACING=wait is unsupported on this device, using FIFO pacing");
            return Mode::None;
        case Mode::PresentFence:
            if (capabilities.SwapchainMaintenance1)
                return Mode::PresentFence;
            Log::CoreWarn("KBR_PRESENT_PACING=fence is unsupported on this device, using FIFO pacing");
            return Mode::None;
        }
    }

    if (capabilities.PresentId && capabilities.PresentWait)
        return Mode::PresentWait;
    if (capabilities.SwapchainMaintenance1)
        return Mode::PresentFence;
    return Mode::None;
}

PresentPacing::PresentPacing(const vk::raii::Device& device,
                             const uint32_t frameSlots,
                             const Capabilities capabilities,
                             const std::optional<Mode> forcedMode)
    : m_Device(*device)
    , m_FrameSlots(frameSlots)
    , m_Mode(SelectMode(capabilities, forcedMode))
{
    KBRAssert(frameSlots > 0, "PresentPacing needs at least one frame slot");

    if (m_Mode == Mode::PresentWait)
    {
        m_WaitForPresent = reinterpret_cast<PFN_vkWaitForPresentKHR>(m_Device.getProcAddr("vkWaitForPresentKHR"));
        KBRAssert(m_WaitForPresent != nullptr,
                  "VK_KHR_present_wait is active but vkWaitForPresentKHR could not be loaded");
    }

    if (m_Mode == Mode::PresentFence)
    {
        m_PresentFences.reserve(frameSlots);
        m_FencePending.assign(frameSlots, 0);

        constexpr vk::FenceCreateInfo fenceInfo{
            .flags = vk::FenceCreateFlagBits::eSignaled
        };

        for (uint32_t i = 0; i < frameSlots; ++i)
            m_PresentFences.emplace_back(device, fenceInfo);
    }

    Log::CoreInfo("Present pacing: {}", GetModeName());
}

void PresentPacing::SetSwapchain(const vk::SwapchainKHR swapchain)
{
    m_Swapchain = swapchain;
    ResetCounters();
}

void PresentPacing::ResetCounters()
{
    m_NextPresentId = 1;
    m_LastPresentId = 0;
    m_LastTimeoutWarnedId = 0;
    std::ranges::fill(m_FencePending, uint8_t{ 0 });
    m_CurrentPresentId = 0;
    m_PresentIdInfo = {};
    m_PresentFenceInfo = {};
}

std::string_view PresentPacing::GetModeName() const
{
    switch (m_Mode)
    {
    case Mode::PresentWait:
        return "present_wait (present id + wait)";
    case Mode::PresentFence:
        return "present_fence (swapchain_maintenance1)";
    case Mode::None:
    default:
        return "none (FIFO + timeline slot wait)";
    }
}

void PresentPacing::PaceBeforeAcquire(const std::stop_token& stopToken)
{
    if (m_Mode != Mode::PresentWait || m_Swapchain == nullptr)
        return;

    // Keep at most MaxFramesInFlight presents in flight ahead of the
    // presentation engine.
    if (m_NextPresentId <= m_FrameSlots)
        return;

    const uint64_t waitId = m_NextPresentId - m_FrameSlots;
    const auto result = static_cast<vk::Result>(
        m_WaitForPresent(m_Device, m_Swapchain, waitId, PresentWaitTimeoutNanoseconds));

    if (result == vk::Result::eTimeout)
    {
        if (m_LastTimeoutWarnedId != waitId)
        {
            m_LastTimeoutWarnedId = waitId;
            Log::CoreWarn("vkWaitForPresentKHR timed out for present id {}", waitId);
        }
        return;
    }

    if (result != vk::Result::eSuccess)
    {
        if (result != vk::Result::eErrorOutOfDateKHR && !stopToken.stop_requested())
            Log::CoreWarn("vkWaitForPresentKHR failed for present id {}: {}", waitId, vk::to_string(result));
    }
}

bool PresentPacing::WaitForSlot(const uint32_t slot)
{
    if (m_Mode != Mode::PresentFence || slot >= m_PresentFences.size())
        return true;

    if (!m_FencePending[slot])
        return true;

    const auto result = m_Device.waitForFences(
        *m_PresentFences[slot], vk::True, PresentWaitTimeoutNanoseconds);

    if (result != vk::Result::eSuccess)
    {
        // Keep the pending flag. Resetting a fence that has not signalled is
        // invalid, PreparePresent will skip the fence for this present instead.
        Log::CoreWarn("Present fence wait for slot {} failed: {}", slot, vk::to_string(result));
        return false;
    }

    m_FencePending[slot] = 0;
    return true;
}

void PresentPacing::PreparePresent(vk::PresentInfoKHR& info, const uint32_t slot)
{
    info.pNext = nullptr;

    switch (m_Mode)
    {
    case Mode::PresentWait:
    {
        m_CurrentPresentId = m_NextPresentId++;
        m_PresentIdInfo = vk::PresentIdKHR{
            .swapchainCount = 1,
            .pPresentIds = &m_CurrentPresentId
        };
        info.pNext = &m_PresentIdInfo;
        m_LastPresentId = m_CurrentPresentId;
        break;
    }
    case Mode::PresentFence:
    {
        KBRAssert(slot < m_PresentFences.size(), "Invalid present-pacing slot");

        if (!WaitForSlot(slot))
        {
            // Presentation is not completing on schedule. Keep rendering, but
            // do not reset a pending fence or attach it to this present.
            Log::CoreWarn("Skipping present fence for slot {}, previous fence is still pending", slot);
            break;
        }

        m_Device.resetFences(*m_PresentFences[slot]);
        m_FencePending[slot] = 1;

        m_PresentFenceInfo = vk::SwapchainPresentFenceInfoKHR{
            .swapchainCount = 1,
            .pFences = &*m_PresentFences[slot]
        };
        info.pNext = &m_PresentFenceInfo;
        break;
    }
    case Mode::None:
    default:
        break;
    }
}

void PresentPacing::OnPresentFailed(const uint32_t slot)
{
    // A failed present may leave its fence pending. 
    // Keep the pending flag so the next reuse waits/times out instead of resetting a live fence. 
    // The slot will fall back to fence-less pacing if it never signals.
    static_cast<void>(slot);

    if (m_Mode == Mode::PresentWait && m_CurrentPresentId != 0)
        m_LastPresentId = m_CurrentPresentId - 1;
}

void PresentPacing::WaitForAllPresented()
{
    switch (m_Mode)
    {
    case Mode::PresentWait:
        if (m_Swapchain != nullptr && m_LastPresentId != 0)
        {
            const auto result = static_cast<vk::Result>(
                m_WaitForPresent(m_Device, m_Swapchain, m_LastPresentId, PresentWaitTimeoutNanoseconds));
            if (result != vk::Result::eSuccess)
                Log::CoreWarn("Waiting for last present id {} before swapchain recreation failed: {}",
                              m_LastPresentId, vk::to_string(result));
        }
        break;
    case Mode::PresentFence:
        for (uint32_t slot = 0; slot < m_PresentFences.size(); ++slot)
            static_cast<void>(WaitForSlot(slot));
        break;
    case Mode::None:
    default:
        break;
    }
}

}
