#include "GraphicsPipeline.hpp"

#include "Vertex.hpp"
#include "VulkanContext.hpp"

#include "Profiling/Profilers.hpp"

import Kerberos;

namespace 
{
	vk::PrimitiveTopology GetVkPrimitiveTopology(const Kerberos::PrimitiveTopology topology)
	{
		using namespace Kerberos;

		if (topology == PrimitiveTopology::TriangleList)
			return vk::PrimitiveTopology::eTriangleList;
		if (topology == PrimitiveTopology::LineList)
			return vk::PrimitiveTopology::eLineList;

		KBRAssert(false, "Unknown primitive topology!");
		return vk::PrimitiveTopology::eTriangleList;
	}

	vk::CullModeFlags GetVkCullMode(const Kerberos::CullMode cullMode)
	{
		using namespace Kerberos;

		if (cullMode == CullMode::Back)
			return vk::CullModeFlagBits::eBack;
		if (cullMode == CullMode::Front)
			return vk::CullModeFlagBits::eFront;
		if (cullMode == CullMode::None)
			return vk::CullModeFlagBits::eNone;

		KBRAssert(false, "Unknown cull mode!");
		return vk::CullModeFlagBits::eNone;
	}

	vk::CompareOp GetVkCompareOp(const Kerberos::DepthTestFunc compareOp)
	{
		using namespace Kerberos;

		if (compareOp == DepthTestFunc::Never)
			return vk::CompareOp::eNever;
		if (compareOp == DepthTestFunc::Less)
			return vk::CompareOp::eLess;
		if (compareOp == DepthTestFunc::Equal)
			return vk::CompareOp::eEqual;
		if (compareOp == DepthTestFunc::LessOrEqual)
			return vk::CompareOp::eLessOrEqual;
		if (compareOp == DepthTestFunc::Greater)
			return vk::CompareOp::eGreater;
		if (compareOp == DepthTestFunc::NotEqual)
			return vk::CompareOp::eNotEqual;
		if (compareOp == DepthTestFunc::GreaterOrEqual)
			return vk::CompareOp::eGreaterOrEqual;
		if (compareOp == DepthTestFunc::Always)
			return vk::CompareOp::eAlways;

		KBRAssert(false, "Unknown depth test function!");
		return vk::CompareOp::eAlways;
	}

	constexpr vk::PipelineColorBlendAttachmentState noBlendAttachment{
		.blendEnable = vk::False,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	};

	constexpr vk::PipelineColorBlendAttachmentState additiveBlendAttachment{
		.blendEnable = vk::True,
		.srcColorBlendFactor = vk::BlendFactor::eOne,
		.dstColorBlendFactor = vk::BlendFactor::eOne,
		.colorBlendOp = vk::BlendOp::eAdd,
		.srcAlphaBlendFactor = vk::BlendFactor::eOne,
		.dstAlphaBlendFactor = vk::BlendFactor::eOne,
		.alphaBlendOp = vk::BlendOp::eAdd,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	};

	constexpr vk::PipelineColorBlendAttachmentState alphaBlendAttachment{
		.blendEnable = vk::True,
		.srcColorBlendFactor = vk::BlendFactor::eSrcAlpha,
		.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
		.colorBlendOp = vk::BlendOp::eAdd,
		.srcAlphaBlendFactor = vk::BlendFactor::eOne,
		.dstAlphaBlendFactor = vk::BlendFactor::eZero,
		.alphaBlendOp = vk::BlendOp::eAdd,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	};

	constexpr vk::PipelineColorBlendAttachmentState multiplicativeBlendAttachment{
		.blendEnable = vk::True,
		.srcColorBlendFactor = vk::BlendFactor::eZero,
		.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcColor,
		.colorBlendOp = vk::BlendOp::eAdd,
		.srcAlphaBlendFactor = vk::BlendFactor::eZero,
		.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
		.alphaBlendOp = vk::BlendOp::eAdd,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	};

	constexpr vk::PipelineColorBlendAttachmentState premultipliedAlphaBlendAttachment{
		.blendEnable = vk::True,
		.srcColorBlendFactor = vk::BlendFactor::eOne,
		.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
		.colorBlendOp = vk::BlendOp::eAdd,
		.srcAlphaBlendFactor = vk::BlendFactor::eOne,
		.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
		.alphaBlendOp = vk::BlendOp::eAdd,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA
	};

constexpr vk::PipelineColorBlendAttachmentState alphaBlendRGBAttachment{
		.blendEnable = vk::True,
		.srcColorBlendFactor = vk::BlendFactor::eSrcAlpha,
		.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
		.colorBlendOp = vk::BlendOp::eAdd,
		.srcAlphaBlendFactor = vk::BlendFactor::eZero,
		.dstAlphaBlendFactor = vk::BlendFactor::eOne,
		.alphaBlendOp = vk::BlendOp::eAdd,
		.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB
	};

	constexpr std::array blendModeToVkBlendState{ noBlendAttachment,
                                                  additiveBlendAttachment,
                                                  alphaBlendAttachment,
                                                  multiplicativeBlendAttachment,
                                                  premultipliedAlphaBlendAttachment,
                                                  alphaBlendRGBAttachment };

	constexpr const vk::PipelineColorBlendAttachmentState& GetVkBlendState(Kerberos::BlendMode mode)
    {
        return blendModeToVkBlendState[static_cast<size_t>(mode)];
    }


}

namespace Kerberos
{
	GraphicsPipeline::GraphicsPipeline(GraphicsPipelineSpecification spec) 
		: m_Specification(std::move(spec))
	{
		KBR_TRACY_FUNCTION();

		StoreSpecializationData();
		CreatePipeline(m_Specification);
	}

	void GraphicsPipeline::Bind(const vk::raii::CommandBuffer& cmd) const 
	{
		KBRAssert(m_Pipeline != nullptr, "Pipeline is null!");

		cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, m_Pipeline);
	}

	void GraphicsPipeline::Recompile(const bool force)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(m_Pipeline != nullptr, "Pipeline not created yet!");
		KBRAssert(m_Specification.Shader != nullptr, "Shader is null!");

		const auto result = m_Specification.Shader->Recompile();
		if (!result) 
		{
			Log::CoreError("Failed to recompile shader for graphics pipeline: {}", m_Specification.Name);
			return;
		}
		if (!*result && !force)
		{
			Log::CoreInfo("Shader for graphics pipeline '{}' is already up to date. No recompilation needed.", m_Specification.Name);
			return;
		}

		CreatePipeline(m_Specification);
	}

	void GraphicsPipeline::CreatePipeline(const GraphicsPipelineSpecification& spec)
	{
		KBRAssert(spec.BlendModes.size() == spec.ColorAttachmentFormats.size(), "Blend modes size must match color attachment formats size!");
		KBRAssert(spec.Shader != nullptr, "Shader is null!");
		KBRAssert(spec.PipelineLayout, "Pipeline layout is null!");

		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();

		vk::PipelineVertexInputStateCreateInfo vertexInputInfo{
			.vertexBindingDescriptionCount = 1,
			.pVertexBindingDescriptions = &spec.BindingDescription,
			.vertexAttributeDescriptionCount = static_cast<uint32_t>(spec.InputAttributeDescriptions.size()),
			.pVertexAttributeDescriptions = spec.InputAttributeDescriptions.data(),
		};

		vk::SampleCountFlagBits sampleCount = spec.SampleCount;
		if (const auto maxSampleCount = context.GetMaxMSAASamples(); sampleCount > maxSampleCount)
		{
			Log::CoreWarn("Pipeline created with more sample count than the maximum!");
			sampleCount = maxSampleCount;
		}

		const vk::PipelineMultisampleStateCreateInfo multisampling{
			.rasterizationSamples = sampleCount,
			.sampleShadingEnable = vk::False,
			.minSampleShading = 1.0f,
			.pSampleMask = nullptr,
			.alphaToCoverageEnable = vk::False,
			.alphaToOneEnable = vk::False
		};

		const vk::PipelineRasterizationStateCreateInfo rasterizer{
			.depthClampEnable = spec.EnableDepthClamp ? vk::True : vk::False,
			.rasterizerDiscardEnable = vk::False,
			.polygonMode = spec.PolygonModeFill ? vk::PolygonMode::eFill : vk::PolygonMode::eLine,
			.cullMode = GetVkCullMode(spec.CullMode),
			.frontFace = spec.FrontFace == FrontFace::CounterClockwise ? vk::FrontFace::eCounterClockwise : vk::FrontFace::eClockwise,
			.depthBiasEnable = spec.EnableDepthBias ? vk::True : vk::False,
			.lineWidth = 1.0f
		};

		const vk::PipelineDepthStencilStateCreateInfo opaqueDepthStencil{
			.depthTestEnable = spec.EnableDepthTest ? vk::True : vk::False,
			.depthWriteEnable = spec.EnableDepthWrite ? vk::True : vk::False,
			.depthCompareOp = GetVkCompareOp(spec.DepthTestFunc),
			.depthBoundsTestEnable = vk::False,
			.stencilTestEnable = vk::False,
			.minDepthBounds = 0.0f,
			.maxDepthBounds = 1.0f,
		};

		std::vector<vk::PipelineColorBlendAttachmentState> opaqueColorBlendAttachments(spec.ColorAttachmentFormats.size());
		for (size_t i = 0; i < spec.ColorAttachmentFormats.size(); i++)
		{
			const auto blendMode = spec.BlendModes[i];
			opaqueColorBlendAttachments[i] = GetVkBlendState(blendMode);
		}

		const vk::PipelineColorBlendStateCreateInfo colorBlending{
			.logicOpEnable = vk::False,
			.logicOp = vk::LogicOp::eCopy,
			.attachmentCount = static_cast<uint32_t>(opaqueColorBlendAttachments.size()),
			.pAttachments = opaqueColorBlendAttachments.data()
		};

		const vk::PipelineRenderingCreateInfo pipelineRenderingCreateInfo{
			.colorAttachmentCount = static_cast<uint32_t>(spec.ColorAttachmentFormats.size()),
			.pColorAttachmentFormats = spec.ColorAttachmentFormats.data(),
			.depthAttachmentFormat = spec.DepthAttachmentFormat.value_or(vk::Format::eUndefined)
		};

		const vk::PipelineDynamicStateCreateInfo dynamicStateInfo{
			.dynamicStateCount = static_cast<uint32_t>(spec.DynamicStates.size()),
			.pDynamicStates = spec.DynamicStates.data()
		};

		const vk::PipelineInputAssemblyStateCreateInfo inputAssembly{ .topology = GetVkPrimitiveTopology(spec.Topology) };

		constexpr vk::PipelineViewportStateCreateInfo viewportState{ .viewportCount = 1, .scissorCount = 1 };

		std::vector<vk::PipelineShaderStageCreateInfo> shaderStages = spec.Shader->GetPipelineShaderStageCreateInfo();

		for (const auto& [shaderStage, specInfo] : spec.SpecializationMapEntries)
		{
			int shaderStageIndex = -1;
			for (size_t i = 0; i < shaderStages.size(); i++)
			{
				if (shaderStages[i].stage == shaderStage)
				{
					shaderStageIndex = static_cast<int>(i);
					break;
				}
			}
			if (shaderStageIndex == -1)
			{
				Log::CoreError("Failed to find shader stage for specialization constant in pipeline: {}", spec.Name);
				return;
			}
			shaderStages[shaderStageIndex].pSpecializationInfo = &specInfo;
		}

		const bool usingDescriptorBuffers = spec.UsingDescriptorBuffers || VulkanContext::Get().UseDescriptorBuffers();
		const vk::PipelineCreateFlags flags = usingDescriptorBuffers ? vk::PipelineCreateFlagBits::eDescriptorBufferEXT : vk::PipelineCreateFlags();

		const vk::GraphicsPipelineCreateInfo pipelineCreateInfo{
			.pNext = &pipelineRenderingCreateInfo,
			.flags = flags,
			.stageCount = static_cast<uint32_t>(shaderStages.size()),
			.pStages = shaderStages.data(),
			.pVertexInputState = &vertexInputInfo,
			.pInputAssemblyState = &inputAssembly,
			.pViewportState = &viewportState,
			.pRasterizationState = &rasterizer,
			.pMultisampleState = &multisampling,
			.pDepthStencilState = &opaqueDepthStencil,
			.pColorBlendState = &colorBlending,
			.pDynamicState = &dynamicStateInfo,
			.layout = spec.PipelineLayout,
			.renderPass = nullptr
		};

		constexpr vk::PipelineCacheCreateInfo pipelineCacheCreateInfo{
			.flags = vk::PipelineCacheCreateFlags(),
			.initialDataSize = 0,
			.pInitialData = nullptr
		};
		m_PipelineCache = vk::raii::PipelineCache{ device, pipelineCacheCreateInfo };

		m_Pipeline = vk::raii::Pipeline{ device,m_PipelineCache, pipelineCreateInfo };

		context.SetObjectDebugName(m_Pipeline, spec.Name);
	}

	void GraphicsPipeline::StoreSpecializationData() 
	{
		for (auto& [stage, specInfo] : m_Specification.SpecializationMapEntries)
		{
			auto& ownedMapEntries = m_SpecializationMapEntriesStorage[stage];
			auto& ownedData = m_SpecializationDataStorage[stage];

			if (specInfo.mapEntryCount > 0)
			{
				KBRAssert(specInfo.pMapEntries != nullptr, "Specialization map entries pointer is null!");
				ownedMapEntries.assign(specInfo.pMapEntries, specInfo.pMapEntries + specInfo.mapEntryCount);
			}

			if (specInfo.dataSize > 0)
			{
				KBRAssert(specInfo.pData != nullptr, "Specialization data pointer is null!");
				ownedData.resize(specInfo.dataSize);
				std::memcpy(ownedData.data(), specInfo.pData, specInfo.dataSize);
			}

			specInfo.mapEntryCount = static_cast<uint32_t>(ownedMapEntries.size());
			specInfo.pMapEntries = ownedMapEntries.empty() ? nullptr : ownedMapEntries.data();
			specInfo.dataSize = ownedData.size();
			specInfo.pData = ownedData.empty() ? nullptr : ownedData.data();
		}
	}
}