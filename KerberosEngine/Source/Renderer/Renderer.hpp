#pragma once

#include "DescriptorAllocator.hpp"
#include "RendererMetricsTypes.hpp"
#include "RendererFrameResult.hpp"
#include "RendererSettings.hpp"
#include "RenderThread/RenderSettingsSnapshot.hpp"
#include "Scene/Camera/EditorCamera.hpp"
#include "Scene/Camera/SceneCamera.hpp"
#include "Scene/Scene.hpp"
#include "Upscaling/UpscalerTypes.hpp"
#include "Vulkan.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <memory_resource>

namespace Kerberos {

struct GPULight;
struct LineVertex;
struct RenderPacket;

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
    /// World transform captured for this entity on the previous rendered frame.
    /// Filled while building the render packet so motion vectors do not read
    /// the persistent transform history during recording.
    glm::mat4 PreviousTransform{};
    Ref<Mesh> Mesh = nullptr;
    Ref<Material> Material{};
    uint32_t EntityID = 0;
    AABB WorldAABB{};
    uint32_t UBOIndex = 0;
    std::optional<SkinnedDraw> Skinned{};
    bool CastShadows = true;
    std::string_view DebugName{};
};

using RenderObjectContainer = std::pmr::vector<RenderObject>;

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
    
    /// Extracts the scene render request captured by RenderScene() into an
    /// immutable packet. Runs on the main thread after the frame slot wait.
    static void BuildRenderPacket(RenderPacket& packet, uint32_t frameSlot);

    /// Records the packet's scene graph. Runs on the render thread.
    static void RecordRenderPacket(const RenderPacket& packet, const vk::raii::CommandBuffer& cmd);

    /// Publishes the measurements produced by the scene submit. Runs on the
    /// render thread after SubmitScene().
    static void PublishFrameResult(const RenderPacket& packet, uint64_t sceneValue);

    static void ResizeResources(uint32_t width, uint32_t height);

    static void RecompileShaders();

    /// Marks an authored grass field for rebake after an editor change.
    static void MarkGrassFieldDirty(UUID entity);
    /// Marks every authored grass field for rebake.
    static void RebakeGrassFields();
    
    /// Main thread: reads the composited, display-referred output image
    /// (including the game UI overlay) into an RGBA PNG. The capture is
    /// independent of the window size, so it can supersample the viewport at a
    /// pinned render resolution. Waits for the device to become idle.
    [[nodiscard]] static bool CaptureOutputImage(const std::filesystem::path& path, std::string& error);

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
    static uint64_t GetLatestGPUTimingsFrame();
    static RenderStatistics GetLatestRenderStatistics();
    static PipelineStatistics GetLatestPipelineStatistics();
    static RendererFrameResult GetLatestFrameResult();
    static std::vector<DescriptorAllocatorStats> GetDescriptorAllocatorStats();
    static bool SupportsGPUTimings();

    static RenderSettingsSnapshot GetRenderSettingsSnapshot();

public:
    static constexpr uint32_t MousePickingReadbackFrameLag = 3;
    static constexpr uint32_t MaxLights = 512;

private:
    static void UpdateLights(RenderPacket& packet);
    static void UpdateLightCullingData(RenderPacket& packet);
    static void UpdateEnvironment(const Scene& scene);
    static void UpdateEnvironmentDescriptors();

    static void UpdateSceneUniformBuffers(const RenderPacket& packet);

    static void UpdatePerObjectUniformBuffer(const RenderPacket& packet,
                                             uint32_t objectIndex,
                                             const glm::mat4& model,
                                             const glm::mat4& previousModel,
                                             const Material& material,
                                             uint32_t entityID);

    static std::vector<GPULight> GetLightsFromScene(const Scene& scene);
    static std::pair<RenderObjectContainer, std::pmr::set<Ref<Material>>>
    GetRenderObjectsAndUniqueMaterialsFromScene(const Scene& scene, std::pmr::memory_resource* arena);
    static std::vector<LineVertex> GetColliderLineVerticesFromScene(const Scene& scene);
    static std::vector<LineVertex> GetAIPerceptionLineVerticesFromScene(const Scene& scene);

    static RenderObjectContainer FrustumCullRenderObjects(const RenderObjectContainer& renderObjects,
                                                          const Frustum& frustum,
                                                          std::pmr::memory_resource* arena);

    static void CompileAndExecuteRenderGraph(const RenderPacket& packet,
                                             const vk::raii::CommandBuffer& cmd,
                                             uint32_t frameIndex,
                                             uint32_t currentImage,
                                             std::pmr::memory_resource* frameArena);

    static void RenderShadowPass(const vk::raii::CommandBuffer& cmd,
                                 uint32_t frameIndex,
                                 const RenderPacket& packet,
                                 std::pmr::memory_resource* arena);
    
    static void RenderOmniShadowPass(const vk::raii::CommandBuffer& cmd,
                                      uint32_t frameIndex,
                                      const RenderPacket& packet,
                                      std::pmr::memory_resource* arena);

    static void UpdateParticles(const RenderPacket& packet,
                                const vk::raii::CommandBuffer& cmd,
                                uint32_t frameIndex,
                                DescriptorAllocator& frameDescriptorAllocator);

    static void RenderPrePass(const vk::raii::CommandBuffer& cmd,
                              uint32_t frameIndex,
                              const RenderPacket& packet,
                              uint32_t currentImage,
                              std::pmr::memory_resource* arena);

    static void RenderGTAO(const vk::raii::CommandBuffer& cmd,
                           uint32_t frameIndex,
                           uint32_t currentImage,
                           const RenderPacket& packet);
    
    static void RenderLightCulling(const vk::raii::CommandBuffer& cmd,
                                    uint32_t frameIndex,
                                    uint32_t currentImage,
                                    const RenderPacket& packet);

    static void RenderOpaque(const vk::raii::CommandBuffer& cmd,
                             uint32_t frameIndex,
                             const RenderPacket& packet,
                             uint32_t currentImage,
                             const vk::Viewport& viewport,
                             vk::Rect2D renderArea);

    static void RenderTransparent(const vk::raii::CommandBuffer& cmd,
                                  uint32_t frameIndex,
                                  const RenderPacket& packet,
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

    static void RenderParticles(const vk::raii::CommandBuffer& cmd,
                                uint32_t frameIndex,
                                const RenderPacket& packet);

    static void RenderGrass(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex, const RenderPacket& packet);

    static void ApplyTonemapping(const vk::raii::CommandBuffer& cmd,
                                 uint32_t frameIndex,
                                 const RenderPacket& packet);

    static void ApplyAntiAliasing(const vk::raii::CommandBuffer& cmd,
                                  uint32_t frameIndex,
                                  const RenderPacket& packet);
    static void ApplyFXAA(const vk::raii::CommandBuffer& cmd,
                          uint32_t frameIndex,
                          const vk::Rect2D& renderArea,
                          const vk::Viewport& viewport,
                          const RenderPacket& packet);
    static void ApplyNoOpPostProcessing(const vk::raii::CommandBuffer& cmd,
                                        uint32_t frameIndex,
                                        const vk::Rect2D& renderArea,
                                        const vk::Viewport& viewport,
                                        const RenderPacket& packet);
    static void ApplySMAA(const vk::raii::CommandBuffer& cmd,
                          uint32_t frameIndex,
                          const vk::Rect2D& renderArea,
                          const vk::Viewport& viewport,
                          const RenderPacket& packet);

    static void ApplyUpscaling(const vk::raii::CommandBuffer& cmd,
                               uint32_t frameIndex,
                               const RenderPacket& packet);

    static void ApplyBloom(const vk::raii::CommandBuffer& cmd,
                           uint32_t frameIndex,
                           const RenderPacket& packet);
    
    static void RenderGameUI(const vk::raii::CommandBuffer& cmd,
                             uint32_t frameIndex,
                             const RenderPacket& packet);

    static void WriteGPUTimestamp(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex, uint32_t index);
    static void WriteMissingGPUTimestamps(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    static void ResolveGPUTimings(uint32_t frameIndex);
    static void ResetQueryPools(const vk::raii::CommandBuffer& cmd, uint32_t frameIndex);
    static void ResolvePipelineStatistics(uint32_t frameIndex);
    
    static void GatherProfilingDataFromGPUTimestamps(const GPUTimings& timings);

    static glm::mat4 CalculateLightSpaceMatrix();

    static void HandleMousePickingReadback(const vk::raii::CommandBuffer& cmd);

    static void RenderMesh(const vk::raii::CommandBuffer& cmd, const RenderObject& renderObject);
    
    static void AssignOmniShadowCasters(RenderPacket& packet);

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
    static void CreateTransparencyDescriptorLayout();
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
