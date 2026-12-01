#include "kbrpch.hpp"
#include "Buffer.hpp"

#include "Utils.hpp"
#include "VulkanContext.hpp"
#include "Renderer/VirtualBufferPool.hpp"

import Kerberos;

namespace {
// VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR is only a legal usage flag when
// VK_KHR_acceleration_structure is enabled, so devices without ray tracing must not request it.
vk::BufferUsageFlags AccelerationStructureInputUsage()
{
	return Kerberos::VulkanContext::Get().IsExtensionActive(vk::KHRAccelerationStructureExtensionName)
		? vk::BufferUsageFlags(vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR)
		: vk::BufferUsageFlags{};
}
}

void CreateBuffer(
	const vk::raii::Device& device,
	const vk::DeviceSize size,
	const vk::BufferUsageFlags usage,
	const vk::MemoryPropertyFlags properties,
	vk::raii::Buffer& buffer,
	vk::raii::DeviceMemory& bufferMemory
) 
{
	const vk::BufferCreateInfo bufferInfo{
		.size = size,
		.usage = usage,
		.sharingMode = vk::SharingMode::eExclusive
	};
	buffer = vk::raii::Buffer(device, bufferInfo);

	const vk::MemoryRequirements memRequirements = buffer.getMemoryRequirements();
	constexpr vk::MemoryAllocateFlagsInfo flagsInfo{ .flags = vk::MemoryAllocateFlagBits::eDeviceAddress };
	const vk::MemoryAllocateInfo allocInfo{
		.pNext = usage & vk::BufferUsageFlagBits::eShaderDeviceAddress ? &flagsInfo : nullptr,
		.allocationSize = memRequirements.size,
		.memoryTypeIndex = Kerberos::FindMemoryType(memRequirements.memoryTypeBits, properties)
	};
	bufferMemory = vk::raii::DeviceMemory(device, allocInfo);
	buffer.bindMemory(*bufferMemory, 0);
}

namespace Kerberos {

VertexBuffer::VertexBuffer(const std::vector<Vertex>& vertices) 
{
    if (vertices.empty())
    {
        return;
    }

    auto& context = VulkanContext::Get();
    const auto bytes = std::as_bytes(std::span{ vertices });

    const auto slice = context.GetVirtualBufferPool().Allocate(
        BufferClass::VertexIndex, BufferLifetime::Persistent, bytes.size());
    KBRAssert(slice.has_value(), "Vertex buffer pool exhausted");
    m_Slice = *slice;
}

IndexBuffer::IndexBuffer(const std::vector<uint32_t>& indices) 
{
    if (indices.empty())
    {
        return;
    }

    auto& context = VulkanContext::Get();
    const auto bytes = std::as_bytes(std::span{ indices });

    const auto slice = context.GetVirtualBufferPool().Allocate(
        BufferClass::VertexIndex, BufferLifetime::Persistent, bytes.size());
    KBRAssert(slice.has_value(), "Index buffer pool exhausted");
    m_Slice = *slice;
}

UniformBuffer::UniformBuffer(const vk::DeviceSize bufferSize) 
{
    auto& context = VulkanContext::Get();
    const auto slice = context.GetVirtualBufferPool().Allocate(
        BufferClass::Uniform, BufferLifetime::Persistent, bufferSize);
    KBRAssert(slice.has_value(), "Uniform buffer pool exhausted");
    m_Slice = *slice;
}

UniformBuffer::~UniformBuffer()
{
    auto& context = VulkanContext::Get();
    if (m_Slice.IsValid())
    {
        context.GetVirtualBufferPool().Release(
            m_Slice, context.GetQueue(QueueRole::Graphics).LastSubmittedValue());
    }
}

UniformBuffer::UniformBuffer(UniformBuffer&& other) noexcept
    : m_Slice(other.m_Slice)
{
    other.m_Slice = {};
}

void* UniformBuffer::GetMappedData() const
{
    KBRAssert(m_Slice.IsValid() && m_Slice.Owner != nullptr && m_Slice.Owner->IsHostVisible(),
              "Uniform buffer is not host visible");
    return VirtualBufferPool::Map(m_Slice);
}

void UniformBuffer::Flush(const vk::DeviceSize offset, const vk::DeviceSize size) const
{
    VirtualBufferPool::Flush(m_Slice, offset,
        size == vk::WholeSize ? (m_Slice.Size - offset) : size);
}

StorageBuffer::StorageBuffer(const vk::DeviceSize bufferSize,
                             const vk::BufferUsageFlags extraUsage,
                             const BufferMemoryUsage memoryUsage)
{
    // The pool class already carries TRANSFER_DST/TRANSFER_SRC and
    // SHADER_DEVICE_ADDRESS for storage buffers.
    (void)extraUsage;

    m_HostVisible = memoryUsage == BufferMemoryUsage::HostVisible;

    auto& context = VulkanContext::Get();
    const auto slice = context.GetVirtualBufferPool().Allocate(
        m_HostVisible ? BufferClass::StorageHost : BufferClass::Storage,
        BufferLifetime::Persistent, bufferSize);
    KBRAssert(slice.has_value(), "Storage buffer pool exhausted");
    m_Slice = *slice;
}

StorageBuffer::~StorageBuffer()
{
    auto& context = VulkanContext::Get();
    if (m_Slice.IsValid())
    {
        context.GetVirtualBufferPool().Release(
            m_Slice, context.GetQueue(QueueRole::Graphics).LastSubmittedValue());
    }
}

StorageBuffer::StorageBuffer(StorageBuffer&& other) noexcept
    : m_Slice(other.m_Slice), m_HostVisible(other.m_HostVisible)
{
    other.m_Slice = {};
    other.m_HostVisible = false;
}

void* StorageBuffer::GetMappedData() const
{
    if (!m_HostVisible)
    {
        return nullptr;
    }
    return VirtualBufferPool::Map(m_Slice);
}

void StorageBuffer::Flush(const vk::DeviceSize offset, const vk::DeviceSize size) const
{
    if (!m_HostVisible)
    {
        return;
    }
    VirtualBufferPool::Flush(m_Slice, offset, size == vk::WholeSize ? (m_Slice.Size - offset) : size);
}

}
