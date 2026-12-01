#include "StagingRing.hpp"

#include "VulkanContext.hpp"
#include "Renderer/VulkanQueue.hpp"

#include <algorithm>
#include <stdexcept>

import Kerberos;

namespace Kerberos {

bool StagingRing::Initialize(const VulkanContext& context, const vk::DeviceSize capacity, const uint32_t sliceCount)
{
    const VulkanContext::QueueSelection& selection = context.GetQueueSelection();
    if (!selection.SeparateTransfer || sliceCount < 2 || capacity < sliceCount * 512)
    {
        return false;
    }
    
    m_TransferQueue = &context.GetQueue(QueueRole::Transfer);
    m_Allocator = context.GetAllocator().get();
    
    const uint32_t family = selection.Transfer.FamilyIndex;
    
    const vk::BufferCreateInfo bufferInfo{
        .size = capacity,
        .usage = vk::BufferUsageFlagBits::eTransferSrc,
        .sharingMode = vk::SharingMode::eExclusive,
        .queueFamilyIndexCount = 1,
        .pQueueFamilyIndices = &family
    };
    
    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
    
    VkBuffer rawBuffer = VK_NULL_HANDLE;
    VmaAllocationInfo allocationResult{};
    if (vmaCreateBuffer(context.GetAllocator().get(), &*bufferInfo, &allocationInfo,
                        &rawBuffer, &m_Allocation, &allocationResult) != VK_SUCCESS)
    {
        return false;
    }
    
    m_Buffer = rawBuffer;
    m_Mapped = static_cast<std::byte*>(allocationResult.pMappedData);
    m_Capacity = capacity;
    m_SliceSize = capacity / sliceCount;
    m_SliceSize &= ~vk::DeviceSize{ 255 };
    m_Slices.assign(sliceCount, Slice{});
    m_BatchSlices.clear();
    // The first BeginBatch() advances to 0.
    m_CurrentSlice = sliceCount - 1;
    return true;
}

void StagingRing::Shutdown()
{
    if (m_Buffer == nullptr)
    {
        return;
    }

    uint64_t waitValue = 0;
    for (const Slice& slice : m_Slices)
    {
        waitValue = (std::max)(waitValue, slice.InFlightValue);
    }

    if (waitValue != 0 && m_TransferQueue != nullptr)
    {
        m_TransferQueue->WaitFor(waitValue);
    }

    vmaDestroyBuffer(m_Allocator, m_Buffer, m_Allocation);
    m_Buffer = nullptr;
    m_Allocation = nullptr;
    m_Mapped = nullptr;
    m_Capacity = 0;
    m_SliceSize = 0;
    m_Slices.clear();
    m_BatchSlices.clear();
    m_TransferQueue = nullptr;
    m_Allocator = nullptr;
}

void StagingRing::AdvanceSlice()
{
    KBRAssert(!m_Slices.empty(), "Staging ring is not initialized");

    const uint32_t next = (m_CurrentSlice + 1) % static_cast<uint32_t>(m_Slices.size());

    // Wrapping back onto a slice that this batch already fills would reset data
    // the not-yet-submitted command buffer still reads. The caller must split
    // the work into multiple jobs or grow the ring.
    if (std::ranges::find(m_BatchSlices, next) != m_BatchSlices.end())
    {
        throw std::runtime_error(
            "Upload batch exceeds the staging ring capacity, increase UploadService ring size");
    }

    if (m_Slices[next].InFlightValue != 0)
    {
        m_TransferQueue->WaitFor(m_Slices[next].InFlightValue);
    }

    m_Slices[next] = Slice{};
    m_CurrentSlice = next;
    m_BatchSlices.push_back(next);
}

void StagingRing::BeginBatch()
{
    KBRAssert(!m_Slices.empty() && m_Buffer != nullptr, "Staging ring is not initialized");
    m_BatchSlices.clear();
    AdvanceSlice();
}

StagingRing::Reservation StagingRing::Acquire(const vk::DeviceSize size, const vk::DeviceSize alignment)
{
    KBRAssert(!m_Slices.empty(), "Staging ring is not initialized");
    KBRAssert(size <= m_SliceSize,
        "Staging reservation {} is larger than the slice size {}, split the upload",
        size, m_SliceSize);

    auto alignUp = [alignment](const vk::DeviceSize value)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    };

    if (alignUp(m_Slices[m_CurrentSlice].Cursor) + size > m_SliceSize)
    {
        // The current slice cannot hold this reservation. Rotate to the next slice.
        // EndBatch stamps every slice used by the batch, so the copies recorded so far stay valid.
        AdvanceSlice();
    }

    Slice& slice = m_Slices[m_CurrentSlice];
    const vk::DeviceSize aligned = alignUp(slice.Cursor);

    const Reservation reservation{
        .Data = m_Mapped + m_CurrentSlice * m_SliceSize + aligned,
        .Offset = m_CurrentSlice * m_SliceSize + aligned,
        .Size = size,
        .Slice = m_CurrentSlice
    };
    
    slice.Cursor = aligned + size;
    
    return reservation;
}

void StagingRing::EndBatch(const uint64_t timelineValue)
{
    for (const uint32_t slice : m_BatchSlices)
    {
        m_Slices[slice].InFlightValue = timelineValue;
    }
    m_BatchSlices.clear();
}

}