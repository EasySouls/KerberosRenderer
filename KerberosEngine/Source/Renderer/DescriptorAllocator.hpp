#pragma once

#include "Vulkan.hpp"
#include "ShaderResourceSet.hpp"

#include <vma/vk_mem_alloc.h>


#include <string>
#include <string_view>
#include <utility>
#ifdef KBR_DEBUG
#include <map>
#endif

namespace Kerberos
{
	class DescriptorAllocator
	{
	public:
		explicit DescriptorAllocator(
			uint32_t maxSets,
			vk::DeviceSize bufferHeapSize = 1024 * 1024,
			vk::BufferUsageFlags descriptorBufferUsage =
				vk::BufferUsageFlagBits::eResourceDescriptorBufferEXT | vk::BufferUsageFlagBits::eSamplerDescriptorBufferEXT,
			vk::DescriptorPoolCreateFlags poolFlags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet);
		~DescriptorAllocator();

		ShaderResourceSet Allocate(const vk::raii::DescriptorSetLayout& layout, const std::string& debugName = "");

		void Reset();

		void SetDebugName(std::string debugName) { m_DebugName = std::move(debugName); }

		[[nodiscard]] bool UsesDescriptorBuffers() const noexcept { return m_UseDescriptorBuffers; }
		[[nodiscard]] vk::DeviceSize GetCapacityBytes() const noexcept { return m_BufferHeapSize; }
		[[nodiscard]] vk::DeviceSize GetUsedBytes() const noexcept { return m_CurrentOffset; }
		[[nodiscard]] vk::DeviceSize GetPeakBytes() const noexcept { return m_PeakOffset; }

	private:
		bool m_UseDescriptorBuffers = false;
		vk::BufferUsageFlags m_DescriptorBufferUsage = vk::BufferUsageFlagBits::eResourceDescriptorBufferEXT;

		vk::raii::DescriptorPool m_DescriptorPool = nullptr;

		std::string m_DebugName = "Descriptor Allocator";
		vk::Buffer m_Handle = nullptr;
		VmaAllocation m_Allocation = nullptr;
		vk::DeviceAddress m_DeviceAddress = 0;
		void* m_MappedData = nullptr;
		vk::DeviceSize m_OffsetAlignment = 0;
		vk::DeviceSize m_BufferHeapSize = 0;
		vk::DeviceSize m_CurrentOffset = 0;
		vk::DeviceSize m_PeakOffset = 0;
		bool m_NearCapacityWarned = false;

#ifdef KBR_DEBUG
		std::map<vk::DeviceSize, std::string> m_AllocationDebugNames;
#endif
	};
}