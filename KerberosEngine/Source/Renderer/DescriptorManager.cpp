#include "kbrpch.hpp"
#include "DescriptorManager.hpp"

#include "VulkanContext.hpp"

#include <array>

import Kerberos;

namespace Kerberos
{
	namespace
	{
		constexpr size_t MaxBoundSets = 8;
	}

	void DescriptorManager::BindSets(
		const vk::raii::CommandBuffer& cmd,
		const vk::PipelineBindPoint bindPoint,
		const vk::raii::PipelineLayout& pipelineLayout,
		const uint32_t firstSet,
		const std::initializer_list<ShaderResourceSet> sets,
		const std::span<const uint32_t> dynamicOffsets)
	{
		BindSets(cmd, bindPoint, *pipelineLayout, firstSet, sets, dynamicOffsets);
	}

	void DescriptorManager::BindSets(
		const vk::raii::CommandBuffer& cmd,
		const vk::PipelineBindPoint bindPoint,
		const vk::PipelineLayout& pipelineLayout,
		const uint32_t firstSet,
		const std::initializer_list<ShaderResourceSet> sets,
		const std::span<const uint32_t> dynamicOffsets)
	{
		KBR_TRACY_FUNCTION();

		if (sets.size() == 0)
			return;

		const auto setCount = static_cast<uint32_t>(sets.size());
		KBRAssert(sets.size() <= MaxBoundSets, "Too many descriptor sets bound in one call");

		if (sets.begin()->UsesDescriptorBuffer)
		{
			KBRAssert(dynamicOffsets.empty(),
			          "Dynamic offsets are not supported with descriptor buffer sets");

			// Multiple sets often live in the same backing buffer. Bind each
			// unique buffer once and point the per-set offsets at it, so a draw
			// does not consume one descriptor-buffer binding per set.
			std::array<vk::DescriptorBufferBindingInfoEXT, MaxBoundSets> uniqueBindings;
			std::array<vk::DeviceAddress, MaxBoundSets> uniqueAddresses;
			std::array<vk::BufferUsageFlags, MaxBoundSets> uniqueUsages;
			std::array<uint32_t, MaxBoundSets> bufferIndices;
			std::array<vk::DeviceSize, MaxBoundSets> offsets;
			uint32_t uniqueCount = 0;

			uint32_t setIndex = 0;
			for (const ShaderResourceSet& set : sets)
			{
				uint32_t bufferIndex = uniqueCount;
				for (uint32_t i = 0; i < uniqueCount; ++i)
				{
					if (uniqueAddresses[i] == set.BufferAddress && uniqueUsages[i] == set.DescriptorBufferUsage)
					{
						bufferIndex = i;
						break;
					}
				}

				if (bufferIndex == uniqueCount)
				{
					uniqueBindings[bufferIndex] = { .address = set.BufferAddress, .usage = set.DescriptorBufferUsage };
					uniqueAddresses[bufferIndex] = set.BufferAddress;
					uniqueUsages[bufferIndex] = set.DescriptorBufferUsage;
					++uniqueCount;
				}

				bufferIndices[setIndex] = bufferIndex;
				offsets[setIndex] = set.BufferOffset;
				++setIndex;
			}

			cmd.bindDescriptorBuffersEXT({ uniqueCount, uniqueBindings.data() });
			cmd.setDescriptorBufferOffsetsEXT(
				bindPoint, pipelineLayout, firstSet, { setCount, bufferIndices.data() }, { setCount, offsets.data() });
		}
		else
		{
			std::array<vk::DescriptorSet, MaxBoundSets> rawSets;
			uint32_t i = 0;
			for (const ShaderResourceSet& set : sets)
			{
				rawSets[i] = set.DescriptorSet;
				++i;
			}

			if (dynamicOffsets.empty())
				cmd.bindDescriptorSets(bindPoint, pipelineLayout, firstSet, { setCount, rawSets.data() }, {});
			else
				cmd.bindDescriptorSets(bindPoint, pipelineLayout, firstSet, { setCount, rawSets.data() }, dynamicOffsets);
		}
	}

	vk::raii::DescriptorSetLayout DescriptorManager::CreateDescriptorSetLayout(
		const std::vector<vk::DescriptorSetLayoutBinding>& bindings,
		const bool allowDescriptorBuffers,
		const vk::DescriptorSetLayoutBindingFlagsCreateInfo* bindingFlags,
		const vk::DescriptorSetLayoutCreateFlags extraFlags)
	{
		KBR_TRACY_FUNCTION();

		auto& context = VulkanContext::Get();
		vk::DescriptorSetLayoutCreateFlags flags = extraFlags;

		if (allowDescriptorBuffers && context.UseDescriptorBuffers())
		{
			flags |= vk::DescriptorSetLayoutCreateFlagBits::eDescriptorBufferEXT;
		}

		const vk::DescriptorSetLayoutCreateInfo layoutInfo{
			.pNext = bindingFlags,
			.flags = flags,
			.bindingCount = static_cast<uint32_t>(bindings.size()),
			.pBindings = bindings.data()
		};

		return { context.GetDevice(), layoutInfo };
	}
}
