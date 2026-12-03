#pragma once

#include "Vulkan.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <limits>
#include <span>

namespace Kerberos {

/**
 * Logical consumers of the device queues.
 * Graphics is also the fallback for every other role on devices with
 * a single usable queue family.
 */
enum class QueueRole : std::uint8_t
{
    Graphics = 0,
    Present,
    Compute,
    Transfer,
    Count
};

inline constexpr size_t QueueRoleCount = static_cast<size_t>(QueueRole::Count);
inline constexpr uint32_t InvalidQueueFamilyIndex = std::numeric_limits<uint32_t>::max();

[[nodiscard]] std::string_view ToString(QueueRole role);

class VulkanQueue
{
public:
    VulkanQueue() = default;
    
    VulkanQueue(const VulkanQueue&) = delete;
    VulkanQueue& operator=(const VulkanQueue&) = delete;
    VulkanQueue(VulkanQueue&&) = delete;
    VulkanQueue& operator=(VulkanQueue&&) = delete;
    
    void Initialize(const vk::raii::Device& device, uint32_t family, uint32_t index, QueueRole role);
    
    /**
     * Submits command buffers to the queue and signals this queue's timeline.
     * @param commandBuffers The command buffers to submit.
     * @param waitSemaphores The semaphores to wait on before submitting the command buffers.
     * @param signalSemaphores The semaphores to signal after submitting the command buffers.
     * @return The timeline value the submission will signal.
     */
    uint64_t Submit(std::span<const vk::CommandBufferSubmitInfo> commandBuffers,
                    std::span<const vk::SemaphoreSubmitInfo> waitSemaphores = {},
                    std::span<const vk::SemaphoreSubmitInfo> signalSemaphores = {});

    /**
     * Presents an image. Routes through the same mutex as Submit() because
     * vkQueuePresentKHR and vkQueueSubmit2 externally synchronize on VkQueue.
     */
    [[nodiscard]] vk::Result Present(const vk::PresentInfoKHR& info) const;
    
    
    /**
     * Waits for the queue to reach a specific timeline value.
     * Returns immediately for value 0, as this is the initial state of the timeline.
     * @param value The timeline value to wait for.
     * @param timeout The maximum time to wait, in nanoseconds.
     */
    void WaitFor(uint64_t value, uint64_t timeout = std::numeric_limits<uint64_t>::max()) const;
    
    /**
     * Highest value handed to the queue via Submit() that has been signalled by the queue.
     */
    [[nodiscard]] uint64_t LastSubmittedValue() const;
    
    /**
     * The highest value that has been signalled by the queue and is guaranteed to have completed execution.
     */
    [[nodiscard]] uint64_t CompletedValue() const;
    
    [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(m_Queue); }
    [[nodiscard]] vk::Queue GetHandle() const noexcept { return m_Queue; }
    [[nodiscard]] std::uint32_t GetFamilyIndex() const noexcept { return m_FamilyIndex; }
    [[nodiscard]] std::uint32_t GetQueueIndex() const noexcept { return m_QueueIndex; }
    [[nodiscard]] QueueRole GetRole() const noexcept { return m_Role; }
    [[nodiscard]] vk::Semaphore GetTimelineSemaphore() const noexcept { return m_TimelineSemaphore; }
    
    /**
     * The value the next Submit() will signal. This is not the last submitted
     * value, use LastSubmittedValue() for that. Waiting on this value before the
     * submission happened deadlocks.
     */
    [[nodiscard]] uint64_t GetNextSignalValue() const;
    
private:
    vk::Device m_Device = nullptr;
    vk::Queue m_Queue = nullptr;
    QueueRole m_Role = QueueRole::Graphics;
    uint32_t m_FamilyIndex = InvalidQueueFamilyIndex;
    uint32_t m_QueueIndex = 0;
    vk::raii::Semaphore m_TimelineSemaphore = nullptr;
    uint64_t m_NextSignalValue = 1;
    mutable std::mutex m_SubmitMutex;
};


}