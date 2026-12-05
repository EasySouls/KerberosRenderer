#include "DescriptorAllocator.hpp"

#include "VulkanContext.hpp"

#include "Profiling/Profilers.hpp"

import Kerberos;

namespace Kerberos
{
	DescriptorAllocator::DescriptorAllocator(const uint32_t maxSets,
	                                         const vk::DeviceSize bufferHeapSize,
	                                         const vk::BufferUsageFlags descriptorBufferUsage,
	                                         const vk::DescriptorPoolCreateFlags poolFlags)
	{
		KBR_TRACY_FUNCTION();

		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();
		const auto& physicalDevice = context.GetPhysicalDevice();

		m_UseDescriptorBuffers = context.UseDescriptorBuffers();
		m_DescriptorBufferUsage = descriptorBufferUsage;

		if (m_UseDescriptorBuffers)
		{
			VkBufferCreateInfo bufferInfo{};
			bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
			bufferInfo.size = bufferHeapSize;
			bufferInfo.usage = static_cast<VkBufferUsageFlags>(descriptorBufferUsage) |
			                   VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
			bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			VmaAllocationCreateInfo allocInfo{};
			allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;

			VkBuffer buffer = nullptr;
			if (vmaCreateBuffer(VulkanContext::Get().GetAllocator().get(), &bufferInfo, &allocInfo, &buffer, &m_Allocation, nullptr) != VK_SUCCESS)
				KBRAssert(false, "Failed to create descriptor buffer!");

			m_Handle = vk::Buffer(buffer);
			vmaMapMemory(VulkanContext::Get().GetAllocator().get(), m_Allocation, &m_MappedData);

			const vk::BufferDeviceAddressInfo addressInfo{ .buffer = m_Handle };
			m_DeviceAddress = device.getBufferAddress(addressInfo);

			m_CurrentOffset = 0;

			const auto result = physicalDevice.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorBufferPropertiesEXT>();
			const auto descBufferProps = result.get<vk::PhysicalDeviceDescriptorBufferPropertiesEXT>();

			m_OffsetAlignment = descBufferProps.descriptorBufferOffsetAlignment;
		}
		else
		{
			// Create a descriptor pool for traditional descriptor sets

			std::vector<vk::DescriptorPoolSize> poolSizes = {
				{ .type = vk::DescriptorType::eUniformBuffer, .descriptorCount = maxSets },
				{ .type = vk::DescriptorType::eStorageBuffer, .descriptorCount = maxSets },
				{ .type = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = maxSets },
				{ .type = vk::DescriptorType::eStorageImage, .descriptorCount = maxSets },
				{ .type = vk::DescriptorType::eSampledImage, .descriptorCount = maxSets },
				{ .type = vk::DescriptorType::eSampler, .descriptorCount = maxSets }
			};

			if (context.SupportsRayTracing())
			{
				poolSizes.push_back(
					{ .type = vk::DescriptorType::eAccelerationStructureKHR, .descriptorCount = maxSets });
			}

			const vk::DescriptorPoolCreateInfo poolInfo{
				.flags = poolFlags,
				.maxSets = maxSets,
				.poolSizeCount = static_cast<uint32_t>(poolSizes.size()),
				.pPoolSizes = poolSizes.data()
			};
			m_DescriptorPool = vk::raii::DescriptorPool{ device, poolInfo };
		}
	}

	DescriptorAllocator::~DescriptorAllocator()
	{
		KBR_TRACY_FUNCTION();

		if (!m_UseDescriptorBuffers)
			return; // The traditional path owns no VMA allocation.

		const auto& allocator = VulkanContext::Get().GetAllocator().get();

		vmaUnmapMemory(allocator, m_Allocation);
		vmaDestroyBuffer(allocator, m_Handle, m_Allocation);
	}

	ShaderResourceSet DescriptorAllocator::Allocate(const vk::raii::DescriptorSetLayout& layout, const std::string& debugName)
	{
		KBR_TRACY_FUNCTION();

		ShaderResourceSet set{};

		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();

		if (m_UseDescriptorBuffers)
		{
			const vk::DeviceSize layoutSize = layout.getSizeEXT();

			auto alignOffset = [](const vk::DeviceSize offset, const vk::DeviceSize alignment)
				{
					return (offset + alignment - 1) & ~(alignment - 1);
				};

			m_CurrentOffset = alignOffset(m_CurrentOffset, m_OffsetAlignment);

			set.UsesDescriptorBuffer = true;
			set.DescriptorBufferUsage = m_DescriptorBufferUsage;
			set.BackingBuffer = m_Handle;
			set.BufferAddress = m_DeviceAddress;
			set.BufferOffset = m_CurrentOffset;
			set.MappedData = static_cast<uint8_t*>(m_MappedData) + m_CurrentOffset;

			m_CurrentOffset += layoutSize;

#ifdef KBR_DEBUG
			if (!debugName.empty())
			{
				m_AllocationDebugNames[set.BufferOffset] = debugName;

				Kerberos::Log::CoreTrace("Descriptor Allocator: Bound '{}' at offset {} (size {})", debugName, set.BufferOffset, layoutSize);
			}
#else
			(void)debugName;
#endif
		}
		else
		{
			const vk::DescriptorSetAllocateInfo allocInfo{
				.descriptorPool = *m_DescriptorPool,
				.descriptorSetCount = 1,
				.pSetLayouts = &(*layout)
			};

			// vk::raii::DescriptorSet frees itself in its destructor. Converting it to the raw
			// handle (as this used to do) keeps only the handle and destroys the RAII owner at the
			// end of the statement, which immediately frees the freshly allocated set back to the
			// pool and leaves ShaderResourceSet pointing at an invalid handle. Release ownership to
			// the pool instead: the set then stays valid until Reset() or the pool is destroyed.
			set.DescriptorSet = device.allocateDescriptorSets(allocInfo).front().release();
		}

		return set;
	}

	void DescriptorAllocator::Reset()
	{
		if (m_UseDescriptorBuffers)
		{
			m_CurrentOffset = 0;
		}
		else
		{
			m_DescriptorPool.reset();
		}
	}
}