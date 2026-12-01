#pragma once

#include "GPUBuffer.hpp"
#include "VMA/VMA.hpp"

#include <optional>

namespace Kerberos {

class VirtualBufferSlab final
{
public:
    struct Slice
    {
        VmaVirtualAllocation Handle = nullptr;
        vk::DeviceSize Offset = 0;
        vk::DeviceSize Size = 0;
    };
    
    VirtualBufferSlab() = default;
    ~VirtualBufferSlab();
    
    VirtualBufferSlab(const VirtualBufferSlab&) = delete;
    VirtualBufferSlab& operator=(const VirtualBufferSlab&) = delete;
    VirtualBufferSlab(VirtualBufferSlab&&) = delete;
    VirtualBufferSlab& operator=(VirtualBufferSlab&&) = delete;
    
    [[nodiscard]] bool Create(VmaAllocator allocator,
                              vk::Device device,
                              vk::DeviceSize capacity,
                              vk::BufferUsageFlags usage,
                              vk::SharingMode sharingMode,
                              std::span<const std::uint32_t> queueFamilies,
                              BufferLifetime lifetime,
                              bool hostVisible);

    [[nodiscard]] std::optional<Slice> Allocate(vk::DeviceSize size,
                                                vk::DeviceSize alignment,
                                                bool upperAddress = false);
    void Free(const Slice& slice);
    void Reset();
    
    void Flush(vk::DeviceSize offset, vk::DeviceSize size) const;
    void Invalidate(vk::DeviceSize offset, vk::DeviceSize size) const;

    [[nodiscard]] vk::Buffer Handle() const { return m_Buffer; }
    [[nodiscard]] vk::DeviceAddress BaseAddress() const { return m_BaseAddress; }
    [[nodiscard]] void* MappedData() const { return m_MappedData; }
    [[nodiscard]] vk::DeviceSize Capacity() const { return m_Capacity; }
    [[nodiscard]] bool IsHostVisible() const { return m_MappedData != nullptr; }
    [[nodiscard]] vk::DeviceSize Used() const { return m_Capacity - m_FreeSize; }
    [[nodiscard]] VmaVirtualBlock Block() const { return m_Block; }

private:
    VmaAllocator m_Allocator = nullptr;
    VmaAllocation m_Allocation = nullptr;
    VmaVirtualBlock m_Block = nullptr;
    vk::Buffer m_Buffer = nullptr;
    vk::DeviceAddress m_BaseAddress = 0;
    vk::DeviceSize m_Capacity = 0;
    void* m_MappedData = nullptr;
    vk::DeviceSize m_FreeSize = 0;
};

}