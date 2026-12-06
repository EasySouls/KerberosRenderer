#include "DescriptorAllocator.hpp"

#include "VulkanContext.hpp"

#include "Profiling/Profilers.hpp"

#include <algorithm>
#include <format>
#include <stdexcept>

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
			m_BufferHeapSize = bufferHeapSize;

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
			{
				const std::string message = std::format(
					"Failed to create descriptor buffer '{}' ({} bytes)", m_DebugName, m_BufferHeapSize);
				Log::CoreError("{}", message);
				throw std::runtime_error(message);
			}

			m_Handle = vk::Buffer(buffer);
			if (vmaMapMemory(VulkanContext::Get().GetAllocator().get(), m_Allocation, &m_MappedData) != VK_SUCCESS)
			{
				const std::string message =
					std::format("Failed to map descriptor buffer '{}' ({} bytes)", m_DebugName, m_BufferHeapSize);
				Log::CoreError("{}", message);
				throw std::runtime_error(message);
			}

			const vk::BufferDeviceAddressInfo addressInfo{ .buffer = m_Handle };
			m_DeviceAddress = device.getBufferAddress(addressInfo);

			m_CurrentOffset = 0;
			m_PeakOffset = 0;

			const auto result = physicalDevice.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorBufferPropertiesEXT>();
			const auto descBufferProps = result.get<vk::PhysicalDeviceDescriptorBufferPropertiesEXT>();

            m_OffsetAlignment = std::max<vk::DeviceSize>(1, descBufferProps.descriptorBufferOffsetAlignment);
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

		const std::string setLabel = debugName.empty() ? std::string("<unnamed set>") : debugName;

		if (m_UseDescriptorBuffers)
		{
			const vk::DeviceSize layoutSize = layout.getSizeEXT();

			auto alignOffset = [](const vk::DeviceSize offset, const vk::DeviceSize alignment)
				{
					return (offset + alignment - 1) & ~(alignment - 1);
				};

			const vk::DeviceSize alignedOffset = alignOffset(m_CurrentOffset, m_OffsetAlignment);

			if (alignedOffset > m_BufferHeapSize || layoutSize > m_BufferHeapSize - alignedOffset)
			{
				const std::string message = std::format(
					"Descriptor buffer '{}' exhausted while allocating '{}': need {} bytes at offset {} "
					"(capacity {} bytes, used {} bytes)",
					m_DebugName,
					setLabel,
					layoutSize,
					alignedOffset,
					m_BufferHeapSize,
					m_CurrentOffset);
				Log::CoreError("{}", message);
				throw std::runtime_error(message);
			}

			m_CurrentOffset = alignedOffset + layoutSize;
			m_PeakOffset = std::max(m_PeakOffset, m_CurrentOffset);

			set.UsesDescriptorBuffer = true;
			set.DescriptorBufferUsage = m_DescriptorBufferUsage;
			set.BackingBuffer = m_Handle;
			set.BufferAddress = m_DeviceAddress;
			set.BufferOffset = alignedOffset;
			set.MappedData = static_cast<uint8_t*>(m_MappedData) + alignedOffset;

			if (!m_NearCapacityWarned && m_BufferHeapSize > 0 &&
			    static_cast<double>(m_CurrentOffset) / static_cast<double>(m_BufferHeapSize) >= 0.9)
			{
				m_NearCapacityWarned = true;
				Log::CoreWarn("Descriptor buffer '{}' is at {}% capacity ({}/{} bytes)",
				              m_DebugName,
				              static_cast<uint32_t>(100.0 * static_cast<double>(m_CurrentOffset) /
				                                    static_cast<double>(m_BufferHeapSize)),
				              m_CurrentOffset,
				              m_BufferHeapSize);
			}

#ifdef KBR_DEBUG
			if (!debugName.empty())
			{
				m_AllocationDebugNames[set.BufferOffset] = debugName;

				Kerberos::Log::CoreTrace("Descriptor Allocator: Bound '{}' at offset {} (size {})", debugName, set.BufferOffset, layoutSize);
			}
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
			try
			{
				set.DescriptorSet = device.allocateDescriptorSets(allocInfo).front().release();
			}
			catch (const vk::SystemError& error)
			{
				Log::CoreError("Failed to allocate descriptor set '{}' from '{}': {}",
				               setLabel,
				               m_DebugName,
				               error.what());
				throw;
			}
		}

		return set;
	}

	void DescriptorAllocator::Reset()
	{
		if (m_UseDescriptorBuffers)
		{
			m_CurrentOffset = 0;
			m_PeakOffset = 0;
			m_NearCapacityWarned = false;
#ifdef KBR_DEBUG
			m_AllocationDebugNames.clear();
#endif
		}
		else
		{
			m_DescriptorPool.reset();
		}
	}
}