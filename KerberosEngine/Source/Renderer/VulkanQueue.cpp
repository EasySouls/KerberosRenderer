#include "VulkanQueue.hpp"

#include "Profiling/TracyInstrumentation.hpp"

#include <vector>

import Kerberos;

namespace Kerberos {

std::string_view ToString(const QueueRole role)
{
    switch (role)
    {
    case QueueRole::Graphics: return "Graphics";
    case QueueRole::Present:  return "Present";
    case QueueRole::Compute:  return "Compute";
    case QueueRole::Transfer: return "Transfer";
    default: {
        KBRAssert("Invalid QueueRole value: {}", static_cast<std::uint8_t>(role));
        return "Unknown";
    }
    }
}

void VulkanQueue::Initialize(const vk::raii::Device& device, const uint32_t family, const uint32_t index, const QueueRole role)
{
    KBR_TRACY_FUNCTION();
    
    KBRAssert(!IsValid(), "VulkanQueue is already initialized");
    KBRAssert(family != InvalidQueueFamilyIndex, "Invalid queue family index");
    KBRAssert(index < std::numeric_limits<uint32_t>::max(), "Queue index {} is too large", index);
    
    m_Device = device;
    m_Queue = device.getQueue(family, index);
    m_FamilyIndex = family;
    m_QueueIndex = index;
    m_Role = role;
    
    constexpr vk::SemaphoreTypeCreateInfo timelineTypeInfo{
        .semaphoreType = vk::SemaphoreType::eTimeline,
        .initialValue = 0
    };
    const vk::SemaphoreCreateInfo timelineCreateInfo{
        .pNext = &timelineTypeInfo
    };
    m_TimelineSemaphore = vk::raii::Semaphore{ device, timelineCreateInfo };
}

uint64_t VulkanQueue::Submit(std::span<const vk::CommandBufferSubmitInfo> commandBuffers,
    std::span<const vk::SemaphoreSubmitInfo> waitSemaphores,
    std::span<const vk::SemaphoreSubmitInfo> signalSemaphores)
{
    KBR_TRACY_FUNCTION();

    KBRAssert(IsValid(), "Cannot submit to an uninitialized VulkanQueue");
    KBRAssert(!commandBuffers.empty(), "Cannot submit an empty command buffer batch");

    std::scoped_lock lock{ m_SubmitMutex };
    
    const uint64_t signalValue = m_NextSignalValue;
    
    std::vector<vk::SemaphoreSubmitInfo> signals;
    signals.reserve(signalSemaphores.size() + 1);
    signals.assign(signalSemaphores.begin(), signalSemaphores.end());
    signals.push_back(vk::SemaphoreSubmitInfo{
        .semaphore = *m_TimelineSemaphore, 
        .value = signalValue, 
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands
    });
    
    const vk::SubmitInfo2 submitInfo{
        .waitSemaphoreInfoCount = static_cast<std::uint32_t>(waitSemaphores.size()),
        .pWaitSemaphoreInfos = waitSemaphores.data(),
        .commandBufferInfoCount = static_cast<std::uint32_t>(commandBuffers.size()),
        .pCommandBufferInfos = commandBuffers.data(),
        .signalSemaphoreInfoCount = static_cast<std::uint32_t>(signals.size()),
        .pSignalSemaphoreInfos = signals.data()
    };
    
    try
    {
        m_Queue.submit2(submitInfo, nullptr);
    }
    catch (const vk::SystemError&)
    {
        Log::CoreError("vkQueueSubmit2 failed on the {} queue (family {}, index {})",
                           ToString(m_Role), m_FamilyIndex, m_QueueIndex);
        throw;
    }
    
    ++m_NextSignalValue;
    return signalValue;
}

vk::Result VulkanQueue::Present(const vk::PresentInfoKHR& info) const
{
    KBR_TRACY_FUNCTION();

    KBRAssert(IsValid(), "Cannot present on an uninitialized VulkanQueue");
    KBRAssert(m_Role == QueueRole::Present || m_Role == QueueRole::Graphics,
              "Present must go through the present or graphics queue");

    // vkQueuePresentKHR and vkQueueSubmit2 on the same VkQueue must not run concurrently.
    std::scoped_lock lock{ m_SubmitMutex };
    return m_Queue.presentKHR(info);
}

void VulkanQueue::WaitFor(const uint64_t value, const uint64_t timeout) const
{
    if (value == 0)
        return;
    
    const vk::Semaphore semaphore = *m_TimelineSemaphore;
    const vk::SemaphoreWaitInfo waitInfo{
        .semaphoreCount = 1,
        .pSemaphores = &semaphore,
        .pValues = &value
    };
    
    const vk::Result result = m_Device.waitSemaphores(waitInfo, timeout);
    if (result != vk::Result::eSuccess)
    {
        Log::CoreError("vkWaitSemaphores failed on the {} queue (family {}, index {}) with result {}",
                           ToString(m_Role), m_FamilyIndex, m_QueueIndex, vk::to_string(result));
    }
    KBRAssert(result == vk::Result::eSuccess, "Timeline wait failed");
}

uint64_t VulkanQueue::LastSubmittedValue() const
{
    std::scoped_lock lock{ m_SubmitMutex };
    return m_NextSignalValue - 1;
}

uint64_t VulkanQueue::GetNextSignalValue() const
{
    std::scoped_lock lock{ m_SubmitMutex };
    return m_NextSignalValue;
}

uint64_t VulkanQueue::CompletedValue() const
{
    return m_Device.getSemaphoreCounterValue(*m_TimelineSemaphore);
}


}