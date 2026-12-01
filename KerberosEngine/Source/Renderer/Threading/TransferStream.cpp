#include "TransferStream.hpp"

#include "VulkanContext.hpp"
#include "Renderer/GPUBuffer.hpp"
#include "Renderer/Threading/StagingRing.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

import Kerberos;

namespace Kerberos {


TransferStream::TransferStream(VulkanContext& context, StagingRing& stagingRing)
    : m_Context(context), m_StagingRing(stagingRing)
{
    const vk::raii::Device& device = context.GetDevice();
    
    const vk::CommandPoolCreateInfo poolCreateInfo{
        .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
        .queueFamilyIndex = context.GetQueueSelection().Transfer.FamilyIndex,
    };
    
    m_Pool = vk::raii::CommandPool(device, poolCreateInfo);
    
    const vk::CommandBufferAllocateInfo allocateInfo{
        .commandPool = *m_Pool,
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = static_cast<uint32_t>(CommandBufferRingSize)
    };
    
    m_CommandBuffers = device.allocateCommandBuffers(allocateInfo);
    m_CommandBufferValues.assign(CommandBufferRingSize, 0);
    m_CommandBufferIndex = CommandBufferRingSize - 1;
}

vk::raii::CommandBuffer& TransferStream::CurrentCommandBuffer()
{
    KBRAssert(!m_CommandBuffers.empty(), "TransferStream is not initialized");
    return m_CommandBuffers[m_CommandBufferIndex];
}

void TransferStream::Begin()
{
    KBRAssert(!m_Recording, "TransferStream::Begin called while a batch is already recording");

    m_BufferAcquires.clear();
    m_ImageAcquires.clear();
    m_OnSubmitted = {};

    // Rotate command buffers and wait only for the one being reused. The
    // upload thread must never reset or re-record a command buffer that the
    // transfer queue may still be executing.
    m_CommandBufferIndex = (m_CommandBufferIndex + 1) % m_CommandBuffers.size();
    const uint64_t pendingValue = m_CommandBufferValues[m_CommandBufferIndex];
    if (pendingValue != 0)
    {
        m_Context.GetQueue(QueueRole::Transfer).WaitFor(pendingValue);
        m_CommandBufferValues[m_CommandBufferIndex] = 0;
    }

    vk::raii::CommandBuffer& commandBuffer = CurrentCommandBuffer();
    commandBuffer.reset();
    commandBuffer.begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
    
    m_StagingRing.BeginBatch();
    m_Recording = true;
}

void TransferStream::Upload(
    const GPUBuffer& destination,
    const vk::DeviceSize destinationOffset,
    const std::span<const std::byte> data,
    const vk::PipelineStageFlags2 dstStage,  
    const vk::AccessFlags2 dstAccess)
{
    if (data.empty())
    {
        return;
    }

    const vk::DeviceSize sliceSize = m_StagingRing.SliceSize();
    KBRAssert(sliceSize > 0 && data.size() <= sliceSize * 4,
              "Upload of {} bytes is too large for the staging ring slice size {}",
              data.size(), sliceSize);

    vk::DeviceSize copied = 0;
    while (copied < data.size())
    {
        const vk::DeviceSize chunk = (std::min)(data.size() - copied, sliceSize);
        const StagingRing::Reservation staging = m_StagingRing.Acquire(chunk, 16);

        std::memcpy(staging.Data, data.data() + copied, chunk);

        CurrentCommandBuffer().copyBuffer(
            m_StagingRing.Buffer(),
            destination.Buffer,
            vk::BufferCopy{
                .srcOffset = staging.Offset,
                .dstOffset = destination.Offset + destinationOffset + copied,
                .size = chunk
            });

        copied += chunk;
    }

    // Pooled buffers use concurrent sharing, so there is no ownership release to record here.
    // The semaphore signal makes the copy available, the graphics-side acquire barrier in Drain() makes
    // it visible. Standalone exclusive buffers push a ReleaseBufferOwnership record instead.
    m_BufferAcquires.push_back(PendingBufferAcquire{
        .Buffer = destination.Buffer,
        .Offset = destination.Offset + destinationOffset,
        .Size = data.size(),
        .DstStage = dstStage,
        .DstAccess = dstAccess,
        .WaitValue = 0,                 // stamped at Submit
        .TransferOwnership = false      // pooled slabs are concurrent
    });
}

void TransferStream::UploadImage(
    const vk::Image& destination,
    const vk::ImageLayout finalLayout,
    const vk::PipelineStageFlags2 dstStage,
    const vk::AccessFlags2 dstAccess,
    std::span<const ImageUploadRegion> regions)
{
    if (regions.empty())
    {
        return;
    }

    uint32_t baseMipLevel = (std::numeric_limits<uint32_t>::max)();
    uint32_t lastMipLevel = 0;
    uint32_t baseArrayLayer = (std::numeric_limits<uint32_t>::max)();
    uint32_t lastArrayLayer = 0;

    for (const ImageUploadRegion& region : regions)
    {
        baseMipLevel = std::min(baseMipLevel, region.Subresource.mipLevel);
        lastMipLevel = std::max(lastMipLevel, region.Subresource.mipLevel);
        baseArrayLayer = std::min(baseArrayLayer, region.Subresource.baseArrayLayer);
        lastArrayLayer = std::max(lastArrayLayer,
            region.Subresource.baseArrayLayer + region.Subresource.layerCount - 1);
    }

    const vk::ImageSubresourceRange range{
        .aspectMask = regions.front().Subresource.aspectMask,
        .baseMipLevel = baseMipLevel,
        .levelCount = lastMipLevel - baseMipLevel + 1,
        .baseArrayLayer = baseArrayLayer,
        .layerCount = lastArrayLayer - baseArrayLayer + 1
    };

    const vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eNone,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = destination,
        .subresourceRange = range
    };
    
    CurrentCommandBuffer().pipelineBarrier2({
        .dependencyFlags = {},
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier
    });

    for (const ImageUploadRegion& region : regions)
    {
        KBRAssert(!region.Data.empty(), "Image upload region has no data");

        const StagingRing::Reservation staging = m_StagingRing.Acquire(region.Data.size(), 16);
        std::memcpy(staging.Data, region.Data.data(), region.Data.size());

        CurrentCommandBuffer().copyBufferToImage(
            m_StagingRing.Buffer(),
            destination,
            vk::ImageLayout::eTransferDstOptimal,
            vk::BufferImageCopy{
                .bufferOffset = staging.Offset,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = region.Subresource,
                .imageOffset = region.Offset,
                .imageExtent = region.Extent
            });
    }

    m_ImageAcquires.push_back(PendingImageAcquire{
        .Image = destination,
        .Range = range,
        .OldLayout = vk::ImageLayout::eTransferDstOptimal,
        .NewLayout = finalLayout,
        .DstStage = dstStage,
        .DstAccess = dstAccess,
        .WaitValue = 0, // stamped at Submit
    });
}

void TransferStream::ReleaseToGraphics(const vk::Image& image,
                                       const vk::ImageSubresourceRange& range,
                                       const vk::ImageLayout currentLayout)
{
    m_ImageAcquires.push_back(PendingImageAcquire{
        .Image = image,
        .Range = range,
        .OldLayout = currentLayout,
        .NewLayout = currentLayout,
        .DstStage = vk::PipelineStageFlagBits2::eAllCommands,
        .DstAccess = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .WaitValue = 0, // stamped at Submit
    });
}

uint64_t TransferStream::Submit()
{
    KBRAssert(m_Recording, "TransferStream::Submit called without Begin");

    CurrentCommandBuffer().end();
    m_Recording = false;
    
    const std::array<vk::CommandBufferSubmitInfo, 1> commands{
        vk::CommandBufferSubmitInfo{
            .commandBuffer = *CurrentCommandBuffer()
        }
    };
    
    const uint64_t value = m_Context.GetQueue(QueueRole::Transfer).Submit(commands);
    m_CommandBufferValues[m_CommandBufferIndex] = value;
    
    m_StagingRing.EndBatch(value);
    
    for (PendingBufferAcquire& acquire : m_BufferAcquires)
    {
        acquire.WaitValue = value;
        m_Context.GetPendingTransfers().Push(acquire);
    }
    for (PendingImageAcquire& acquire : m_ImageAcquires)
    {
        acquire.WaitValue = value;
        m_Context.GetPendingTransfers().Push(acquire);
    }
    m_BufferAcquires.clear();
    m_ImageAcquires.clear();

    if (m_OnSubmitted)
    {
        auto callback = std::move(m_OnSubmitted);
        m_OnSubmitted = {};
        callback();
    }

    return value;
}

void TransferStream::OnSubmitted(std::move_only_function<void()> callback)
{
    KBRAssert(!m_OnSubmitted, "OnSubmitted already registered for this batch");
    m_OnSubmitted = std::move(callback);
}

void TransferStream::Abort()
{
    if (!m_Recording)
    {
        return;
    }

    CurrentCommandBuffer().end();
    m_Recording = false;
    m_BufferAcquires.clear();
    m_ImageAcquires.clear();
    m_OnSubmitted = {};
}

}
