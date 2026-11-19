#include "GrassSystem.hpp"

#include "VulkanContext.hpp"
#include "Renderer/DescriptorManager.hpp"
#include "Renderer/DescriptorWriter.hpp"
#include "Renderer/Shaders/ShaderCache.hpp"
#include "Renderer/Shaders/SlangCompiler.hpp"
#include "Profiling/Profilers.hpp"

#include <array>
#include <ranges>
#include <utility>
#include <vector>

import Kerberos;

namespace Kerberos
{
	GrassSystem::~GrassSystem()
	{
		Cleanup();
	}

	bool GrassSystem::IsSupportedByDevice()
	{
		const auto& context = VulkanContext::Get();

		return context.SupportsMeshShaders() && context.SupportsShaderObjects() && context.UseDescriptorBuffers();
	}

	void GrassSystem::Init(const Owner<DescriptorAllocator>& allocator)
	{
		KBR_TRACY_FUNCTION();

		m_DescriptorAllocator = allocator.get();

		if (!IsSupportedByDevice())
		{
			Log::CoreWarn("Grass rendering disabled: it requires mesh shaders, shader objects and descriptor buffers, "
			              "which this device does not provide");
			return;
		}

		m_Supported = true;

		InitDescriptorLayouts();
		InitShaderObjects();
		InitSampler();
	}

	void GrassSystem::BeginFrame(const Ref<Scene>& scene)
	{
		if (!m_Supported)
			return;

		m_BakeService.Update(scene);

		if (m_BakeService.GetRevision() != m_UploadedRevision)
			UploadBakedFields();
	}

	void GrassSystem::MarkFieldDirty(const UUID entity)
	{
		m_BakeService.MarkDirty(entity);
	}

	void GrassSystem::MarkAllDirty()
	{
		m_BakeService.MarkAllDirty();
	}

	void GrassSystem::RecordDraw(const vk::raii::CommandBuffer& cmd,
	                             uint32_t /*frameIndex*/,
	                             const GrassConstants& constants)
	{
		KBR_TRACY_FUNCTION();

		if (!m_Supported || m_Fields.empty())
			return;

		SetDefaultGraphicsState(cmd);

		constexpr std::array unusedStages = {
			vk::ShaderStageFlagBits::eVertex,
			vk::ShaderStageFlagBits::eGeometry
		};

		constexpr std::array<vk::ShaderEXT, 2> unusedShaders = { nullptr, nullptr };

		cmd.bindShadersEXT(unusedStages, unusedShaders);
		cmd.bindShadersEXT(
			{ vk::ShaderStageFlagBits::eTaskEXT, vk::ShaderStageFlagBits::eMeshEXT, vk::ShaderStageFlagBits::eFragment },
			{ m_TaskShader, m_MeshShader, m_FragShader });

		for (const FieldGPU& field : m_Fields)
		{
			GrassConstants fieldConstants = constants;
			fieldConstants.fieldOriginSize = glm::vec4(
				field.Footprint.Center.x,
				field.Footprint.Center.y,
				field.Footprint.Size.x,
				field.Footprint.Size.y);
			fieldConstants.fieldAxisX = glm::vec4(
				field.Footprint.AxisX.x,
				field.Footprint.AxisX.y,
				0.0f,
				0.0f);
			fieldConstants.fieldAxisZ = glm::vec4(
				field.Footprint.AxisZ.x,
				field.Footprint.AxisZ.y,
				0.0f,
				0.0f);
			fieldConstants.fieldParams = glm::vec4(
				field.MinHeight,
				field.MaxHeight,
				1.0f,
				constants.fieldParams.w);

			DescriptorManager::BindSets(
				cmd,
				vk::PipelineBindPoint::eGraphics,
				m_PipelineLayout,
				0,
				{ field.Set });

			cmd.pushConstants<GrassConstants>(
				*m_PipelineLayout,
				vk::ShaderStageFlagBits::eTaskEXT |
					vk::ShaderStageFlagBits::eMeshEXT |
					vk::ShaderStageFlagBits::eFragment,
				0,
				{ fieldConstants });

			cmd.drawMeshTasksEXT(field.ChunkCount, 1, 1);
		}
	}

	void GrassSystem::InitDescriptorLayouts()
	{
		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();

		const std::vector<vk::DescriptorSetLayoutBinding> bindings = {
			vk::DescriptorSetLayoutBinding{
				.binding = 0,
				.descriptorType = vk::DescriptorType::eStorageBuffer,
				.descriptorCount = 1,
				.stageFlags = vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT },
			vk::DescriptorSetLayoutBinding{
				.binding = 1,
				.descriptorType = vk::DescriptorType::eSampledImage,
				.descriptorCount = 1,
				.stageFlags = vk::ShaderStageFlagBits::eMeshEXT },
			vk::DescriptorSetLayoutBinding{
				.binding = 2,
				.descriptorType = vk::DescriptorType::eSampledImage,
				.descriptorCount = 1,
				.stageFlags = vk::ShaderStageFlagBits::eMeshEXT },
			vk::DescriptorSetLayoutBinding{
				.binding = 3,
				.descriptorType = vk::DescriptorType::eSampler,
				.descriptorCount = 1,
				.stageFlags = vk::ShaderStageFlagBits::eMeshEXT }
		};

		m_SetLayout = DescriptorManager::CreateDescriptorSetLayout(bindings);
		context.SetObjectDebugName(m_SetLayout, "Grass Descriptor Set Layout");

		m_PushConstantRange = vk::PushConstantRange{
			.stageFlags = vk::ShaderStageFlagBits::eTaskEXT |
				vk::ShaderStageFlagBits::eMeshEXT |
				vk::ShaderStageFlagBits::eFragment,
			.offset = 0,
			.size = sizeof(GrassConstants)
		};

		const vk::PipelineLayoutCreateInfo pipelineLayoutInfo{
			.flags = vk::PipelineLayoutCreateFlags{},
			.setLayoutCount = 1,
			.pSetLayouts = &*m_SetLayout,
			.pushConstantRangeCount = 1,
			.pPushConstantRanges = &m_PushConstantRange
		};
		m_PipelineLayout = vk::raii::PipelineLayout(device, pipelineLayoutInfo);
		context.SetObjectDebugName(m_PipelineLayout, "Grass Pipeline Layout");
	}

	void GrassSystem::InitShaderObjects()
	{
		KBR_TRACY_FUNCTION();

		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();

		// Shader objects need separate SPIR-V modules per stage, so cache each stage under its own key.
		const auto loadStage = [](const std::string_view cacheName, const ShaderEntryPoint entryPoint)
		{
			const std::filesystem::path cachedSpirvPath = ShaderCache::GetSpirvPath(cacheName);
			if (ShaderCache::IsFresh(cachedSpirvPath))
				return ShaderCache::ReadSpirv(cachedSpirvPath);

			const auto [Spirv, Dependencies, CompilerBuildTag] =
				SlangCompiler::CompileToSpirv("grass.slang", { entryPoint });
			if (!ShaderCache::WriteArtifacts(cachedSpirvPath, Spirv, Dependencies, CompilerBuildTag))
				Log::CoreWarn("Failed to write grass shader cache artifacts for '{}'", cacheName);
			return Spirv;
		};

		const auto taskSpv = loadStage("grass_task", ShaderEntryPoint::Task);
		const auto meshSpv = loadStage("grass_mesh", ShaderEntryPoint::Mesh);
		const auto fragSpv = loadStage("grass_fragment", ShaderEntryPoint::Fragment);

		const vk::DescriptorSetLayout setLayouts[] = { *m_SetLayout };

		const std::vector<vk::ShaderCreateInfoEXT> shaderInfos = {
			vk::ShaderCreateInfoEXT{
				.flags = vk::ShaderCreateFlagBitsEXT::eLinkStage,
				.stage = vk::ShaderStageFlagBits::eTaskEXT,
				.nextStage = vk::ShaderStageFlagBits::eMeshEXT,
				.codeType = vk::ShaderCodeTypeEXT::eSpirv,
				.codeSize = taskSpv.size() * sizeof(uint32_t),
				.pCode = taskSpv.data(),
				.pName = "taskMain",
				.setLayoutCount = 1,
				.pSetLayouts = setLayouts,
				.pushConstantRangeCount = 1,
				.pPushConstantRanges = &m_PushConstantRange },
			vk::ShaderCreateInfoEXT{
				.flags = vk::ShaderCreateFlagBitsEXT::eLinkStage,
				.stage = vk::ShaderStageFlagBits::eMeshEXT,
				.nextStage = vk::ShaderStageFlagBits::eFragment,
				.codeType = vk::ShaderCodeTypeEXT::eSpirv,
				.codeSize = meshSpv.size() * sizeof(uint32_t),
				.pCode = meshSpv.data(),
				.pName = "meshMain",
				.setLayoutCount = 1,
				.pSetLayouts = setLayouts,
				.pushConstantRangeCount = 1,
				.pPushConstantRanges = &m_PushConstantRange },
			vk::ShaderCreateInfoEXT{
				.flags = vk::ShaderCreateFlagBitsEXT::eLinkStage,
				.stage = vk::ShaderStageFlagBits::eFragment,
				.nextStage = {},
				.codeType = vk::ShaderCodeTypeEXT::eSpirv,
				.codeSize = fragSpv.size() * sizeof(uint32_t),
				.pCode = fragSpv.data(),
				.pName = "fragmentMain",
				.setLayoutCount = 1,
				.pSetLayouts = setLayouts,
				.pushConstantRangeCount = 1,
				.pPushConstantRanges = &m_PushConstantRange }
		};

		std::vector<vk::raii::ShaderEXT> shaders = device.createShadersEXT(shaderInfos);

		m_TaskShader = std::move(shaders[0]);
		context.SetObjectDebugName(m_TaskShader, "Grass Task Shader");

		m_MeshShader = std::move(shaders[1]);
		context.SetObjectDebugName(m_MeshShader, "Grass Mesh Shader");

		m_FragShader = std::move(shaders[2]);
		context.SetObjectDebugName(m_FragShader, "Grass Fragment Shader");
	}

	void GrassSystem::InitSampler()
	{
		auto& context = VulkanContext::Get();
		const auto& device = context.GetDevice();

        constexpr vk::SamplerCreateInfo samplerInfo{
			.magFilter = vk::Filter::eLinear,
			.minFilter = vk::Filter::eLinear,
			.mipmapMode = vk::SamplerMipmapMode::eLinear,
			.addressModeU = vk::SamplerAddressMode::eClampToEdge,
			.addressModeV = vk::SamplerAddressMode::eClampToEdge,
			.addressModeW = vk::SamplerAddressMode::eClampToEdge,
			.mipLodBias = 0.0f,
			.anisotropyEnable = vk::False,
			.maxAnisotropy = 1.0f,
			.compareEnable = vk::False,
			.compareOp = vk::CompareOp::eNever,
			.minLod = 0.0f,
			.maxLod = 0.0f,
			.borderColor = vk::BorderColor::eFloatOpaqueBlack,
			.unnormalizedCoordinates = vk::False
		};

		m_ClampSampler = vk::raii::Sampler(device, samplerInfo);
		context.SetObjectDebugName(m_ClampSampler, "Grass Clamp Sampler");
	}

	void GrassSystem::UploadBakedFields()
	{
		KBR_TRACY_FUNCTION();

		VulkanContext::Get().WaitIdle();
		ResetFields();

		const auto& bakedFields = m_BakeService.GetBakedFields();
		m_Fields.reserve(bakedFields.size());

		for (const auto& baked : bakedFields | std::views::values)
		{
			if (!baked.Success || !baked.Heightfield.IsValid() || baked.Chunks.empty())
				continue;

			FieldGPU field;
			field.Footprint = baked.Heightfield.Footprint;
			field.MinHeight = baked.Heightfield.MinHeight;
			field.MaxHeight = baked.Heightfield.MaxHeight;
			field.ChunkCount = static_cast<uint32_t>(baked.Chunks.size());

			const auto& heightfield = baked.Heightfield;
			const uint64_t heightfieldBytes =
				static_cast<uint64_t>(heightfield.Texels.size() * sizeof(glm::vec4));
			Buffer heightfieldBuffer(heightfieldBytes);
			std::memcpy(heightfieldBuffer.Data, heightfield.Texels.data(), heightfieldBytes);

			TextureSpecification heightSpec{};
			heightSpec.Width = heightfield.Width;
			heightSpec.Height = heightfield.Height;
			heightSpec.Format = ImageFormat::RGBA32F;
			heightSpec.GenerateMips = false;
			field.HeightNormal = Texture2D::FromBuffer(heightSpec, heightfieldBuffer);
			field.HeightNormal->SetDebugName("Grass Heightfield");

			Buffer densityBuffer(baked.DensityRGBA8.size());
			std::memcpy(densityBuffer.Data, baked.DensityRGBA8.data(), baked.DensityRGBA8.size());

			TextureSpecification densitySpec{};
			densitySpec.Width = heightfield.Width;
			densitySpec.Height = heightfield.Height;
			densitySpec.Format = ImageFormat::RGBA8;
			densitySpec.GenerateMips = false;
			field.Density = Texture2D::FromBuffer(densitySpec, densityBuffer);
			field.Density->SetDebugName("Grass Density");

			CreateBuffer(
				field.ChunkBuffer,
				static_cast<vk::DeviceSize>(baked.Chunks.size() * sizeof(GrassChunk)),
				vk::BufferUsageFlagBits::eStorageBuffer |
					vk::BufferUsageFlagBits::eShaderDeviceAddress,
				true,
				"Grass Baked Chunks");
			std::memcpy(
				field.ChunkBuffer.MappedData,
				baked.Chunks.data(),
				baked.Chunks.size() * sizeof(GrassChunk));

			field.Set = m_DescriptorAllocator->Allocate(m_SetLayout, "Grass Field");

			DescriptorWriter writer(m_SetLayout, field.Set);
			writer.WriteStorageBuffer(0, field.ChunkBuffer.Handle, field.ChunkBuffer.Size);
			writer.WriteSampledImage(1, *field.HeightNormal->GetImageView());
			writer.WriteSampledImage(2, *field.Density->GetImageView());
			writer.WriteSampler(3, *m_ClampSampler);
			writer.Flush();

			m_Fields.push_back(std::move(field));
		}

		m_UploadedRevision = m_BakeService.GetRevision();
	}

	void GrassSystem::ResetFields()
	{
		for (FieldGPU& field : m_Fields)
		{
			field.ChunkBuffer.Reset();
			field.HeightNormal.reset();
			field.Density.reset();
		}

		m_Fields.clear();
	}

	void GrassSystem::SetDefaultGraphicsState(const vk::raii::CommandBuffer& cmd)
	{
		cmd.setRasterizerDiscardEnable(false);
		cmd.setCullMode(vk::CullModeFlagBits::eNone);
		cmd.setFrontFace(vk::FrontFace::eCounterClockwise);
		cmd.setDepthBiasEnable(false);

		cmd.setRasterizationSamplesEXT(vk::SampleCountFlagBits::e1);

		vk::SampleMask sampleMask = 0xFFFFFFFF;
		cmd.setSampleMaskEXT(vk::SampleCountFlagBits::e1, { sampleMask });

		cmd.setAlphaToCoverageEnableEXT(false);
		cmd.setAlphaToOneEnableEXT(false);

		cmd.setDepthTestEnable(true);
		cmd.setDepthWriteEnable(true);
		cmd.setDepthCompareOp(vk::CompareOp::eLessOrEqual);
		cmd.setDepthBoundsTestEnable(false);
		cmd.setStencilTestEnable(false);
		cmd.setDepthClampEnableEXT(false);

		cmd.setPolygonModeEXT(vk::PolygonMode::eFill);

		cmd.setColorBlendEnableEXT(0, { false });
		cmd.setColorWriteMaskEXT(0, {
			vk::ColorComponentFlagBits::eR |
			vk::ColorComponentFlagBits::eG |
			vk::ColorComponentFlagBits::eB |
			vk::ColorComponentFlagBits::eA });
		cmd.setLogicOpEnableEXT(false);
	}

	void GrassSystem::Cleanup()
	{
		if (m_Supported)
			VulkanContext::Get().WaitIdle();

		ResetFields();
		m_BakeService.Reset();

		m_ClampSampler.clear();
	}
}
