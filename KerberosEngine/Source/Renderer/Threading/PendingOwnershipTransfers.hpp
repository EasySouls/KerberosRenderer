#pragma once

#include "Vulkan.hpp"

#include <mutex>
#include <utility>
#include <vector>

namespace Kerberos {

struct PendingBufferAcquire
{
    vk::Buffer Buffer = nullptr;
    vk::DeviceSize Offset = 0;
    vk::DeviceSize Size = 0;
    vk::PipelineStageFlags2 DstStage{};
    vk::AccessFlags2 DstAccess{};
    uint64_t WaitValue = 0;
    // true = QFOT acquire, exclusive resource with family indices
    // false = concurrent resource, same-family barrier with ignored family indices
    bool TransferOwnership = true;
};

struct PendingImageAcquire
{
    vk::Image Image = nullptr;
    vk::ImageSubresourceRange Range{};
    vk::ImageLayout OldLayout = vk::ImageLayout::eUndefined;
    vk::ImageLayout NewLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    vk::PipelineStageFlags2 DstStage{};
    vk::AccessFlags2 DstAccess{};
    uint64_t WaitValue = 0;
};

class PendingOwnershipTransfers final
{
public:
    PendingOwnershipTransfers(const uint32_t graphicsFamily, const uint32_t transferFamily) : m_GraphicsFamily(graphicsFamily), m_TransferFamily(transferFamily) {}
    void Push(PendingBufferAcquire acquire);
    void Push(PendingImageAcquire acquire);
    
    [[nodiscard]] uint64_t Drain(const vk::raii::CommandBuffer& graphicsCmd);
    
private:
    std::vector<PendingBufferAcquire> m_PendingBufferAcquires;
    std::vector<PendingImageAcquire> m_PendingImageAcquires;
    uint32_t m_GraphicsFamily = vk::QueueFamilyIgnored;
    uint32_t m_TransferFamily = vk::QueueFamilyIgnored;
    std::mutex m_Mutex;
};

}