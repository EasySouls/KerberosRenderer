#pragma once

#include "Vulkan.hpp"

namespace Kerberos
{
	struct ShaderResourceSet
	{
		// For traditional descriptor sets
		vk::DescriptorSet DescriptorSet = nullptr;

		// For descriptor buffers
		vk::Buffer BackingBuffer = nullptr;
		vk::DeviceAddress BufferAddress = 0;
		vk::DeviceSize BufferOffset = 0;
		void* MappedData = nullptr;

		// Selects which backend owns/describes this set.
		bool UsesDescriptorBuffer = false;

		// Usage flags the backing descriptor buffer was created with. Needed when
		// binding the buffer (resource vs. sampler descriptor buffers).
		vk::BufferUsageFlags DescriptorBufferUsage = vk::BufferUsageFlagBits::eResourceDescriptorBufferEXT;

		[[nodiscard]] explicit operator bool() const
		{
			return DescriptorSet != nullptr || MappedData != nullptr;
		}
	};
}
