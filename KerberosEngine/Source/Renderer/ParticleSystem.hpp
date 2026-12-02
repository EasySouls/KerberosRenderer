#pragma once

#include "Buffer.hpp"
#include "ComputePipeline.hpp"
#include "Core/Core.hpp"
#include "DescriptorAllocator.hpp"
#include "GraphicsPipeline.hpp"
#include "Textures/Texture2D.hpp"
#include "Vulkan.hpp"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <vector>
#include <vma/vk_mem_alloc.h>

namespace Kerberos {

class Scene;
struct ParticleEmitterComponent;

struct alignas(16) ParticleFrameData
{
    glm::mat4 ViewProj{ 0.0f };
    glm::vec3 CameraUp{ 0.0f, 1.0f, 0.0f };
    float DeltaTime{ 0.0f };
    glm::vec3 CameraRight{ 1.0f, 0.0f, 0.0f };
    float Time{ 0.0f };
    glm::vec3 CameraPosition{ 0.0f, 0.0f, 0.0f };
    float NearPlane{ 0.1f };
    glm::vec2 ViewportSize{ 800.0f, 600.0f };
    float FarPlane{ 1000.0f };
    float ExposureScale{ 1.0f };
};

static_assert(sizeof(ParticleFrameData) == 128);
static_assert(offsetof(ParticleFrameData, ViewProj) == 0);
static_assert(offsetof(ParticleFrameData, CameraUp) == 64);
static_assert(offsetof(ParticleFrameData, DeltaTime) == 76);
static_assert(offsetof(ParticleFrameData, CameraRight) == 80);
static_assert(offsetof(ParticleFrameData, Time) == 92);
static_assert(offsetof(ParticleFrameData, CameraPosition) == 96);
static_assert(offsetof(ParticleFrameData, NearPlane) == 108);
static_assert(offsetof(ParticleFrameData, ViewportSize) == 112);
static_assert(offsetof(ParticleFrameData, FarPlane) == 120);
static_assert(offsetof(ParticleFrameData, ExposureScale) == 124);

/// CPU-side spawn request. Must stay binary compatible with `SpawnRequest` in
/// `particles.slang` and the emit shader.
struct alignas(16) SpawnRequest
{
    glm::vec3 emitterPosition; // offset 0
    uint32_t spawnCount;       // offset 12

    float minLife;         // offset 16
    float maxLife;         // offset 20
    uint32_t TextureIndex; // offset 24
    float FrameAspect;     // offset 28

    glm::vec3 minVelocity; // offset 32
    float _pad1;           // offset 44

    glm::vec3 maxVelocity; // offset 48
    float _pad2;           // offset 60

    glm::vec3 minAcceleration; // offset 64
    float _pad3;               // offset 76

    glm::vec3 maxAcceleration; // offset 80
    float _pad4;               // offset 92

    glm::vec4 startColor; // offset 96
    glm::vec4 endColor;   // offset 112

    float startSize;     // offset 128
    float endSize;       // offset 132
    glm::vec2 subUVGrid; // offset 136

    static SpawnRequest CreateFromEmitter(const ParticleEmitterComponent& emitter,
                                          const glm::vec3& emitterPosition,
                                          uint32_t spawnCount,
                                          float frameAspect,
                                          uint32_t textureIndex);
};

/// Main-thread particle extraction handed to the render thread. 
struct ParticleUpdateSnapshot
{
    std::vector<SpawnRequest> Requests;
    Ref<Texture2D> Texture = nullptr;
};

class ParticleSystem
{
public:
    ParticleSystem();
    ~ParticleSystem();

    void Initialize(vk::Format colorFormat,
                    vk::Format depthFormat,
                    vk::Format reactiveFormat,
                    vk::ImageView sceneDepthImageView,
                    const Owner<DescriptorAllocator>& allocator);

    /// Main thread: scans emitters, advances spawn accumulators, resolves the
    /// particle texture, and returns the request batch for this frame.
    ParticleUpdateSnapshot GatherSpawnRequests(const Ref<Scene>& scene, float dt);

    /// Render thread: uploads the snapshot and records the particle compute and
    /// draw passes. Never touches Scene or AssetManager.
    void Update(const ParticleUpdateSnapshot& snapshot,
                const vk::raii::CommandBuffer& cmd,
                uint32_t frameIndex,
                const ParticleFrameData& frameData,
                DescriptorAllocator& frameAllocator);

    void RecordDraw(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex) const;

    void OnResize(uint32_t width, uint32_t height, vk::ImageView depthImageView);

    void RecompileShaders() const;

private:
    void SetupDescriptors();
    void SetupPipelines(vk::Format colorFormat, vk::Format depthFormat, vk::Format reactiveFormat);

    void AllocateParticleFrameBuffers();
    void AllocateIndirectDrawBuffers();
    void AllocateDescriptorBuffers();

    void CreateDefaultParticleTexture();

private:
    static constexpr size_t MaxParticles = 1'000'000;

    DescriptorAllocator* m_DescriptorAllocator = nullptr;

    StorageBuffer m_ParticlePoolBuffer;
    StorageBuffer m_DeadListBuffer;
    std::vector<StorageBuffer> m_ActiveListBuffers;
    StorageBuffer m_CountersBuffer;

    struct VulkanBuffer
    {
        vk::Buffer Handle;
        VmaAllocation allocation;
        void* MappedData = nullptr;
        vk::DeviceAddress DeviceAddress = 0;
    };
    std::vector<VulkanBuffer> m_ParticleFrameBuffers;
    std::vector<VulkanBuffer> m_IndirectDrawBuffers;
    std::vector<StorageBuffer> m_SpawnRequestBuffers;

    ShaderResourceSet m_ParticleSet;
    std::vector<ShaderResourceSet> m_SpawnSets;
    ShaderResourceSet m_TextureSet;

    vk::raii::DescriptorSetLayout m_ParticleBuffersLayout = nullptr;
    vk::raii::DescriptorSetLayout m_SpawnRequestsLayout = nullptr;
    vk::raii::DescriptorSetLayout m_TextureLayout = nullptr;

    vk::raii::PipelineLayout m_ComputePipelineLayout = nullptr;
    vk::raii::PipelineLayout m_GraphicsPipelineLayout = nullptr;

    vk::raii::Sampler m_ParticleSampler = nullptr;
    vk::raii::Sampler m_PointSampler = nullptr;
    vk::ImageView m_SceneDepthImageView = nullptr;

    Ref<Texture2D> m_DefaultParticleTexture = nullptr;

    Ref<ComputePipeline> m_SpawnPipeline;
    Ref<ComputePipeline> m_PrepareSimulatePipeline;
    Ref<ComputePipeline> m_UpdatePipeline;
    Ref<ComputePipeline> m_FinalizeSimulatePipeline;
    Ref<GraphicsPipeline> m_RenderPipeline;
};

} // namespace Kerberos