#pragma once

#include "DescriptorAllocator.hpp"
#include "Scene/Camera/EditorCamera.hpp"
#include "Scene/Camera/SceneCamera.hpp"
#include "Scene/Scene.hpp"
#include "Upscaling/UpscalerTypes.hpp"
#include "Vulkan.hpp"

#include <functional>
#include <optional>
#include <set>
#include <string_view>
#include <vector>
#include <memory_resource>

namespace Kerberos {
struct GPULight;
struct LineVertex;

struct DepthBias
{
    float ConstantFactor = 1.25f;
    float SlopeFactor = 1.75f;
    float Clamp = 0.0f;
};

struct RendererSettings
{
};

struct GPUTimings
{
    float FrameMilliseconds = 0.0f;
    float DepthPrePassMilliseconds = 0.0f;
    float ShadowPassMilliseconds = 0.0f;
    float OmniShadowPassMilliseconds = 0.0f;
    float LightCullingPassMilliseconds = 0.0f;
    float OpaquePassMilliseconds = 0.0f;
    float GrassPassMilliseconds = 0.0f;
    float ParticlesDrawMilliseconds = 0.0f;
    float ParticlesSimulateMilliseconds = 0.0f;
    float TransparentPassMilliseconds = 0.0f;
    float TransparencyResolvePassMilliseconds = 0.0f;
    float BloomPassMilliseconds = 0.0f;
    float AmbientOcclusionPassMilliseconds = 0.0f;
    float TonemappingPassMilliseconds = 0.0f;
    float AntialiasingPassMilliseconds = 0.0f;
    float UpscalingPassMilliseconds = 0.0f;
    float GameUIPassMilliseconds = 0.0f;
    bool IsValid = false;
};

struct RenderStatistics
{
    uint32_t RenderObjectCount = 0;
    uint32_t UniqueMaterialCount = 0;
    uint32_t VertexCount = 0;
    uint32_t IndexCount = 0;
    uint32_t FaceCount = 0;
    uint32_t ColliderLineVertexCount = 0;
    uint32_t PointShadowCandidateCount = 0;
    uint32_t PointShadowCasterCount = 0;
    bool IsValid = false;
};

struct PipelineStatistics
{
    uint64_t InputAssemblyVertices = 0;
    uint64_t InputAssemblyPrimitives = 0;
    uint64_t VertexShaderInvocations = 0;
    uint64_t GeometryShaderInvocations = 0;
    uint64_t GeometryShaderPrimitives = 0;
    uint64_t ClippingInvocations = 0;
    uint64_t ClippingPrimitives = 0;
    uint64_t FragmentShaderInvocations = 0;
    uint64_t TaskShaderInvocations = 0;
    uint64_t MeshShaderInvocations = 0;
    uint64_t TessellationControlShaderPatches = 0;
    uint64_t TessellationEvaluationShaderInvocations = 0;
};

struct SkinnedDraw
{
    vk::Buffer VertexBuffer;
    vk::DeviceSize VertexOffset;
    uint32_t VertexCount;
    vk::Buffer IndexBuffer;
    vk::DeviceSize IndexOffset;
    uint32_t IndexCount;
    uint64_t SkinVersion;
};

struct RenderObject
{
    glm::mat4 Transform{};
    Ref<Mesh> Mesh = nullptr;
    Ref<Material> Material{};
    uint32_t EntityID = 0;
    AABB WorldAABB{};
    uint32_t UBOIndex = 0;
    std::optional<SkinnedDraw> Skinned{};
    bool CastShadows = true;
    std::string_view DebugName{};
};

struct GTAOConstants
{
    glm::mat4 projectionMatrix{ 0.0f };
    glm::mat4 invProjectionMatrix{ 0.0f };
    glm::vec2 viewportSize{ 0.0f };
    float radius = 1.0f;         // World space radius of AO
    float falloff = 1.0f;        // Distance falloff
    float sampleCount = 8.0f;    // Steps per direction (usually 4-8)
    float directionCount = 4.0f; // Number of directions (usually 2-4)
    float temporalIndex = 1.0f;  // For jittering over time
};

enum class AntiAliasingMode : std::uint8_t
{
    None = 0,
    FXAA = 1,
    SMAA = 2,
    TAA = 3
};

enum class TonemappingOperator : std::uint8_t
{
    Uncharted = 0,
    Reinhard = 1,
    ACES = 2,
    ACESFitted = 3
};

enum class BloomMode : std::uint8_t
{
    Legacy = 0,
    BrightPassPrefilter = 1
};


class Renderer
{
public:
    static void Init();
    static void Shutdown();

    using DeferredAction = std::move_only_function<void()>;
    
    static void RenderSceneEditor(const Ref<Scene>& scene, const Camera& camera, float dt);
    static void RenderSceneRuntime(const Ref<Scene>& scene,
                                   const SceneCamera& mainCamera,
                                   const glm::mat4& mainCameraTransform,
                                   float dt);
    using CalcLightSpaceMatricesFunc = std::function<std::pair<std::vector<glm::mat4>, glm::vec4>(
        const glm::vec3&, const std::function<glm::vec4(float)>&)>;

    static void RenderScene(const Ref<Scene>& scene,
                            const glm::mat4& view,
                            const glm::mat4& projection,
                            const glm::vec3& camPos,
                            const CalcLightSpaceMatricesFunc& calculateLightSpaceMatricesFunc,
                            float dt,
                            float nearPlane,
                            float farPlane);
    
    static void RecordQueuedSceneRender(const vk::raii::CommandBuffer& cmd);

    static void ResizeResources(uint32_t width, uint32_t height);

    static void RecompileShaders();

    /// Marks an authored grass field for rebake after an editor change.
    static void MarkGrassFieldDirty(UUID entity);
    /// Marks every authored grass field for rebake.
    static void RebakeGrassFields();

    static glm::vec3 GetLightPositionForShadowMapCalculation();
    static DepthBias& GetShadowMapDepthBiasSettings();
    static bool& GetIsPCFEnabledForShadowMap();
    static bool& GetDisplayDebugNormals();
    static bool& GetDisplayGrassLODColoring();
    static bool& GetDisplayPhysicsColliders();
    static bool& GetDisplayAIPerception();
    static bool& GetDisplayMeshAABBs();
    static bool& GetDisplaySkybox();
    static bool& GetUseRayQueryBasedShadows();
    static bool& GetUseRayQueryBasedSoftShadows();
    static bool& GetUseRayQueryAmbientOcclusion();
    static bool IsRayTracingSupported();
    static bool& GetUseGTAO();
    static bool& GetUseBlurForGTAO();
    static GTAOConstants& GetGTAOConstants();
    static bool& GetUseClusteredLighting();

    /// Linear exposure scale computed from EV100 and exposure compensation.
    static float GetExposure();
    /// Camera exposure in EV100. 15 is approximately sunny 16, 8 is typical
    /// indoor lighting and 6 is a dim/night scene.
    static float& GetExposureEV100();
    static float& GetExposureCompensation();
    static uint32_t GetShadowMapCascadeCount();
    static uint32_t GetShadowMapResolution();
    static AntiAliasingMode& GetAntiAliasingMode();
    static uint32_t GetBloomMipLevels();
    static void SetBloomMipLevels(uint32_t levels);
    static float& GetBloomIntensity();
    static BloomMode& GetBloomMode();
    static float& GetBloomThreshold();
    static float& GetBloomKnee();
    static float& GetBloomMaxBrightness();
    static TonemappingOperator& GetTonemappingOperator();
    static bool& GetUseFrustumCulling();
    static bool& GetFreezeFrustum();
    static uint32_t GetAllObjectCount();
    static uint32_t GetVisibleObjectCount();
    static uint32_t GetCulledObjectCount();
    static UpscalerType GetUpscalingMode();
    static void SetUpscalingMode(UpscalerType mode);
    static UpscalerQuality GetUpscalingQuality();
    static void SetUpscalingQuality(UpscalerQuality quality);
    
    static bool& GetPointShadowsEnabled();
    static uint32_t& GetMaxPointShadowCasters();
    static bool& GetUseWidePointShadowPCF();
    static DepthBias& GetPointShadowDepthBiasSettings();
    static bool IsPointShadowSupported();
    static uint32_t GetPointShadowCasterCapacity();
    static uint32_t GetPointShadowResolution();
    static uint64_t GetPointShadowDepthImageID(uint32_t slot, uint32_t face);

    static glm::vec2 GetOutputImageSize();
    static glm::vec2 GetRenderImageSize();

    static uint64_t GetCompositedOutputImageID();
    static uint64_t GetShadowMapDepthImageID(uint32_t index);
    static void RequestMousePickingPixel(uint32_t x, uint32_t y);
    static std::optional<uint32_t> GetMousePickingEntityID();
    static bool ConsumePendingMousePickingTimelineSignal(vk::Semaphore& semaphore, uint64_t& value);
    static GPUTimings GetLatestGPUTimings();
    static RenderStatistics GetLatestRenderStatistics();
    static PipelineStatistics GetLatestPipelineStatistics();

public:
    static constexpr uint32_t MousePickingReadbackFrameLag = 3;
    static constexpr uint32_t MaxLights = 512;

private:
    static void UpdateLights(uint32_t currentImage, const std::vector<GPULight>& sceneLights);
    static void UpdateLightCullingData(uint32_t lightCount);
    static void UpdateEnvironment(const Scene& scene);
    static void UpdateEnvironmentDescriptors();

    static void UpdateSceneUniformBuffers(uint32_t currentImage,
                                          const Camera* mainCamera,
                                          uint32_t temporalIndex,
                                          const std::vector<glm::mat4>& lightSpaceMatrices,
                                          const glm::vec4& cascadeSplits,
                                          uint32_t lightCount,
                                          const glm::vec2& shadowMapSize,
                                          float deltaTime);

    static void UpdateSceneUniformBuffers(uint32_t currentImage,
                                          const glm::mat4& view,
                                          const glm::mat4& projection,
                                          const glm::vec3& camPos,
                                          uint32_t temporalIndex,
                                          const std::vector<glm::mat4>& lightSpaceMatrices,
                                          const glm::vec4& cascadeSplits,
                                          uint32_t lightCount,
                                          const glm::vec2& shadowMapSize,
                                          float deltaTime);

    static void UpdatePerObjectUniformBuffer(uint32_t currentImage,
                                             uint32_t objectIndex,
                                             const glm::mat4& model,
                                             const Material& material,
                                             uint32_t entityID);

    using RenderObjectContainer = std::pmr::vector<RenderObject>;

    static std::vector<GPULight> GetLightsFromScene(const Scene& scene);
    static std::pair<RenderObjectContainer, std::pmr::set<Ref<Material>>>
    GetRenderObjectsAndUniqueMaterialsFromScene(const Scene& scene, std::pmr::memory_resource* arena);
    static std::vector<LineVertex> GetColliderLineVerticesFromScene(const Scene& scene);
    static std::vector<LineVertex> GetAIPerceptionLineVerticesFromScene(const Scene& scene);

    static RenderObjectContainer FrustumCullRenderObjects(const RenderObjectContainer& renderObjects,
                                                          const Frustum& frustum,
                                                          std::pmr::memory_resource* arena);

    static void CompileAndExecuteRenderGraph(const vk::raii::CommandBuffer& cmd,
                                             uint32_t frameIndex,
                                             uint32_t currentImage,
                                             const RenderObjectContainer& allObjects,
                                             const RenderObjectContainer& renderObjects,
                                             std::pmr::memory_resource* frameArena,
                                             const std::vector<LineVertex>& debugLineVertices);

    static void RenderShadowPass(const vk::raii::CommandBuffer& cmd,
                                 uint32_t frameIndex,
                                 const RenderObjectContainer& renderObjects,
                                 std::pmr::memory_resource* arena);
    
    static void RenderOmniShadowPass(const vk::raii::CommandBuffer& cmd,
                                      uint32_t frameIndex,
                                      const RenderObjectContainer& renderObjects,
                                      std::pmr::memory_resource* arena);

    static void UpdateParticles(const vk::raii::CommandBuffer& cmd,
                                uint32_t frameIndex,
                                DescriptorAllocator& frameDescriptorAllocator,
                                float time,
                                const glm::mat4& projection);

    static void RenderPrePass(const vk::raii::CommandBuffer& cmd,
                              uint32_t frameIndex,
                              const RenderObjectContainer& renderObjects,
                              uint32_t currentImage,
                              std::pmr::memory_resource* arena);

    static void RenderGTAO(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex, uint32_t currentImage);
    
    static void RenderLightCulling(const vk::raii::CommandBuffer& cmd,
                                    uint32_t frameIndex,
                                    uint32_t currentImage);

    static void RenderOpaque(const vk::raii::CommandBuffer& cmd,
                             uint32_t frameIndex,
                             const RenderObjectContainer& renderObjects,
                             uint32_t currentImage,
                             const vk::Viewport& viewport,
                             vk::Rect2D renderArea);

    static void RenderTransparent(const vk::raii::CommandBuffer& cmd,
                                  uint32_t frameIndex,
                                  const RenderObjectContainer& renderObjects,
                                  uint32_t currentImage,
                                  const vk::Viewport& viewport,
                                  vk::Rect2D renderArea);

    static void RenderDebugLines(const vk::raii::CommandBuffer& cmd,
                                 const std::vector<LineVertex>& debugLineVertices,
                                 uint32_t currentImage,
                                 const vk::Viewport& viewport,
                                 vk::Rect2D renderArea);

    static void ResolveTransparencyPass(const vk::raii::CommandBuffer& cmd,
                                        uint32_t frameIndex,
                                        uint32_t currentImage,
                                        const vk::Viewport& viewport,
                                        vk::Rect2D renderArea);

    static void RenderParticles(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);

    static void RenderGrass(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);

    static void ApplyTonemapping(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);

    static void ApplyAntiAliasing(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    static void ApplyFXAA(const vk::raii::CommandBuffer& cmd,
                          uint32_t frameIndex,
                          const vk::Rect2D& renderArea,
                          const vk::Viewport& viewport);
    static void ApplyNoOpPostProcessing(const vk::raii::CommandBuffer& cmd,
                                        uint32_t frameIndex,
                                        const vk::Rect2D& renderArea,
                                        const vk::Viewport& viewport);
    static void ApplySMAA(const vk::raii::CommandBuffer& cmd,
                          uint32_t frameIndex,
                          const vk::Rect2D& renderArea,
                          const vk::Viewport& viewport);

    static void ApplyUpscaling(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);

    static void ApplyBloom(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    
    static void RenderGameUI(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);

    static void WriteGPUTimestamp(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex, uint32_t index);
    static void WriteMissingGPUTimestamps(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    static void ResolveGPUTimings(uint32_t frameIndex);
    static void ResetQueryPools(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    static void ResolvePipelineStatistics(uint32_t frameIndex);
    
    static void GatherProfilingDataFromGPUTimestamps(const GPUTimings& timings);

    static glm::mat4 CalculateLightSpaceMatrix();

    static void HandleMousePickingReadback(const vk::raii::CommandBuffer& cmd);

    static void RenderMesh(const vk::raii::CommandBuffer& cmd, const RenderObject& renderObject);
    
    static void AssignOmniShadowCasters(std::vector<GPULight>& lights,
                                        const glm::mat4& view, 
                                        const glm::mat4& projection, 
                                        const glm::vec3& cameraPos);

    static void EnqueueDeferredAction(DeferredAction&& action);
    static void ApplyDeferredActions();

    static bool IsUsingAccelerationStructures();

    static void CreateDefaultMaterials();
    static void CreateResources();

    static void PrepareUniformBuffers();
    static void PrepareStorageBuffers();
    static void PrepareLightClusterBuffers();
    static void SetupDescriptors();

    static void CreateSkyboxResources();
    static void CreateTransparencyResources(uint32_t width, uint32_t height);
    static void SetupTransparencyDescriptors();
    static void CreateGTAOImage(uint32_t width, uint32_t height);
    static void SetupGTAODescriptors();
    static void CreateFXAAImage(uint32_t width, uint32_t height);
    static void SetupFXAADescriptors();

    static void CreateBloomImage(uint32_t width, uint32_t height);
    static void SetupBloomDescriptors();
    static void CreateBloomResources(uint32_t width, uint32_t height);

    static void SetupTonemappingResolveDescriptors();
    static void CreateOutputImage(uint32_t width, uint32_t height);
    static void CreateFinalImage(uint32_t width, uint32_t height);

    static void CreateSMAATextures();
    static void CreateSMAADescriptorSetAndPipelineLayouts();
    static void CreateSMAAImages(uint32_t width, uint32_t height);
    static void SetupSMAADescriptors();

    static void CreateReactiveImage(uint32_t width, uint32_t height);
};

}
