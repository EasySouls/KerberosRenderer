#pragma once

#include "Vulkan.hpp"
#include "ShaderResourceSet.hpp"

#include <initializer_list>
#include <span>
#include <vector>

namespace Kerberos
{
	class DescriptorManager
	{
	public:
	    /**
		 * Binds the resource sets starting at firstSet.
		 * Each set carries thebackend it was created with, so traditional sets and descriptor
		 * buffer sets can be bound on the same command buffer (a bind call
		 * itself must use one backend).
		 * @param dynamicOffsets only apply to the traditional backend and are forwarded in set order.
		 */
		static void BindSets(const vk::raii::CommandBuffer& cmd, vk::PipelineBindPoint bindPoint,
		                     const vk::raii::PipelineLayout& pipelineLayout, uint32_t firstSet,
		                     std::initializer_list<ShaderResourceSet> sets,
		                     std::span<const uint32_t> dynamicOffsets = {});
		static void BindSets(const vk::raii::CommandBuffer& cmd, vk::PipelineBindPoint bindPoint,
		                     const vk::PipelineLayout& pipelineLayout, uint32_t firstSWet,
		                     std::initializer_list<ShaderResourceSet> sets,
		                     std::span<const uint32_t> dynamicOffsets = {});


	    /**
		 * Creates a descriptor set layout.
		 * @param bindings The bindings for the descriptor set.
		 * @param allowDescriptorBuffers Whether to allow descriptor buffers.
		 * @param bindingFlags Additional binding flags.
		 * @param extraFlags Extra creation flags.
		 * @return The created descriptor set layout.
		 */
		static vk::raii::DescriptorSetLayout CreateDescriptorSetLayout(
			const std::vector<vk::DescriptorSetLayoutBinding>& bindings,
			bool allowDescriptorBuffers = true,
			const vk::DescriptorSetLayoutBindingFlagsCreateInfo* bindingFlags = nullptr,
			vk::DescriptorSetLayoutCreateFlags extraFlags = {});
	};
}
