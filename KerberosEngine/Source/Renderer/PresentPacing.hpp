#pragma once

#include "Vulkan.hpp"

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

namespace Kerberos {

/**
 * Owns the presentation-pacing policy and all of its Vulkan state.
 *
 * The rest of the engine should not contain branches for present-id, present
 * fences, or "no pacing". Call sites only ask:
 *
 *   - PaceBeforeAcquire() before acquiring the next image,
 *   - WaitForSlot(slot) before reusing a frame slot's resources,
 *   - PreparePresent(info, slot) before calling vkQueuePresentKHR.
 *
 * Mode selection is capability based and can be forced with
 * `KBR_PRESENT_PACING=none|fence|wait` for validation.
 *
 * Tiers:
 *   PresentWait  - VK_KHR_present_id + VK_KHR_present_wait.
 *   PresentFence - VK_KHR_swapchain_maintenance1 per-present fence.
 *   None         - FIFO/acquire + the existing frame-slot timeline wait.
 */
class PresentPacing final
{
public:
    enum class Mode : uint8_t
    {
        None,
        PresentWait,
        PresentFence,
    };

    struct Capabilities
    {
        bool PresentId = false;
        bool PresentWait = false;
        bool SwapchainMaintenance1 = false;
    };

    /// Parses `KBR_PRESENT_PACING`. Unknown values are ignored.
    [[nodiscard]] static std::optional<Mode> ForcedModeFromEnvironment();

    PresentPacing(const vk::raii::Device& device,
                  uint32_t frameSlots,
                  Capabilities capabilities,
                  std::optional<Mode> forcedMode = std::nullopt);

    PresentPacing(const PresentPacing&) = delete;
    PresentPacing& operator=(const PresentPacing&) = delete;

    /// Sets the current swapchain and resets per-swapchain counters.
    void SetSwapchain(vk::SwapchainKHR swapchain);

    [[nodiscard]] Mode GetMode() const { return m_Mode; }
    [[nodiscard]] std::string_view GetModeName() const;

    /// Render thread: waits for an older present before acquiring a new image.
    void PaceBeforeAcquire(const std::stop_token& stopToken);

    /// Main thread: waits for the present fence of a slot before reusing it.
    /// Returns false if the fence is still pending after the timeout.
    bool WaitForSlot(uint32_t slot);

    /// Render thread: attaches present-id or present-fence state to `info`.
    void PreparePresent(vk::PresentInfoKHR& info, uint32_t slot);

    /// Render thread: the present call failed, so its fence may never signal.
    void OnPresentFailed(uint32_t slot);

    /// Waits for in-flight presents before the swapchain is destroyed.
    void WaitForAllPresented();

private:
    [[nodiscard]] static Mode SelectMode(Capabilities capabilities,
                                         std::optional<Mode> forcedMode);

    void ResetCounters();

private:
    vk::Device m_Device = nullptr;
    PFN_vkWaitForPresentKHR m_WaitForPresent = nullptr;
    vk::SwapchainKHR m_Swapchain = nullptr;
    uint32_t m_FrameSlots = 0;
    Mode m_Mode = Mode::None;

    uint64_t m_NextPresentId = 1;
    uint64_t m_LastPresentId = 0;
    uint64_t m_LastTimeoutWarnedId = 0;

    std::vector<vk::raii::Fence> m_PresentFences;
    // uint8_t rather than bool: main waits one slot while the render thread
    // may update another slot's flag. vector<bool> would race on packed words.
    std::vector<uint8_t> m_FencePending;

    // These must outlive the vkQueuePresentKHR call. Present runs on one
    // thread at a time, so members are safe and avoid per-frame allocation.
    vk::PresentIdKHR m_PresentIdInfo{};
    uint64_t m_CurrentPresentId = 0;
    vk::SwapchainPresentFenceInfoKHR m_PresentFenceInfo{};
};

}
