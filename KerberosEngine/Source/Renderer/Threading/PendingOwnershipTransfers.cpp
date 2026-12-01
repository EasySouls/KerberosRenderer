#include "PendingOwnershipTransfers.hpp"

namespace Kerberos {

void PendingOwnershipTransfers::Push(PendingBufferAcquire acquire)
{
    std::scoped_lock lock{ m_Mutex };
    m_PendingBufferAcquires.push_back(std::move(acquire));
}

void PendingOwnershipTransfers::Push(PendingImageAcquire acquire)
{
    std::scoped_lock lock{ m_Mutex };
    m_PendingImageAcquires.push_back(std::move(acquire));
}

uint64_t PendingOwnershipTransfers::Drain(const vk::raii::CommandBuffer& graphicsCmd)
{
    // The release side of the potential QFOTs are handled by TransferStream
    
    std::vector<PendingBufferAcquire> buffers;
    std::vector<PendingImageAcquire> images;
    {
        std::scoped_lock lock{ m_Mutex };
        buffers = std::move(m_PendingBufferAcquires);
        images = std::move(m_PendingImageAcquires);
    }
    
    uint64_t maxWaitValue = 0;
    const bool canTransferOwnership = m_GraphicsFamily != m_TransferFamily;
    
    std::vector<vk::BufferMemoryBarrier2> bufferBarriers;
    bufferBarriers.reserve(buffers.size());
    for (const PendingBufferAcquire& acquire : buffers)
    {
        maxWaitValue = std::max(maxWaitValue, acquire.WaitValue);
        
        const bool qfot = acquire.TransferOwnership && canTransferOwnership;
        
        const uint32_t srcFamily = qfot ? m_TransferFamily : vk::QueueFamilyIgnored;
        const uint32_t dstFamily = qfot ? m_GraphicsFamily : vk::QueueFamilyIgnored;

        // The transfer timeline wait in the graphics submit already establishes
        // the cross-queue memory dependency. An acquire barrier only needs the
        // destination scope. A non-NONE source scope here would claim writes
        // that were not executed on this queue.
        const vk::PipelineStageFlags2 srcStage = vk::PipelineStageFlagBits2::eNone;
        const vk::AccessFlags2 srcAccess = vk::AccessFlagBits2::eNone;
        
        bufferBarriers.push_back(vk::BufferMemoryBarrier2{
            .srcStageMask = srcStage,
            .srcAccessMask = srcAccess,
            .dstStageMask = acquire.DstStage,
            .dstAccessMask = acquire.DstAccess,
            .srcQueueFamilyIndex = srcFamily,
            .dstQueueFamilyIndex = dstFamily,
            .buffer = acquire.Buffer,
            .offset = acquire.Offset,
            .size = acquire.Size
        });
    }
    
    std::vector<vk::ImageMemoryBarrier2> imageBarriers;
    imageBarriers.reserve(images.size());
    for (const PendingImageAcquire& acquire : images)
    {
        maxWaitValue = std::max(maxWaitValue, acquire.WaitValue);
        
        const vk::PipelineStageFlags2 srcStage = vk::PipelineStageFlagBits2::eNone;
        const vk::AccessFlags2 srcAccess = vk::AccessFlagBits2::eNone;
        
        const uint32_t srcFamily = canTransferOwnership ? m_TransferFamily : vk::QueueFamilyIgnored;
        const uint32_t dstFamily = canTransferOwnership ? m_GraphicsFamily : vk::QueueFamilyIgnored;
        
        imageBarriers.push_back(vk::ImageMemoryBarrier2{
            .srcStageMask = srcStage,
            .srcAccessMask = srcAccess,
            .dstStageMask = acquire.DstStage,
            .dstAccessMask = acquire.DstAccess,
            .oldLayout = acquire.OldLayout,
            .newLayout = acquire.NewLayout,
            .srcQueueFamilyIndex = srcFamily,
            .dstQueueFamilyIndex = dstFamily,
            .image = acquire.Image,
            .subresourceRange = acquire.Range
        });
    }
    
    if (!bufferBarriers.empty() || !imageBarriers.empty())
    {
        const vk::DependencyInfo dependencyInfo{
            .bufferMemoryBarrierCount = static_cast<uint32_t>(bufferBarriers.size()),
            .pBufferMemoryBarriers = bufferBarriers.data(),
            .imageMemoryBarrierCount = static_cast<uint32_t>(imageBarriers.size()),
            .pImageMemoryBarriers = imageBarriers.data()
        };
        
        graphicsCmd.pipelineBarrier2(dependencyInfo);
    }
    
    return maxWaitValue;
}

}