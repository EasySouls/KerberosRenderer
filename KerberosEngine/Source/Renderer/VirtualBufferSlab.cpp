#include "VirtualBufferSlab.hpp"

import Kerberos;

namespace Kerberos {

VirtualBufferSlab::~VirtualBufferSlab()
{
    if (m_Block != nullptr)
    {
        vmaDestroyVirtualBlock(m_Block);
        m_Block = nullptr;
    }

    if (m_Allocation != nullptr)
    {
        vmaDestroyBuffer(m_Allocator, m_Buffer, m_Allocation);
        m_Allocation = nullptr;
        m_Buffer = nullptr;
    }
}

bool VirtualBufferSlab::Create(
    const VmaAllocator allocator,
    const vk::Device device,
    const vk::DeviceSize capacity,
    const vk::BufferUsageFlags usage,
    const vk::SharingMode sharingMode,
    std::span<const std::uint32_t> queueFamilies,
    const BufferLifetime lifetime,
    const bool hostVisible)
{
    KBRAssert(m_Buffer == nullptr, "Slab already created");
    
    m_Allocator = allocator;
    
    const vk::BufferCreateInfo bufferInfo{
        .size = capacity,
        .usage = usage,
        .sharingMode = sharingMode,
        .queueFamilyIndexCount = static_cast<uint32_t>(queueFamilies.size()),
        .pQueueFamilyIndices = queueFamilies.data()
    };
    
    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    // Since slabs will be generally large, we would like a dedicated allocation for it,
    // VMA pooling is intended for smaller allocations.
    allocationInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    if (hostVisible)
    {
        allocationInfo.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                VMA_ALLOCATION_CREATE_MAPPED_BIT;
    }
    else
    {
        allocationInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }
    
    const VkBufferCreateInfo rawInfo = bufferInfo;
    VmaAllocationInfo allocationResult{};
    VkBuffer rawBuffer = nullptr;
    if (vmaCreateBuffer(m_Allocator, &rawInfo, &allocationInfo,
                        &rawBuffer, &m_Allocation, &allocationResult) != VK_SUCCESS)
    {
        return false;
    }
    m_Buffer = rawBuffer;
    m_Capacity = capacity;
    m_FreeSize = capacity;
    m_MappedData = allocationResult.pMappedData;

    // Host-visible staging slabs do not request SHADER_DEVICE_ADDRESS, and
    // vkGetBufferDeviceAddress is invalid for such a buffer.
    if (usage & vk::BufferUsageFlagBits::eShaderDeviceAddress)
    {
        const vk::BufferDeviceAddressInfo addressInfo{
            .buffer = m_Buffer
        };
        m_BaseAddress = device.getBufferAddress(addressInfo);
    }
    
    VmaVirtualBlockCreateInfo blockInfo{};
    blockInfo.size = capacity;
    blockInfo.flags = lifetime == BufferLifetime::Transient
        ? VMA_VIRTUAL_BLOCK_CREATE_LINEAR_ALGORITHM_BIT
        : VmaVirtualBlockCreateFlags{};
    if (vmaCreateVirtualBlock(&blockInfo, &m_Block) != VK_SUCCESS)
    {
        vmaDestroyBuffer(m_Allocator, m_Buffer, m_Allocation);
        m_Buffer = nullptr;
        m_Allocation = nullptr;
        return false;
    }
    
    return true;
}

std::optional<VirtualBufferSlab::Slice> VirtualBufferSlab::Allocate(
    const vk::DeviceSize size,
    const vk::DeviceSize alignment,
    const bool upperAddress)
{
    VmaVirtualAllocationCreateInfo createInfo{};
    createInfo.size = size;
    createInfo.alignment = alignment;
    createInfo.flags = upperAddress ? VMA_VIRTUAL_ALLOCATION_CREATE_UPPER_ADDRESS_BIT : VmaVirtualAllocationCreateFlags{};
    
    VmaVirtualAllocation handle = nullptr;
    vk::DeviceSize offset = 0;
    if (vmaVirtualAllocate(m_Block, &createInfo, &handle, &offset) != VK_SUCCESS)
    {
        return std::nullopt;
    }
    
    m_FreeSize -= size;

    return Slice{ .Handle = handle, .Offset = offset, .Size = size };
}

void VirtualBufferSlab::Free(const Slice& slice)
{
    if (slice.Handle != nullptr && m_Block != nullptr)
    {
        vmaVirtualFree(m_Block, slice.Handle);
        m_FreeSize += slice.Size;
    }
}

void VirtualBufferSlab::Reset()
{
    // Transient slabs only. The caller must have waited for the frame slot's
    // timeline value, clearing while the GPU reads the slab is a use-after-free
    // that the validation layers cannot detect.
    if (m_Block != nullptr)
    {
        vmaClearVirtualBlock(m_Block);
    }

    m_FreeSize = m_Capacity;
}

void VirtualBufferSlab::Flush(const vk::DeviceSize offset, const vk::DeviceSize size) const
{
    vmaFlushAllocation(m_Allocator, m_Allocation, offset, size);
}

void VirtualBufferSlab::Invalidate(const vk::DeviceSize offset, const vk::DeviceSize size) const
{
    vmaInvalidateAllocation(m_Allocator, m_Allocation, offset, size);
}

}