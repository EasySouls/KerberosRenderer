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
	const vk::raii::Device& device = VulkanContext::Get().GetDevice();

	CreateBuffer(device,
				 bufferSize,
				 vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
				 vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
				 m_Buffer, m_BufferMemory);

	m_MappedData = m_BufferMemory.mapMemory(0, bufferSize);
}

StorageBuffer::StorageBuffer(const vk::DeviceSize bufferSize,
                             const vk::BufferUsageFlags extraUsage,
                             const BufferMemoryUsage memoryUsage)
{
	const vk::raii::Device& device = VulkanContext::Get().GetDevice();

	const vk::BufferUsageFlags usage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress | extraUsage;
    
    const vk::MemoryPropertyFlags memoryProperties = memoryUsage == BufferMemoryUsage::DeviceLocal
        ? vk::MemoryPropertyFlagBits::eDeviceLocal
        : vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;

	CreateBuffer(device,
				 bufferSize,
				 usage,
				 memoryProperties,
				 m_Buffer, m_BufferMemory);

    if (memoryUsage == BufferMemoryUsage::HostVisible)
    {
	    m_MappedData = m_BufferMemory.mapMemory(0, bufferSize);
    }

	m_BufferSize = bufferSize;
}

}
