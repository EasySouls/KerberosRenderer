#pragma once

#include "Vulkan.hpp"
#include "Renderer/DescriptorAllocator.hpp"
#include "Renderer/VulkanBuffer.hpp"
#include "Renderer/Terrain/GrassFieldBakeService.hpp"
#include "Renderer/Textures/Texture2D.hpp"
#include "Core/Core.hpp"

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <cstdint>
#include <limits>
#include <vector>

namespace Kerberos {

class Scene;

/// Push-constant block shared by the task and mesh stages.
/// Keep this layout synchronized with grass.slang.
struct GrassConstants
{
    glm::mat4 viewProjMatrix;   // 64
    glm::vec4 fieldOriginSize;  // xz = world origin, zw = world size
    glm::vec4 fieldAxisX;       // xy = unit world XZ axis for local +X
    glm::vec4 fieldAxisZ;       // xy = unit world XZ axis for local +Z
    glm::vec4 fieldParams;      // x = min height, y = max height, z = density scale, w = time
};
static_assert(sizeof(GrassConstants) == 128, "GrassConstants must match the Slang push constant layout");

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
	void BeginFrame(const Ref<Scene>& scene);

	/// Marks one authored field for rebake on the next BeginFrame.
	void MarkFieldDirty(UUID entity);
	/// Marks every authored field for rebake on the next BeginFrame.
	void MarkAllDirty();

	void RecordDraw(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex, const GrassConstants& constants);

private:
	void InitDescriptorLayouts();
	void InitShaderObjects();
	void InitSampler();

	void UploadBakedFields();
	void ResetFields();

	static void SetDefaultGraphicsState(const vk::raii::CommandBuffer& cmd);

	void Cleanup();

private:
	struct FieldGPU
	{
		GrassFieldFootprint Footprint;
		float MinHeight = 0.0f;
		float MaxHeight = 0.0f;
		uint32_t ChunkCount = 0;

		VulkanBuffer ChunkBuffer{};
		Ref<Texture2D> HeightNormal = nullptr;
		Ref<Texture2D> Density = nullptr;
		ShaderResourceSet Set{};
	};

	DescriptorAllocator* m_DescriptorAllocator = nullptr;

	bool m_Supported = false;

	vk::raii::DescriptorSetLayout m_SetLayout = nullptr;
	vk::raii::PipelineLayout m_PipelineLayout = nullptr;
	vk::raii::Sampler m_ClampSampler = nullptr;

	vk::raii::ShaderEXT m_TaskShader = nullptr;
	vk::raii::ShaderEXT m_MeshShader = nullptr;
	vk::raii::ShaderEXT m_FragShader = nullptr;

	vk::PushConstantRange m_PushConstantRange{};

	GrassFieldBakeService m_BakeService;
	std::vector<FieldGPU> m_Fields;
	uint64_t m_UploadedRevision = std::numeric_limits<uint64_t>::max();
};

}
