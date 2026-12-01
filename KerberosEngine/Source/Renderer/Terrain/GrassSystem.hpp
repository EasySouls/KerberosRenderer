#pragma once

#include "Vulkan.hpp"
#include "VulkanContext.hpp"
#include "Renderer/DescriptorAllocator.hpp"
#include "Renderer/VulkanBuffer.hpp"
#include "Renderer/Terrain/GrassFieldBakeService.hpp"
#include "Renderer/Textures/Texture2D.hpp"
#include "Core/Core.hpp"

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <array>
#include <cstddef>
#include <limits>
#include <unordered_map>
#include <vector>

namespace Kerberos {

class Scene;
class Entity;
struct GrassInteractorComponent;

/// Per-field constant buffer shared by the task, mesh, and fragment stages.
/// Keep this layout synchronized with grass.slang.
struct GrassConstants
{
    glm::mat4 viewProjMatrix;
    glm::vec4 frustumPlanes[6];
    glm::vec4 cameraPos;
    glm::vec4 fieldOriginSize;  // xz = world origin, zw = world size
    glm::vec4 fieldAxisX;       // xy = unit world XZ axis for local +X
    glm::vec4 fieldAxisZ;       // xy = unit world XZ axis for local +Z
    glm::vec4 blade;            // x = height, y = width, z = curvature, w = segments
    glm::vec4 wind;             // x = dir.x, y = dir.y, z = strength, w = speed
    glm::vec4 wind2;            // x = gust strength, y = flutter strength, z = noise scale, w = time
    glm::vec4 color;            // xyz = base color, w = variation
    glm::vec4 tipColor;         // xyz = tip color, w = interactorCount
    glm::vec4 lod;              // x = lod0 distance, y = lod1 distance, z = cull distance, w = density scale
};
static_assert(sizeof(GrassConstants) == 320, "GrassConstants must match the Slang push constant layout");
static_assert(offsetof(GrassConstants, viewProjMatrix) == 0);
static_assert(offsetof(GrassConstants, frustumPlanes) == 64);
static_assert(offsetof(GrassConstants, cameraPos) == 160);
static_assert(offsetof(GrassConstants, fieldOriginSize) == 176);
static_assert(offsetof(GrassConstants, fieldAxisX) == 192);
static_assert(offsetof(GrassConstants, fieldAxisZ) == 208);
static_assert(offsetof(GrassConstants, blade) == 224);
static_assert(offsetof(GrassConstants, wind) == 240);
static_assert(offsetof(GrassConstants, wind2) == 256);
static_assert(offsetof(GrassConstants, color) == 272);
static_assert(offsetof(GrassConstants, tipColor) == 288);
static_assert(offsetof(GrassConstants, lod) == 304);

struct GrassSystemFrameData
{
    glm::mat4 viewProjMatrix;
    glm::vec4 frustumPlanes[6];
    glm::vec4 cameraPos;
};

/// Per-frame scene resources the grass shaders consume for lighting and shadows.
struct GrassFrameResources
{
    vk::Buffer SceneUniformBuffer = nullptr;
    vk::DeviceSize SceneUniformBufferOffset = 0;
    vk::DeviceSize SceneUniformBufferSize = 0;
    vk::Buffer LightingUniformBuffer = nullptr;
    vk::DeviceSize LightingUniformBufferOffset = 0;
    vk::DeviceSize LightingUniformBufferSize = 0;
    vk::Buffer LightsStorageBuffer = nullptr;
    vk::DeviceSize LightsStorageBufferOffset = 0;
    vk::DeviceSize LightsStorageBufferSize = 0;

    vk::DescriptorImageInfo ShadowMap{};
    vk::DescriptorImageInfo IrradianceMap{};
    vk::DescriptorImageInfo PrefilteredEnvironment{};
    vk::DescriptorImageInfo BrdfLut{};
    vk::DescriptorImageInfo AmbientOcclusion{};
    vk::DescriptorImageInfo PointShadowMap{};
};

struct GrassInteractorGPU 
{
    glm::vec3 position;        // World-space feet/capsule center
    float     radius;          // Influence radius in meters (e.g., 0.8f - 1.5f)
    glm::vec3 velocity;        // World-space XZ velocity (for directional push)
    float     strength;        // 1.0f = normal walk, 2.0f = sprint/dash/roll
    float     height;          // Capsule height, used to reject interactors above/below the grass
    float     affectWhenStill; // 1 when a stationary interactor should still bend grass
    float     padding0 = 0.0f;
    float     padding1 = 0.0f;
    glm::vec4 previousPosition{ 0.0f }; // xyz = previous world position, w unused
};

static_assert(sizeof(GrassInteractorGPU) == 64, "GrassInteractorGPU must match GrassInteractor in grass.slang");
static_assert(offsetof(GrassInteractorGPU, position) == 0);
static_assert(offsetof(GrassInteractorGPU, radius) == 12);
static_assert(offsetof(GrassInteractorGPU, velocity) == 16);
static_assert(offsetof(GrassInteractorGPU, strength) == 28);
static_assert(offsetof(GrassInteractorGPU, height) == 32);
static_assert(offsetof(GrassInteractorGPU, affectWhenStill) == 36);
static_assert(offsetof(GrassInteractorGPU, previousPosition) == 48);

class GrassSystem
{
public:
	~GrassSystem();

	// Grass rendering needs mesh shaders, shader objects and descriptor buffers. When the device does not
	// provide them, Init() logs and leaves the system uninitialised instead of creating invalid Vulkan
	// objects, and RecordDraw() becomes a no-op.
	static bool IsSupportedByDevice();
	bool IsSupported() const { return m_Supported; }

	void Init(const Owner<DescriptorAllocator>& allocator);

	/// Bakes dirty grass fields and uploads changed baked fields.
	/// Must run on the render thread before the render graph is rebuilt.
	/// deltaTime is the scene frame delta and drives auto-calculated interactor velocity.
	void BeginFrame(const Ref<Scene>& scene, float deltaTime);

	/// Marks one authored field for rebake on the next BeginFrame.
	void MarkFieldDirty(UUID entity);
	/// Marks every authored field for rebake on the next BeginFrame.
	void MarkAllDirty();

	void RecordDraw(const vk::raii::CommandBuffer& cmd,
	                uint32_t frameIndex,
	                const GrassSystemFrameData& frameData,
	                float time,
	                const GrassFrameResources& frameResources);

	/// Selects the fragment shader object with enableDebugLODColoring specialized to 1.
	void SetDebugLODColoring(const bool enabled) { m_DebugLODColoring = enabled; }

private:
    void CreateInteractorsBuffers();
	void InitDescriptorLayouts();
	void InitShaderObjects();
	void InitSampler();

	void UploadBakedFields();
	void ResetFields();
    void GatherInteractors(const Ref<Scene>& scene, float deltaTime);
    glm::vec3 ResolveInteractorVelocity(const Ref<Scene>& scene,
                                        const Entity& entity,
                                        const GrassInteractorComponent& interactor,
                                        const glm::vec3& position,
                                        float deltaTime) const;
    
	static void SetDefaultGraphicsState(const vk::raii::CommandBuffer& cmd);

	void Cleanup();

	struct FieldGPU
	{
		GrassFieldFootprint Footprint;
		float MinHeight = 0.0f;
		float MaxHeight = 0.0f;
		uint32_t ChunkCount = 0;

		VulkanBuffer ChunkBuffer{};
	    VulkanBuffer ConstantsBuffer{};
		Ref<Texture2D> HeightNormal = nullptr;
		Ref<Texture2D> Density = nullptr;
		std::array<ShaderResourceSet, VulkanContext::MaxFramesInFlight> Sets{};
	};

	void WriteFieldDescriptors(FieldGPU& field,
	                           uint32_t frameSlot,
	                           const GrassFrameResources& frameResources) const;
    
private:
	DescriptorAllocator* m_DescriptorAllocator = nullptr;

	bool m_Supported = false;

	vk::raii::DescriptorSetLayout m_SetLayout = nullptr;
	vk::raii::PipelineLayout m_PipelineLayout = nullptr;
	vk::raii::Sampler m_ClampSampler = nullptr;

	vk::raii::ShaderEXT m_TaskShader = nullptr;
	vk::raii::ShaderEXT m_MeshShader = nullptr;
	vk::raii::ShaderEXT m_FragShader = nullptr;
	vk::raii::ShaderEXT m_DebugFragShader = nullptr;
	bool m_DebugLODColoring = false;
    
    static constexpr uint32_t MaxInteractors = 16;

	GrassFieldBakeService m_BakeService;
	std::vector<FieldGPU> m_Fields;
    
    std::vector<VulkanBuffer> m_InteractorsBuffers;
    std::vector<GrassInteractorGPU> m_Interactors;
    /// Last frame's world position per interactor entity, used for auto velocity.
    std::unordered_map<UUID, glm::vec3> m_PreviousInteractorPositions;
    const Scene* m_VelocityHistoryScene = nullptr;
    
	uint64_t m_UploadedRevision = std::numeric_limits<uint64_t>::max();
};

}
