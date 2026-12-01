#pragma once

#include "Vulkan.hpp"
#include "Renderer/VMA/VMA.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Kerberos {

class VulkanContext;
class VulkanQueue;

/**
 * One host-visible buffer split into N slices.
 * Only the upload thread should touch it, so no sync is needed.
 */
class StagingRing final
{
public:
    struct Reservation
    {
        std::byte* Data = nullptr;
        vk::DeviceSize Offset = 0;
        vk::DeviceSize Size = 0;
        uint32_t Slice = 0;
    };
    
    bool Initialize(const VulkanContext& context, vk::DeviceSize capacity, uint32_t sliceCount);
    void Shutdown();
    
    /**
     * Opens a new batch. Waits host-side for the slice that is about to be reused.
     * Call once before a group of reservations, then Submit() once.
     */
    void BeginBatch();
    
    [[nodiscard]] Reservation Acquire(vk::DeviceSize size, vk::DeviceSize alignment);
    
    /**
     * Records the timeline value that retires the current batch's slice.
     */
    void EndBatch(uint64_t timelineValue);
    
    [[nodiscard]] vk::Buffer Buffer() const { return m_Buffer; }
    [[nodiscard]] vk::DeviceSize Capacity() const { return m_Capacity; }
    [[nodiscard]] vk::DeviceSize SliceSize() const { return m_SliceSize; }
    
private:
    void AdvanceSlice();

private:
    VmaAllocator m_Allocator = nullptr;
    VulkanQueue* m_TransferQueue = nullptr;
    vk::Buffer m_Buffer = nullptr;
    VmaAllocation m_Allocation = nullptr;
    std::byte* m_Mapped = nullptr;
    vk::DeviceSize m_Capacity = 0;
    vk::DeviceSize m_SliceSize = 0;

    struct Slice
    {
        vk::DeviceSize Cursor = 0; 
        uint64_t InFlightValue = 0;
    };
    std::vector<Slice> m_Slices;
    std::vector<uint32_t> m_BatchSlices;
    uint32_t m_CurrentSlice = 0;
};

}