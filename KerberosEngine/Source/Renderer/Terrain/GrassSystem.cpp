#include "GrassSystem.hpp"

#include "VulkanContext.hpp"
#include "Renderer/DescriptorManager.hpp"
#include "Renderer/DescriptorWriter.hpp"
#include "Renderer/Shaders/ShaderCache.hpp"
#include "Renderer/Shaders/SlangCompiler.hpp"
#include "Profiling/Profilers.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Components/TerrainComponents.hpp"
#include "Scene/Components/PhysicsComponents.hpp"

#include <array>
#include <cstddef>
#include <ranges>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/geometric.hpp>

import Kerberos;

namespace Kerberos {

namespace
{
	// Auto-calculated interactor velocity is clamped so editor gizmo drags, scene loads,
	// and respawns cannot throw a teleport-sized impulse into the field.
	constexpr float kAutoVelocityMaxSpeed = 30.0f;
	constexpr float kAutoVelocityDeadZone = 0.05f;
}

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

    CreateInteractorsBuffers();
	InitDescriptorLayouts();
	InitShaderObjects();
	InitSampler();
}

void GrassSystem::BeginFrame(const Ref<Scene>& scene, const float deltaTime)
{
    KBR_TRACY_FUNCTION();

	if (!m_Supported)
		return;

	m_BakeService.Update(scene);

	if (m_BakeService.GetRevision() != m_UploadedRevision)
		UploadBakedFields();
    
    GatherInteractors(scene, deltaTime);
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
                             const uint32_t frameIndex,
                             const GrassSystemFrameData& frameData,
                             const float time,
                             const GrassFrameResources& frameResources)
{
	KBR_TRACY_FUNCTION();

	if (!m_Supported || m_Fields.empty())
		return;

	const uint32_t frameSlot = frameIndex % VulkanContext::MaxFramesInFlight;
    
    // Upload the interactors buffer for this frame
    {
        const size_t bufferSize = sizeof(GrassInteractorGPU) * m_Interactors.size();
	    KBRAssert(bufferSize <= m_InteractorsBuffers[frameSlot].Size, "Too many grass interactors: {} exceeds max of {}", m_Interactors.size(), MaxInteractors);
        
        if (bufferSize > 0)
            std::memcpy(m_InteractorsBuffers[frameSlot].MappedData, m_Interactors.data(), bufferSize);
    }

	SetDefaultGraphicsState(cmd);

	constexpr std::array unusedStages = {
		vk::ShaderStageFlagBits::eVertex,
		vk::ShaderStageFlagBits::eGeometry
	};

	constexpr std::array<vk::ShaderEXT, 2> unusedShaders = { nullptr, nullptr };

	cmd.bindShadersEXT(unusedStages, unusedShaders);

	const vk::ShaderEXT fragmentShader = m_DebugLODColoring
		? *m_DebugFragShader
		: *m_FragShader;

    constexpr std::array stages = {
		vk::ShaderStageFlagBits::eTaskEXT,
		vk::ShaderStageFlagBits::eMeshEXT,
		vk::ShaderStageFlagBits::eFragment
	};
	const std::array shaders = {
		*m_TaskShader,
		*m_MeshShader,
		fragmentShader
	};
	cmd.bindShadersEXT(stages, shaders);

	for (FieldGPU& field : m_Fields)
	{
	    // Copy the relevant frame data into the field's constants buffer.
	    // The first three members of GrassConstants are viewProjection, the
	    // six frustum planes, and the camera position.
	    std::memcpy(field.ConstantsBuffer.MappedData, &frameData, sizeof(GrassSystemFrameData));

	    auto* constantsBytes = static_cast<uint8_t*>(field.ConstantsBuffer.MappedData);
	    // Time lives in wind2.w, keep the authored gust/flutter/noise values intact.
	    *reinterpret_cast<float*>(constantsBytes + offsetof(GrassConstants, wind2) + 3 * sizeof(float)) = time;
	    //  Interactor coutn is written as the last element of tipColor
	    *reinterpret_cast<float*>(constantsBytes + offsetof(GrassConstants, tipColor) + 3 * sizeof(float)) = static_cast<float>(m_Interactors.size());

		// The scene/lighting/shadow descriptors point at per-frame renderer
		// resources, so the field's descriptor slot is refreshed every frame.
		WriteFieldDescriptors(field, frameSlot, frameResources);
	    
		DescriptorManager::BindSets(
			cmd,
			vk::PipelineBindPoint::eGraphics,
			m_PipelineLayout,
			0,
			{ field.Sets[frameSlot] });

		cmd.drawMeshTasksEXT(field.ChunkCount, 1, 1);
	}
}

void GrassSystem::CreateInteractorsBuffers()
{
    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; ++i)
    {
        constexpr size_t bufferSize = sizeof(GrassInteractorGPU) * MaxInteractors;
        constexpr vk::BufferUsageFlags bufferUsage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress;
        constexpr bool hostVisible = true;
        const std::string name = std::format("GrassSystem Interactors Buffer (Frame {})", i);
        
        m_InteractorsBuffers.emplace_back();
        CreateBuffer(m_InteractorsBuffers.back(), bufferSize, bufferUsage, hostVisible, name.c_str());
        std::memset(m_InteractorsBuffers.back().MappedData, 0, bufferSize);
    }
}

void GrassSystem::WriteFieldDescriptors(FieldGPU& field,
                                        const uint32_t frameSlot,
                                        const GrassFrameResources& frameResources) const
{
	DescriptorWriter writer(m_SetLayout, field.Sets[frameSlot]);

	writer.WriteStorageBuffer(0, field.ChunkBuffer.Handle, field.ChunkBuffer.Size);
	writer.WriteSampledImage(1, *field.HeightNormal->GetImageView());
	writer.WriteSampledImage(2, *field.Density->GetImageView());
	writer.WriteSampler(3, *m_ClampSampler);
	writer.WriteUniformBuffer(4, field.ConstantsBuffer.Handle, field.ConstantsBuffer.Size);

	writer.WriteUniformBuffer(5,
	                          frameResources.SceneUniformBuffer,
	                          frameResources.SceneUniformBufferSize,
	                          frameResources.SceneUniformBufferOffset);
	writer.WriteUniformBuffer(6,
	                          frameResources.LightingUniformBuffer,
	                          frameResources.LightingUniformBufferSize,
	                          frameResources.LightingUniformBufferOffset);
	writer.WriteCombinedImageSampler(7, frameResources.ShadowMap);
	writer.WriteCombinedImageSampler(8, frameResources.IrradianceMap);
	writer.WriteCombinedImageSampler(9, frameResources.PrefilteredEnvironment);
	writer.WriteCombinedImageSampler(10, frameResources.BrdfLut);
	writer.WriteCombinedImageSampler(11, frameResources.AmbientOcclusion);
	writer.WriteStorageBuffer(12,
	                          frameResources.LightsStorageBuffer,
	                          frameResources.LightsStorageBufferSize,
	                          frameResources.LightsStorageBufferOffset);
	writer.WriteCombinedImageSampler(13, frameResources.PointShadowMap);
    writer.WriteStorageBuffer(14,
                              m_InteractorsBuffers[frameSlot].Handle,
                              m_InteractorsBuffers[frameSlot].Size);

	writer.Flush();
}

void GrassSystem::InitDescriptorLayouts()
{
	auto& context = VulkanContext::Get();
	const auto& device = context.GetDevice();

	const std::vector<vk::DescriptorSetLayoutBinding> bindings = {
		vk::DescriptorSetLayoutBinding{ // Grass chunks
			.binding = 0,
			.descriptorType = vk::DescriptorType::eStorageBuffer,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT },
		vk::DescriptorSetLayoutBinding{ // Grass height/normal texture
			.binding = 1,
			.descriptorType = vk::DescriptorType::eSampledImage,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eMeshEXT },
		vk::DescriptorSetLayoutBinding{ // Grass density texture
			.binding = 2,
			.descriptorType = vk::DescriptorType::eSampledImage,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eMeshEXT },
		vk::DescriptorSetLayoutBinding{ // Grass sampler
			.binding = 3,
			.descriptorType = vk::DescriptorType::eSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eMeshEXT },
	    vk::DescriptorSetLayoutBinding{ // Grass constants
		    .binding = 4,
               .descriptorType = vk::DescriptorType::eUniformBuffer,
               .descriptorCount = 1,
               .stageFlags = vk::ShaderStageFlagBits::eTaskEXT | vk::ShaderStageFlagBits::eMeshEXT | vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Scene constants (cascade matrices, time, camera)
			.binding = 5,
			.descriptorType = vk::DescriptorType::eUniformBuffer,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eMeshEXT | vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Global lighting (sun)
			.binding = 6,
			.descriptorType = vk::DescriptorType::eUniformBuffer,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Cascaded shadow map
			.binding = 7,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Irradiance cubemap
			.binding = 8,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Prefiltered environment cubemap
			.binding = 9,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // BRDF LUT
			.binding = 10,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Ambient occlusion
			.binding = 11,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eMeshEXT | vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Local light storage buffer
			.binding = 12,
			.descriptorType = vk::DescriptorType::eStorageBuffer,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
		vk::DescriptorSetLayoutBinding{ // Point/omni shadow cubemap array
			.binding = 13,
			.descriptorType = vk::DescriptorType::eCombinedImageSampler,
			.descriptorCount = 1,
			.stageFlags = vk::ShaderStageFlagBits::eFragment },
	            vk::DescriptorSetLayoutBinding{ // Grass interactors
            .binding = 14,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eMeshEXT }
	};

	m_SetLayout = DescriptorManager::CreateDescriptorSetLayout(bindings);
	context.SetObjectDebugName(m_SetLayout, "Grass Descriptor Set Layout");

	const vk::PipelineLayoutCreateInfo pipelineLayoutInfo{
		.flags = vk::PipelineLayoutCreateFlags{},
		.setLayoutCount = 1,
		.pSetLayouts = &*m_SetLayout,
		.pushConstantRangeCount = 0,
		.pPushConstantRanges = nullptr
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
			.pSetLayouts = setLayouts },
		vk::ShaderCreateInfoEXT{
			.flags = vk::ShaderCreateFlagBitsEXT::eLinkStage,
			.stage = vk::ShaderStageFlagBits::eMeshEXT,
			.nextStage = vk::ShaderStageFlagBits::eFragment,
			.codeType = vk::ShaderCodeTypeEXT::eSpirv,
			.codeSize = meshSpv.size() * sizeof(uint32_t),
			.pCode = meshSpv.data(),
			.pName = "meshMain",
			.setLayoutCount = 1,
			.pSetLayouts = setLayouts },
		vk::ShaderCreateInfoEXT{
			.flags = vk::ShaderCreateFlagBitsEXT::eLinkStage,
			.stage = vk::ShaderStageFlagBits::eFragment,
			.nextStage = {},
			.codeType = vk::ShaderCodeTypeEXT::eSpirv,
			.codeSize = fragSpv.size() * sizeof(uint32_t),
			.pCode = fragSpv.data(),
			.pName = "fragmentMain",
			.setLayoutCount = 1,
			.pSetLayouts = setLayouts }
	};

	std::vector<vk::raii::ShaderEXT> shaders = device.createShadersEXT(shaderInfos);

	m_TaskShader = std::move(shaders[0]);
	context.SetObjectDebugName(m_TaskShader, "Grass Task Shader");

	m_MeshShader = std::move(shaders[1]);
	context.SetObjectDebugName(m_MeshShader, "Grass Mesh Shader");

	m_FragShader = std::move(shaders[2]);
	context.SetObjectDebugName(m_FragShader, "Grass Fragment Shader");

    constexpr uint32_t enableDebugLODColoring = 1;
	constexpr vk::SpecializationMapEntry debugMapEntry{
		.constantID = 0,
		.offset = 0,
		.size = sizeof(uint32_t)
	};
	const vk::SpecializationInfo debugSpecializationInfo{
		.mapEntryCount = 1,
		.pMapEntries = &debugMapEntry,
		.dataSize = sizeof(uint32_t),
		.pData = &enableDebugLODColoring
	};

	const std::vector<vk::ShaderCreateInfoEXT> debugShaderInfos = {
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
			.pSpecializationInfo = &debugSpecializationInfo }
	};

	std::vector<vk::raii::ShaderEXT> debugShaders = device.createShadersEXT(debugShaderInfos);
	m_DebugFragShader = std::move(debugShaders[0]);
	context.SetObjectDebugName(m_DebugFragShader, "Grass Fragment Shader (LOD Debug)");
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

	if (m_DescriptorAllocator)
		m_DescriptorAllocator->Reset();

	ResetFields();

	const auto& bakedFields = m_BakeService.GetBakeData();
	m_Fields.reserve(bakedFields.size());

	uint32_t totalChunks = 0;

	for (const auto& bakeData : bakedFields | std::views::values)
	{
	    const GrassBakedField& baked = bakeData.BakedField;
	    const GrassFieldRenderSettings& settings = bakeData.RenderSettings;
	    
		if (!baked.Success || !baked.Heightfield.IsValid() || baked.Chunks.empty())
			continue;

		FieldGPU field;
		field.Footprint = baked.Heightfield.Footprint;
		field.MinHeight = baked.Heightfield.MinHeight;
		field.MaxHeight = baked.Heightfield.MaxHeight;
		field.ChunkCount = static_cast<uint32_t>(baked.Chunks.size());
	    
	    GrassConstants constants{};
	    constants.blade = glm::vec4(
            settings.BladeHeight,
            settings.BladeWidth,
            settings.BladeCurvature,
            static_cast<float>(settings.BladeSegments));
        constants.wind = glm::vec4(
            settings.WindDirection.x,
            settings.WindDirection.y,
            settings.WindStrength,
            settings.WindSpeed);
	    constants.wind2 = glm::vec4(
            settings.GustStrength,
            settings.FlutterStrength,
            settings.NoiseScale,
            0.0f); // w is time, set each frame
	    constants.color = glm::vec4(
            settings.BaseColor.x,
            settings.BaseColor.y,
            settings.BaseColor.z,
            settings.ColorVariation);
	    constants.tipColor = glm::vec4(
            settings.TipColor.x,
            settings.TipColor.y,
            settings.TipColor.z,
            0.0f); // interactor count is set each frame
	    constants.lod = glm::vec4(
            settings.LOD0Distance,
            settings.LOD1Distance,
            settings.CullDistance,
            settings.DensityScale);

		const auto& heightfield = baked.Heightfield;
		const uint64_t heightfieldBytes = static_cast<uint64_t>(heightfield.Texels.size() * sizeof(glm::vec4));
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
	    
	    CreateBuffer(
               field.ConstantsBuffer,
               sizeof(GrassConstants),
               vk::BufferUsageFlagBits::eUniformBuffer |
                   vk::BufferUsageFlagBits::eShaderDeviceAddress,
               true,
               "Grass Field Constants");
	    
	    std::memcpy(field.ConstantsBuffer.MappedData, &constants, sizeof(GrassConstants));

		// One descriptor slot per frame in flight: the scene/lighting/shadow
		// descriptors point at that frame's renderer resources.
		for (ShaderResourceSet& set : field.Sets)
			set = m_DescriptorAllocator->Allocate(m_SetLayout, "Grass Field");

		m_Fields.push_back(std::move(field));
		totalChunks += m_Fields.back().ChunkCount;
	}

	Log::CoreInfo("Grass: uploaded {} field(s), {} chunk(s); descriptor buffer {}/{} bytes (peak {})",
	              m_Fields.size(),
	              totalChunks,
	              m_DescriptorAllocator->GetUsedBytes(),
	              m_DescriptorAllocator->GetCapacityBytes(),
	              m_DescriptorAllocator->GetPeakBytes());

	m_UploadedRevision = m_BakeService.GetRevision();
}

void GrassSystem::ResetFields()
{
	for (FieldGPU& field : m_Fields)
	{
		field.ChunkBuffer.Reset();
		field.ConstantsBuffer.Reset();
		field.HeightNormal.reset();
		field.Density.reset();
	}

	m_Fields.clear();
}

glm::vec3 GrassSystem::ResolveInteractorVelocity(const Ref<Scene>& scene,
                                                 const Entity& entity,
                                                 const GrassInteractorComponent& interactor,
                                                 const glm::vec3& position,
                                                 const float deltaTime) const
{
    KBR_TRACY_FUNCTION();
    
    if (interactor.UseRigidbodyForVelocityCalculation)
    {
        const UUID bodyEntityID = interactor.RigidbodyEntity.IsValid()
            ? interactor.RigidbodyEntity
            : entity.GetUUID();
        const Entity bodyEntity = scene->TryGetEntityByUUID(bodyEntityID);

        if (bodyEntity && bodyEntity.HasComponent<RigidBody3DComponent>())
        {
            const auto& body = bodyEntity.GetComponent<RigidBody3DComponent>();

            // Jolt only writes solver velocity back for dynamic bodies; static and kinematic
            // bodies keep whatever the component holds, so fall through to auto instead of
            // silently reporting zero.
            if (body.Type == RigidBody3DComponent::BodyType::Dynamic)
                return glm::vec3(body.Velocity.x, 0.0f, body.Velocity.z);
        }
    }

    if (interactor.AutoCalculateVelocity)
    {
        if (deltaTime <= 0.0f || scene->IsPaused())
            return glm::vec3(0.0f);

        const auto previous = m_PreviousInteractorPositions.find(entity.GetUUID());
        if (previous == m_PreviousInteractorPositions.end())
            return glm::vec3(0.0f);

        glm::vec3 velocity = (position - previous->second) / deltaTime;
        velocity.y = 0.0f;

        const float speed = glm::length(velocity);
        if (speed < kAutoVelocityDeadZone)
            return glm::vec3(0.0f);
        if (speed > kAutoVelocityMaxSpeed)
            velocity *= kAutoVelocityMaxSpeed / speed;

        return velocity;
    }

    return glm::vec3(interactor.Velocity.x, 0.0f, interactor.Velocity.z);
}

void GrassSystem::GatherInteractors(const Ref<Scene>& scene, const float deltaTime)
{
    m_Interactors.clear();

    if (!scene)
    {
        m_PreviousInteractorPositions.clear();
        m_VelocityHistoryScene = nullptr;
        return;
    }

    // UUIDs are only meaningful inside one scene, so drop the history when it changes.
    if (m_VelocityHistoryScene != scene.get())
    {
        m_PreviousInteractorPositions.clear();
        m_VelocityHistoryScene = scene.get();
    }

    // Rebuild the history each frame so destroyed/unregistered interactors are pruned.
    std::unordered_map<UUID, glm::vec3> nextPositions;
    nextPositions.reserve(m_PreviousInteractorPositions.size());

    const auto view = scene->GetRegistry().view<TransformComponent, GrassInteractorComponent>();
    for (const auto entityHandle : view)
    {
        const auto& interactor = view.get<GrassInteractorComponent>(entityHandle);
        const auto& transform = view.get<TransformComponent>(entityHandle);
        const Entity entity(entityHandle, scene.get());

        const glm::vec3 position = glm::vec3(transform.WorldTransform[3]);
        nextPositions[entity.GetUUID()] = position;

        if (!interactor.Enabled)
            continue;

        if (m_Interactors.size() >= MaxInteractors)
        {
            Log::CoreWarn("GrassSystem: maximum number of interactors ({}) reached, ignoring additional interactors", MaxInteractors);
            break;
        }

        GrassInteractorGPU gpuInteractor{};
        gpuInteractor.position = position;
        gpuInteractor.radius = interactor.Radius;
        gpuInteractor.velocity = ResolveInteractorVelocity(scene, entity, interactor, position, deltaTime);
        gpuInteractor.strength = interactor.Strength;
        gpuInteractor.height = interactor.Height;
        gpuInteractor.affectWhenStill = interactor.AffectWhenStill ? 1.0f : 0.0f;

        const auto previousPosition = m_PreviousInteractorPositions.find(entity.GetUUID());
        gpuInteractor.previousPosition = previousPosition != m_PreviousInteractorPositions.end()
            ? glm::vec4(previousPosition->second, 0.0f)
            : glm::vec4(position, 0.0f);

        m_Interactors.push_back(gpuInteractor);
    }

    m_PreviousInteractorPositions = std::move(nextPositions);
}

void GrassSystem::SetDefaultGraphicsState(const vk::raii::CommandBuffer& cmd)
{
	cmd.setRasterizerDiscardEnable(false);
	cmd.setCullMode(vk::CullModeFlagBits::eNone);
	cmd.setFrontFace(vk::FrontFace::eCounterClockwise);
	cmd.setDepthBiasEnable(false);

	cmd.setRasterizationSamplesEXT(vk::SampleCountFlagBits::e1);

	constexpr vk::SampleMask sampleMask = 0xFFFFFFFF;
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

	// Motion vector attachment (R16G16Sfloat).
	cmd.setColorBlendEnableEXT(1, { false });
	cmd.setColorWriteMaskEXT(1, {
		vk::ColorComponentFlagBits::eR |
		vk::ColorComponentFlagBits::eG });

	cmd.setLogicOpEnableEXT(false);
}

void GrassSystem::Cleanup()
{
	if (m_Supported)
		VulkanContext::Get().WaitIdle();

	if (m_DescriptorAllocator)
		m_DescriptorAllocator->Reset();

	ResetFields();
	m_BakeService.Reset();

	m_ClampSampler.clear();
    
    for (auto& interactorsBuffer : m_InteractorsBuffers)
        interactorsBuffer.Reset();
}

}
