#include "Renderer.hpp"
#include "Graph.hpp"
#include "RenderThread/RenderPacket.hpp"

#include "Assets/AssetManager.hpp"
#include "Buffer.hpp"
#include "AIPerceptionDebugHelpers.hpp"
#include "ColliderDebugHelpers.hpp"
#include "AI/AIKeys.hpp"
#include "Scene/Components/AIComponents.hpp"
#include "Scene/Entity.hpp"
#include "ComputePipeline.hpp"
#include "Core/Color.hpp"
#include "Core/EnginePaths.hpp"
#include "Core/Containers.hpp"
#include "DescriptorAllocator.hpp"
#include "GraphicsPipeline.hpp"
#include "Renderer/Terrain/GrassSystem.hpp"
#include "RendererSettings.hpp"
#include "MaterialRegistry.hpp"
#include "ModelLoader.hpp"
#include "ParticleSystem.hpp"
#include "RayTracingSceneCache.hpp"
#include "SMAA/SMAAAreaTex.hpp"
#include "SMAA/SMAASearchTex.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/PhysicsComponents.hpp"
#include "Shaders/Shader.hpp"
#include "SkyboxUtils.hpp"
#include "TextureManager.hpp"
#include "Utils.hpp"
#include "Material.hpp"
#include "VulkanContext.hpp"
#include "Profiling/Profilers.hpp"
#include "Profiling/FrameMetrics.hpp"
#include "Profiling/TracyGpuInstrumentation.hpp"
#include "Upscaling/FSR/FSR3Upscaler.hpp"
#include "Upscaling/Native/NativeUpscaler.hpp"
#include "Animation/AnimationSystem.hpp"
#include "Animation/SkinningSystem.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "UI/UIFontLibrary.hpp"
#include "UI/UIRenderer.hpp"
#include "Utils/ScreenshotWriter.hpp"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>


import Kerberos;

namespace {

using namespace Kerberos;

struct CasterBuckets
{
    std::pmr::vector<const RenderObject*> Opaque;
    std::pmr::vector<const RenderObject*> Masked;

    explicit CasterBuckets(std::pmr::memory_resource* arena)
        : Opaque(arena)
        , Masked(arena)
    {
    }
};

/// Sorts a caster bucket by a key that is evaluated once per object. Evaluating
/// the key inside the comparison recomputed light-space transforms O(n log n)
/// times; the decorated sort keeps the same ordering (key first, then object
/// pointer as a deterministic tie-break) with O(n) key work.
template <typename KeyFunc>
void SortCasterBucket(std::pmr::vector<const RenderObject*>& bucket, KeyFunc keyFunc)
{
    KBR_TRACY_FUNCTION();

    if (bucket.size() < 2)
        return;

    using SortKey = std::invoke_result_t<KeyFunc, const RenderObject&>;

    struct Entry
    {
        SortKey Key;
        const RenderObject* Object;
    };

    std::pmr::vector<Entry> entries(bucket.get_allocator().resource());
    entries.reserve(bucket.size());
    for (const RenderObject* object : bucket)
        entries.push_back(Entry{ keyFunc(*object), object });

    std::sort(entries.begin(),
              entries.end(),
              [](const Entry& lhs, const Entry& rhs)
              {
                  if (lhs.Key != rhs.Key)
                      return lhs.Key < rhs.Key;
                  return lhs.Object < rhs.Object;
              });

    for (size_t i = 0; i < entries.size(); ++i)
        bucket[i] = entries[i].Object;
}

uint32_t MaterialSortKey(const RenderObject& object)
{
    return object.Material != nullptr ? object.Material->Params.AlbedoIndex : 0u;
}

void SortMaskedCasters(std::pmr::vector<const RenderObject*>& bucket)
{
    KBR_TRACY_FUNCTION();
    
    // Group masked casters by albedo texture so consecutive draws sample the
    // same texture, then by mesh to keep vertex data contiguous.
    SortCasterBucket(bucket,
                     [](const RenderObject& object)
                     {
                         return std::tuple{ MaterialSortKey(object), object.Mesh.get() };
                     });
}

/// Builds the opaque/masked caster buckets used to bind one depth-only
/// pipeline per group instead of per object.
template <typename ObjectContainer>
CasterBuckets BuildCasterBuckets(const ObjectContainer& objects,
                                 std::pmr::memory_resource* arena,
                                 const bool requireCastShadows)
{
    KBR_TRACY_FUNCTION();
    
    CasterBuckets buckets(arena);
    buckets.Opaque.reserve(objects.size());

    for (const RenderObject& object : objects)
    {
        if (requireCastShadows && !object.CastShadows)
            continue;
        if (object.Material != nullptr && object.Material->IsTransparent())
            continue;

        if (object.Material != nullptr && object.Material->IsMasked())
            buckets.Masked.push_back(&object);
        else
            buckets.Opaque.push_back(&object);
    }

    return buckets;
}

/// Clones a depth-only pipeline specification with the fragment-stage
/// `enableAlphaTest` specialization set to 0 (opaque) or 1 (masked).
Ref<GraphicsPipeline> CreateAlphaTestPipelineVariant(const GraphicsPipelineSpecification& base,
                                                     const bool alphaTest)
{
    GraphicsPipelineSpecification specification = base;
    if (alphaTest)
        specification.Name = base.Name + " (Masked)";

    const uint32_t enableAlphaTest = alphaTest ? 1u : 0u;
    constexpr vk::SpecializationMapEntry mapEntry{
        .constantID = 0,
        .offset = 0,
        .size = sizeof(uint32_t)
    };
    const vk::SpecializationInfo specializationInfo{
        .mapEntryCount = 1,
        .pMapEntries = &mapEntry,
        .dataSize = sizeof(uint32_t),
        .pData = &enableAlphaTest
    };

    specification.SpecializationMapEntries[vk::ShaderStageFlagBits::eFragment] = specializationInfo;
    return CreateRef<GraphicsPipeline>(specification);
}

glm::mat4 GetWorldTransformWithoutScale(const TransformComponent& transform)
{
    KBR_TRACY_FUNCTION();

    const glm::vec3 position = glm::vec3(transform.WorldTransform[3]);

    glm::mat3 rotation = glm::mat3(transform.WorldTransform);
    for (int i = 0; i < 3; ++i) {
        const float length = glm::length(rotation[i]);
        rotation[i] = length > 1e-6f ? rotation[i] / length : glm::vec3(0.0f);
    }

    glm::mat4 rotationMatrix(1.0f);
    rotationMatrix[0] = glm::vec4(rotation[0], 0.0f);
    rotationMatrix[1] = glm::vec4(rotation[1], 0.0f);
    rotationMatrix[2] = glm::vec4(rotation[2], 0.0f);
    rotationMatrix[3] = glm::vec4(position, 1.0f);
    return rotationMatrix;
}

float SanitizeNonNegative(const float value, const char* label)
{
    if (!std::isfinite(value) || value < 0.0f)
    {
        Log::CoreWarn("Invalid negative or non-finite light value for {} ({}), clamping to 0", label, value);
        return 0.0f;
    }
    return value;
}

glm::vec3 SanitizeLightColor(const glm::vec3& color, const char* label)
{
    if (!std::isfinite(color.r) || !std::isfinite(color.g) || !std::isfinite(color.b))
    {
        Log::CoreWarn("Non-finite light color for {}, using white", label);
        return glm::vec3(1.0f);
    }
    return SrgbToLinear(glm::max(color, glm::vec3(0.0f)));
}

glm::vec3 NormalizeOr(const glm::vec3& direction, const glm::vec3& fallback)
{
    if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z))
        return fallback;

    const float lengthSquared = glm::dot(direction, direction);
    return lengthSquared > 1e-8f ? direction / std::sqrt(lengthSquared) : fallback;
}

glm::vec3 GetWorldLightDirection(const glm::mat4& worldTransform, const glm::vec3& localDirection,
                                 const glm::vec3& fallback = glm::vec3(0.0f, -1.0f, 0.0f))
{
    glm::mat3 basis(worldTransform);
    for (int column = 0; column < 3; ++column)
    {
        const float length = glm::length(basis[column]);
        if (length > 1e-6f)
            basis[column] /= length;
    }
    return NormalizeOr(basis * localDirection, fallback);
}

/// Serializes packet building, packet recording, and renderer resource mutations. 
/// Packet building runs on the main thread and recording on the render thread. 
/// Both touch RendererData, so they must never overlap.
static std::recursive_mutex s_FrameDataMutex;

struct ShadowMap
{
    constexpr static int CascadeCount = 4;

    vk::raii::Image Image = nullptr;
    vk::raii::DeviceMemory ImageMemory = nullptr;
    vk::raii::ImageView ReadImageView = nullptr;
    std::array<vk::raii::ImageView, ShadowMap::CascadeCount> WriteImageViews{ nullptr, nullptr, nullptr, nullptr };
    vk::Format Format = vk::Format::eUndefined;
    vk::ImageLayout CurrentLayout = vk::ImageLayout::eUndefined;
    vk::raii::PipelineLayout PipelineLayout = nullptr;
    Ref<GraphicsPipeline> Pipeline = nullptr;
    /// Alpha-tested variant used only for masked casters.
    Ref<GraphicsPipeline> MaskedPipeline = nullptr;

    // Settings
    uint32_t Size = 2048;
    bool EnablePCF = true;

    // Calculated at runtime
    glm::vec3 LightPosForCalculation{ 0.0f, 1.0f, 0.0f };
};

struct PointShadowMap
{
    static constexpr uint32_t FaceCount = 6;
    static constexpr uint32_t MaxCasters = 16;
    static constexpr uint32_t LayerCount = FaceCount * MaxCasters; // 96
    static constexpr uint32_t Size = 512;
    
    vk::raii::Image Image = nullptr;
    vk::raii::DeviceMemory ImageMemory = nullptr;
    vk::raii::ImageView ReadImageView = nullptr;
    std::vector<vk::raii::ImageView> FaceImageViews; // 96 per-face 2D views
    vk::Format Format = vk::Format::eUndefined;
    vk::ImageLayout CurrentLayout = vk::ImageLayout::eUndefined;
    vk::raii::PipelineLayout PipelineLayout = nullptr;
    Ref<GraphicsPipeline> Pipeline = nullptr;
    /// Alpha-tested variant used only for masked casters.
    Ref<GraphicsPipeline> MaskedPipeline = nullptr;
    std::array<vk::DescriptorSet, LayerCount> PreviewDescriptorSets{};
    
    bool Enabled = true;
};

struct Skybox
{
    Ref<Mesh> SkyboxMesh = nullptr;
    Ref<TextureCube> SkyboxTexture = nullptr;
    /// Engine fallback used when the scene has no EnvironmentComponent.
    Ref<TextureCube> DefaultSkyboxTexture = nullptr;
    AssetHandle CurrentEnvironmentHandle = AssetHandle::Invalid();
    bool IsSkyboxDirty = true; // Flag to indicate if the skybox needs to be re-rendered
    bool ShowSkybox = true;
    /// Calibration multiplier for relative HDR environments.
    float Intensity = DefaultEnvironmentIntensity;
    // Generated at runtime
    Ref<Texture2D> LutBrdfTexture = nullptr;
    Ref<TextureCube> IrradianceCubeTexture = nullptr;
    Ref<TextureCube> PrefilteredCubeTexture = nullptr;
};

struct ImageData
{
    vk::raii::Image Image = nullptr;
    vk::raii::DeviceMemory ImageMemory = nullptr;
    vk::raii::ImageView ImageView = nullptr;
    vk::Format Format = vk::Format::eUndefined;
    vk::ImageLayout CurrentLayout = vk::ImageLayout::eUndefined;

    void Clear()
    {
        ImageView.clear();
        Image.clear();
        ImageMemory.clear();
        CurrentLayout = vk::ImageLayout::eUndefined;
    }
};

struct PickingReadbackSlot
{
    vk::raii::Buffer Buffer = nullptr;
    vk::raii::DeviceMemory Memory = nullptr;
    void* MappedData = nullptr;
    bool Pending = false;
    uint64_t TimelineValue = 0;
};

struct MousePickingReadback
{
    std::array<PickingReadbackSlot, Renderer::MousePickingReadbackFrameLag> Slots{};
    uint32_t WriteIndex = 0;
    vk::raii::Semaphore TimelineSemaphore = nullptr;
    uint64_t TimelineValue = 0;
    uint64_t PendingTimelineSignalValue = 0;
    bool RequestPending = false;
    glm::uvec2 RequestedPixel{ 0, 0 };
    std::optional<uint32_t> LatestEntityID;
};

struct DescriptorSetLayouts
{
    vk::raii::DescriptorSetLayout scene = nullptr;
    vk::raii::DescriptorSetLayout composite = nullptr;
    vk::raii::DescriptorSetLayout gtao = nullptr;
    vk::raii::DescriptorSetLayout cluster = nullptr;
    vk::raii::DescriptorSetLayout crossBilateralBlur = nullptr;
    vk::raii::DescriptorSetLayout tonemappingResolve = nullptr;
    vk::raii::DescriptorSetLayout fxaa = nullptr;
    vk::raii::DescriptorSetLayout bloom = nullptr;
};

struct SceneUniformData
{
    glm::mat4 projection{ 0.f };
    glm::mat4 view{ 0.f };
    glm::mat4 previousProjection{ 0.f };
    glm::mat4 previousView{ 0.f };
    std::array<glm::mat4, ShadowMap::CascadeCount> lightSpaceMatrices{ glm::mat4(0.0f) };
    glm::vec4 cascadeSplits{ 0.f };
    glm::vec3 camPos{ 0.f };
    uint32_t lightCount = 0;
    glm::vec2 viewportSize{ 0.0f, 0.0f };
    [[maybe_unused]] uint8_t _Padding1[8];
    glm::vec3 cameraRight{ 0.f };
    float deltaTime = 0.0f;
    glm::vec3 cameraUp{ 0.f };
    float time = 0.0f;
    
    glm::mat4 motionProjection{ 0.f }; /// Unjittered current projection, used for motion vectors
    
    glm::uvec4 clusterGridSize{ 0u, 0u, 0u, 0u }; // tilesX, tilesY, slices, effectiveLightCount
    glm::vec4 clusterDepthParams{ 0.1f, 1000.0f, 0.0f, 0.0f }; // nearZ, farZ, slices/log(far/near), maxPerCluster
    
    glm::vec2 shadowMapSize{ 0.0f, 0.0f };
};

static_assert(offsetof(SceneUniformData, camPos) == 528);
static_assert(offsetof(SceneUniformData, cameraRight) == 560);
static_assert(offsetof(SceneUniformData, deltaTime) == 572);
static_assert(offsetof(SceneUniformData, cameraUp) == 576);
static_assert(offsetof(SceneUniformData, time) == 588);
static_assert(offsetof(SceneUniformData, motionProjection) == 592);
static_assert(offsetof(SceneUniformData, clusterGridSize) == 656);
static_assert(offsetof(SceneUniformData, clusterDepthParams) == 672);
static_assert(offsetof(SceneUniformData, shadowMapSize) == 688);
static_assert(sizeof(SceneUniformData) == 696);

struct GlobalLighting
{
    /// xyz = normalized world-space sun direction, w = 1 when a sun is active.
    alignas(16) glm::vec4 sunDirection{ 0.0f, -1.0f, 0.0f, 0.0f };
    /// rgb = linear sun color, w = sun illuminance in lux.
    alignas(16) glm::vec4 sunColor{ 1.0f, 1.0f, 1.0f, 0.0f };
    /// x = linear exposure scale, y = environment intensity, z = wide PCF, w = RTAO on
    alignas(16) glm::vec4 lightingParams{ 1.0f, DefaultEnvironmentIntensity, 0.0f, 0.0f };
};

static_assert(sizeof(GlobalLighting) == 48, "GlobalLighting must match the Slang layout");
static_assert(offsetof(GlobalLighting, sunDirection) == 0);
static_assert(offsetof(GlobalLighting, sunColor) == 16);
static_assert(offsetof(GlobalLighting, lightingParams) == 32);

static_assert(sizeof(GPULight) == 80, "GPULight must match the Slang structured-buffer layout");
static_assert(offsetof(GPULight, Color) == 0);
static_assert(offsetof(GPULight, Position) == 16);
static_assert(offsetof(GPULight, Direction) == 32);
static_assert(offsetof(GPULight, InnerConeCos) == 48);
static_assert(offsetof(GPULight, ShadowSlot) == 64);
static_assert(offsetof(GPULight, ShadowNear) == 68);
static_assert(offsetof(GPULight, ShadowFar) == 72);
static_assert(offsetof(GPULight, ShadowCasterEntityID) == 76);

struct PerObjectData
{
    alignas(16) glm::mat4 model{ 0.f };
    alignas(16) glm::mat4 previousModel{ 0.f };
    alignas(16) glm::mat4 worldNormal{ 0.f };
    alignas(16) Material::UniformBlock material;
    [[maybe_unused]] uint8_t _Padding1[4];
    /// 0 = opaque, 1 = mask, 2 = blend.
    uint32_t alphaMode = 0;
    float alphaCutoff = 0.5f;
    uint32_t entityID = std::numeric_limits<uint32_t>::max();
    [[maybe_unused]] uint8_t _Padding2[20];
};

static_assert(offsetof(PerObjectData, material) == 192);
static_assert(offsetof(PerObjectData, alphaMode) == 256);
static_assert(offsetof(PerObjectData, alphaCutoff) == 260);
static_assert(offsetof(PerObjectData, entityID) == 264);
static_assert(sizeof(PerObjectData) == 288);

struct SkyboxData
{
    glm::mat4 projection{ 0.f };
    glm::mat4 model{ 0.f };
};

struct WBOITData
{
    ImageData AccumulationImage;
    ImageData RevealageImage;
    ImageData DistortionImage;
    Ref<GraphicsPipeline> MainPipeline = nullptr;
};

struct CrossBilateralBlurConstants
{
    glm::vec2 inverseViewportSize{ 0.0f, 0.0f };
    glm::vec2 direction{ 0.0f, 0.0f };
};

struct TonemappingResolvePushConstants
{
    glm::vec2 inverseScreenSize{ 0.0f, 0.0f };
    float bloomIntensity = 0.05f;
    float tonemapOperator = 0.0f; // 0 = Uncharted, 1 = Reinhard, 2 = ACES Filmic, 3 = ACES Fitted
};

struct FXAAPushConstants
{
    glm::vec2 inverseViewportSize{ 0.0f, 0.0f };
};

struct SMAAData
{
    ImageData EdgesImage;
    ImageData BlendImage;

    // SMAA lookup textures
    ImageData AreaTexture;
    ImageData SearchTexture;

    vk::raii::PipelineLayout EdgeDetectionPipelineLayout = nullptr;
    Ref<GraphicsPipeline> EdgeDetectionPipeline = nullptr;

    vk::raii::PipelineLayout BlendWeightPipelineLayout = nullptr;
    Ref<GraphicsPipeline> BlendWeightPipeline = nullptr;

    vk::raii::PipelineLayout NeighborhoodBlendingPipelineLayout = nullptr;
    Ref<GraphicsPipeline> NeighborhoodBlendingPipeline = nullptr;

    struct DescriptorSetLayouts
    {
        vk::raii::DescriptorSetLayout EdgeDetection = nullptr;
        vk::raii::DescriptorSetLayout BlendWeight = nullptr;
        vk::raii::DescriptorSetLayout NeighbourhoodBlend = nullptr;
    };
    SMAAData::DescriptorSetLayouts DescriptorSetLayouts{};

    struct DescriptorSets
    {
        vk::raii::DescriptorSet EdgeDetection = nullptr;
        vk::raii::DescriptorSet BlendWeight = nullptr;
        vk::raii::DescriptorSet NeighbourhoodBlend = nullptr;
    };
    std::array<SMAAData::DescriptorSets, VulkanContext::MaxFramesInFlight> DescriptorSets{};

    struct PushConstants
    {
        glm::vec2 InverseViewportSize{ 0.0f, 0.0f };
        glm::vec2 ViewportSize{ 0.0f, 0.0f };
        /// Used by the edge-detection pass to move HDR color into an exposed,
        /// tone-compressed space before applying SMAA's display-referred thresholds.
        float ExposureScale = 1.0f;
    };
};

struct LightClusters
{
    constexpr static uint32_t MaxClusterResolutionX = 3840, MaxClusterResolutionY = 2160;
    constexpr static uint32_t ClusterSlicesMax      = 32;
    constexpr static uint32_t ClusterIndexCapacity  = 1 << 22; /// 4 M indices = 16 MiB per frame
    constexpr static uint32_t ClusterTileSize       = 16;
    constexpr static uint32_t ClusterTileShift      = 4; /// log2(ClusterTileSize)
    constexpr static uint32_t MaxTilesX = (MaxClusterResolutionX + ClusterTileSize - 1) / ClusterTileSize; // 240
    constexpr static uint32_t MaxTilesY = (MaxClusterResolutionY + ClusterTileSize - 1) / ClusterTileSize; // 135
    constexpr static uint32_t MaxClusters = MaxTilesX * MaxTilesY * ClusterSlicesMax;                      // ~1.04 M
    constexpr static uint32_t MaxLightsPerCluster = 256;
};

static_assert(LightClusters::ClusterSlicesMax <= 64, "ClusterSlicesMax must not exceed the shader's slice scratch array");
static_assert((1u << LightClusters::ClusterTileShift) == LightClusters::ClusterTileSize, "ClusterTileShift must be log2(ClusterTileSize)");

struct BloomData
{
    vk::raii::Image Image = nullptr;
    vk::raii::DeviceMemory ImageMemory = nullptr;
    std::vector<vk::raii::ImageView> ImageViews{};
    std::vector<glm::vec2> MipSizes{};
    vk::Format Format = vk::Format::eUndefined;
    vk::ImageLayout CurrentLayout = vk::ImageLayout::eUndefined;

    constexpr static uint32_t MaxMipLevels = 10;
    constexpr static uint32_t DefaultMipLevels = 7;
    uint32_t MipLevels = DefaultMipLevels;

    float FilterRadius = 1.0f;
    float Intensity = 0.05f;
    BloomMode Mode = BloomMode::BrightPassPrefilter;
    float Threshold = 1.0f;
    float Knee = 0.1f;
    float MaxBrightness = 20.0f;

    vk::raii::PipelineLayout DownsamplePipelineLayout = nullptr;
    Ref<ComputePipeline> DownsamplePipeline = nullptr;
    vk::raii::PipelineLayout UpsamplePipelineLayout = nullptr;
    Ref<ComputePipeline> UpsamplePipeline = nullptr;

    struct DownsamplePushConstants
    {
        glm::vec2 srcTexelSize{ 0.0f, 0.0f };
        float threshold = 0.0f;
        float knee = 0.0f;
        uint32_t enablePrefilter = 0;
        uint32_t isExtract = 0;
        float maxBrightness = 0.0f;
        /// Exposure scale for the extract pass. The bloom chain is stored in
        /// exposed units so its threshold behaves consistently across EV100.
        float exposureScale = 1.0f;
    };

    struct UpsamplePushConstants
    {
        float filterRadius = 1.0f;
    };

    vk::raii::DescriptorSet ExtractSet = nullptr;
    std::vector<vk::raii::DescriptorSet> DownsampleSets;
    std::vector<vk::raii::DescriptorSet> UpsampleSets;
};

struct UniformBufferObject
{
    Ref<UniformBuffer> scene;
    Ref<UniformBuffer> globalLighting;
    Ref<UniformBuffer> perObject;
    Ref<UniformBuffer> skybox;
    Ref<UniformBuffer> gtao;
};

struct StorageBuffers
{
    Ref<StorageBuffer> Lights;
    Ref<StorageBuffer> ClusterGrid; // uint2 per cluster
    Ref<StorageBuffer> ClusterLightIndices; // uint per light index
    Ref<StorageBuffer> ClusterCounters; // [0] = reservation offset (uint)
};

struct DescriptorSets
{
    vk::raii::DescriptorSet scene = nullptr;
    vk::raii::DescriptorSet skybox = nullptr;
    vk::raii::DescriptorSet resolve = nullptr;
    vk::raii::DescriptorSet gtao = nullptr;
    vk::raii::DescriptorSet lightCulling = nullptr;
    vk::raii::DescriptorSet crossBilateralBlurHorizontal = nullptr;
    vk::raii::DescriptorSet crossBilateralBlurVertical = nullptr;
    vk::raii::DescriptorSet tonemappingResolve = nullptr;
    vk::raii::DescriptorSet fxaa = nullptr;
};
/// Main-thread capture of the scene render call. The full RenderPacket is built
/// later, after the frame slot wait, so host-visible writes never race the GPU.
struct PendingSceneRender
{
    Ref<Scene> Scene = nullptr;
    glm::mat4 View{ 1.0f };
    glm::mat4 Projection{ 1.0f };
    glm::vec3 CameraPosition{ 0.0f };
    Renderer::CalcLightSpaceMatricesFunc CalculateLightSpaceMatricesFunc;
    float DeltaTime = 0.0f;
    float NearPlane = 0.0f;
    float FarPlane = 0.0f;
    bool IsValid = false;
};

enum class GPUTimestampQuery : uint32_t
{
    FrameBegin = 0,
    ParticlesSimulateBegin,
    ParticlesSimulateEnd,
    DepthPrePassBegin,
    DepthPrePassEnd,
    ShadowBegin,
    ShadowEnd,
    OmniShadowBegin,
    OmniShadowEnd,
    LightCullingBegin,
    LightCullingEnd,
    OpaqueBegin,
    OpaqueEnd,
    GrassBegin,
    GrassEnd,
    ParticlesDrawBegin,
    ParticlesDrawEnd,
    TransparentBegin,
    TransparentEnd,
    TransparencyResolveBegin,
    TransparencyResolveEnd,
    BloomPassBegin,
    BloomPassEnd,
    AmbientOcclusionPassBegin,
    AmbientOcclusionPassEnd,
    TonemappingPassBegin,
    TonemappingPassEnd,
    AntialiasingPassBegin,
    AntialiasingPassEnd,
    UpscalingPassBegin,
    UpscalingPassEnd,
    GameUIPassBegin,
    GameUIPassEnd,
    FrameEnd,
    Count
};

struct RendererData
{
    struct ColliderLineBuffer
    {
        vk::raii::Buffer Buffer = nullptr;
        vk::raii::DeviceMemory Memory = nullptr;
        void* MappedData = nullptr;
    };

    Owner<DescriptorAllocator> PersistentDescriptorAllocator = nullptr;
    std::array<Owner<DescriptorAllocator>, VulkanContext::MaxFramesInFlight> FrameDescriptorAllocators{ nullptr };

    vk::raii::DescriptorPool DescriptorPool = nullptr;
    DescriptorSetLayouts DescriptorSetLayouts;

    TextureManager TextureManager{};
    MaterialRegistry MaterialRegistry{};

    Kerberos::DepthBias DepthBias;
    ShadowMap ShadowMap;
    Skybox Skybox;
    WBOITData Transparency;
    BloomData Bloom;

    PointShadowMap PointShadowMap;
    vk::raii::Sampler PointShadowSampler = nullptr;

    bool PointShadowsEnabled = true;
    bool UseWidePointShadowPCF = true;
    uint32_t PointShadowMaxCasters = PointShadowMap::MaxCasters;
    Kerberos::DepthBias PointShadowDepthBias{};

    ImageData ColorImage;
    ImageData DepthImage;
    ImageData NormalImage;
    ImageData ResolveImage;
    ImageData BloomMaskImage;
    ImageData CompositeImage;
    ImageData FinalImage;
    ImageData PickingImage;
    ImageData MotionImage;
    ImageData ReactiveImage;
    ImageData GTAOImage;
    ImageData GTAOScratchImage;
    ImageData OutputImage;

    vk::raii::PipelineLayout PBRPipelineLayout = nullptr;
    Ref<GraphicsPipeline> DepthPrePassPipeline = nullptr;
    /// Alpha-tested variant used only for masked meshes.
    Ref<GraphicsPipeline> DepthPrePassMaskedPipeline = nullptr;
    Ref<GraphicsPipeline> PBROpaquePipeline = nullptr;
    Ref<GraphicsPipeline> PBROpaquePipelinePCF = nullptr;
    Ref<GraphicsPipeline> SkyboxPipeline = nullptr;
    Ref<GraphicsPipeline> NormalDebugPipeline = nullptr;
    Ref<GraphicsPipeline> ColliderLinesPipeline = nullptr;
    Ref<GraphicsPipeline> PBRRayQueryShadowsPipeline = nullptr;
    Ref<GraphicsPipeline> PBRRayQuerySoftShadowsPipeline = nullptr;

    vk::raii::PipelineLayout GTAOPipelineLayout = nullptr;
    Ref<ComputePipeline> GTAOPipeline = nullptr;
    
    vk::raii::PipelineLayout LightClusterPipelineLayout = nullptr;
    Ref<ComputePipeline> LightClusterPipeline = nullptr;

    vk::raii::PipelineLayout CrossBilateralBlurPipelineLayout = nullptr;
    Ref<ComputePipeline> CrossBilateralBlurPipeline = nullptr;

    vk::raii::PipelineLayout TransparencyResolvePipelineLayout = nullptr;
    Ref<GraphicsPipeline> TransparencyResolvePipeline = nullptr;

    vk::raii::PipelineLayout TonemappingResolvePipelineLayout = nullptr;
    Ref<GraphicsPipeline> TonemappingResolvePipeline = nullptr;

    vk::raii::PipelineLayout FXAAPipelineLayout = nullptr;
    Ref<GraphicsPipeline> FXAAPipeline = nullptr;
    Ref<GraphicsPipeline> NoopPostProcessPipeline = nullptr;

    vk::raii::Sampler ColorSampler = nullptr;
    vk::raii::Sampler ShadowMapSampler = nullptr;
    vk::raii::Sampler PointSampler = nullptr;
    vk::raii::Sampler LinearSampler = nullptr;

    SceneUniformData SceneUniformData{};
    GlobalLighting GlobalLightingData{};
    PerObjectData PerObjectData{};
    SkyboxData SkyboxData{};
    GTAOConstants GTAOData{};
    SMAAData SMAAResources{};

    /// Physical camera exposure. 15 EV100 is approximately sunny 16.
    float ExposureEV100 = 15.0f;
    float ExposureCompensation = 0.0f;

    std::array<UniformBufferObject, VulkanContext::MaxFramesInFlight> UniformBuffers{};
    std::array<StorageBuffers, VulkanContext::MaxFramesInFlight> StorageBuffers{};

    std::array<DescriptorSets, VulkanContext::MaxFramesInFlight> DescriptorSets{};
    std::array<ColliderLineBuffer, VulkanContext::MaxFramesInFlight> ColliderLineBuffers{};

    // Dynamic uniform buffer related members
    VkDeviceSize MinUniformBufferOffsetAlignment = 0;
    uint64_t DynamicAlignment = 0;

    vk::DescriptorSet ColorOutputDescriptorSet = nullptr;
    std::array<vk::DescriptorSet, ShadowMap::CascadeCount> ShadowMapDescriptorSet = { nullptr };

    PendingSceneRender PendingScene{};
    std::unordered_map<uint32_t, glm::mat4> PreviousObjectTransforms;
    glm::mat4 PreviousView{ 1.0f };
    glm::mat4 PreviousProjection{ 1.0f };
    bool HasTemporalHistory = false;

    MousePickingReadback MousePickingReadback{};

    std::vector<vk::raii::QueryPool> GPUTimestampQueryPools;
    std::array<std::array<bool, static_cast<size_t>(GPUTimestampQuery::Count)>, VulkanContext::MaxFramesInFlight> GPUTimestampWritten{};
    float GPUTimestampPeriodNanoseconds = 0.0f;
    bool SupportsGPUTimestamps = false;
    GPUTimings LatestGPUTimings{};
    uint64_t LatestGPUTimingsFrame = 0;
    RenderStatistics LatestRenderStatistics{};

    bool SupportsPipelineStatistics = false;
    std::vector<vk::raii::QueryPool> PipelineStatisticsQueryPools;
    std::vector<vk::raii::QueryPool> MeshPipelineStatisticsQueryPools;
    PipelineStatistics LatestPipelineStatistics{};

    RayTracingSceneCache RayTracingCache{};
    ParticleSystem ParticleSystem{};
    UIRenderer UIRender{};
    GrassSystem GrassSystem{};
    AnimationSystem AnimationSystem{};
    SkinningSystem SkinningSystem{};
    const Scene* LastRenderedScene = nullptr;

    /**
     * Size of the viewport, and the final image presented to the swapchain
     */
    glm::vec2 OutputSize{ 1280.0f, 720.0f };

    /**
     * The size we are rendering at. Can be lower than the `OutputSize` if using upscaling.
     */
    glm::vec2 RenderSize{ 1280.0f, 720.0f };

    std::vector<Renderer::DeferredAction> DeferredActions;

    constexpr static uint32_t TemporalSequenceLength = 8;

    float SceneTime = 0.0f;

    Owner<IUpscaler> Upscaler = nullptr;
    RenderGraph::Graph RenderGraph{};
    UpscalerQuality UpscalingQuality = UpscalerQuality::UltraQuality;
    UpscalerType UpscalingMode = UpscalerType::Native;

    // Settings
    bool DisplayDebugNormals = false;
    bool DisplayGrassLODColoring = false;
    bool DisplayPhysicsColliders = false;
    bool DisplayAIPerception = false;
    bool DisplayMeshAABBs = false;

    bool UseRayQueryBasedShadows = false;
    bool UseRayQueryBasedSoftShadows = false;
    bool UseRayQueryAmbientOcclusion = false;
    bool UseGTAO = true;
    bool UseBlurredGTAO = true;

    bool UseFrustumCulling = true;
    bool FreezeFrustum = false;
    Frustum FrozenFrustum{};
    uint32_t AllObjectCount = 0;
    uint32_t VisibleObjectCount = 0;
    uint32_t CulledObjectCount = 0;
    
    bool UseClusteredLighting = true;

    AntiAliasingMode AntiAliasingMode = AntiAliasingMode::SMAA;
    TonemappingOperator TonemappingOperator = TonemappingOperator::ACESFitted;
};

} // namespace

namespace Kerberos {

static Owner<RendererData> s_Data = nullptr;

void Renderer::Init()
{
    KBR_TRACY_FUNCTION();

    KBRAssert(s_Data == nullptr, "Renderer is already initialized!");
    Log::CoreInfo("Initializing Renderer...");

    s_Data = CreateOwner<RendererData>();

    s_Data->PersistentDescriptorAllocator = CreateOwner<DescriptorAllocator>(1000);
    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; ++i) {
        s_Data->FrameDescriptorAllocators[i] = CreateOwner<DescriptorAllocator>(1000);
    }

    Log::CoreInfo("Size of SceneUniformData: {} bytes", sizeof(SceneUniformData));
    Log::CoreInfo("Size of GlobalLighting: {} bytes", sizeof(GlobalLighting));
    Log::CoreInfo("Size of PerObjectData: {} bytes", sizeof(PerObjectData));
    Log::CoreInfo("Size of SkyboxData: {} bytes", sizeof(SkyboxData));
    Log::CoreInfo("Size of GTAOConstants: {} bytes", sizeof(GTAOConstants));
    Log::CoreInfo("Size of material UniformBlock: {} bytes", sizeof(Material::UniformBlock));

    CreateDefaultMaterials();

    // Setup initial directional light state; the per-frame path fills this from
    // the scene's first enabled DirectionalLightComponent.
    s_Data->GlobalLightingData.sunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
    s_Data->GlobalLightingData.sunColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
    s_Data->GlobalLightingData.lightingParams = glm::vec4(
        1.0f, DefaultEnvironmentIntensity, 0.0f, 0.0f);

    s_Data->TextureManager.Initialize();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const auto physicalDevice = context.GetPhysicalDevice();
    s_Data->Upscaler = CreateOwner<FSR3Upscaler>(
        *device,
        *physicalDevice,
        vkGetDeviceProcAddr);

    const UpscalerCreateInfo upscalerCreateInfo{
        .displayWidth = static_cast<uint32_t>(s_Data->OutputSize.x),
        .displayHeight = static_cast<uint32_t>(s_Data->OutputSize.y),
        .quality = s_Data->UpscalingQuality,
    };
    s_Data->Upscaler->Initialize(upscalerCreateInfo);
    s_Data->UpscalingMode = UpscalerType::FSR3;

    if (!static_cast<FSR3Upscaler*>(s_Data->Upscaler.get())->IsInitialized())
    {
        Log::CoreWarn("FidelityFX FSR3 is unavailable; using the native presentation path.");
        s_Data->Upscaler = CreateOwner<NativeUpscaler>(*device);
        s_Data->Upscaler->Initialize(upscalerCreateInfo);
        s_Data->UpscalingMode = UpscalerType::Native;
    }
    const float upscaleRatio = s_Data->Upscaler->GetInverseUpscaleRatio();
    s_Data->RenderSize = { static_cast<uint32_t>(s_Data->OutputSize.x * upscaleRatio),
                           static_cast<uint32_t>(s_Data->OutputSize.y * upscaleRatio) };

    CreateResources();

    UIFontLibrary::Get().Initialize(&s_Data->TextureManager);
    s_Data->UIRender.Init(s_Data->TextureManager, s_Data->FinalImage.Format);

    RegisterRendererSettings();
}

void Renderer::Shutdown()
{
    KBR_TRACY_FUNCTION();

    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    VulkanContext::Get().WaitIdle();

    VulkanContext::DestroyImGuiDescriptorSet(s_Data->ColorOutputDescriptorSet);
    for (auto& descriptorSet : s_Data->ShadowMapDescriptorSet) {
        VulkanContext::DestroyImGuiDescriptorSet(descriptorSet);
    }

    for (auto& slot : s_Data->MousePickingReadback.Slots) {
        if (slot.Memory != nullptr && slot.MappedData) {
            slot.Memory.unmapMemory();
            slot.MappedData = nullptr;
        }
    }

    for (auto& [Buffer, Memory, MappedData] : s_Data->ColliderLineBuffers) {
        if (Memory != nullptr && MappedData) {
            Memory.unmapMemory();
            MappedData = nullptr;
        }

    }
    
    s_Data->Upscaler->Release();
    s_Data->UIRender.Shutdown();
    UIFontLibrary::Get().Shutdown();
    s_Data->SkinningSystem.Shutdown();
    s_Data->AnimationSystem.Shutdown();

    s_Data.reset();
    s_Data = nullptr;
}

void Renderer::RenderSceneEditor(const Ref<Scene>& scene, const Camera& camera, const float dt)
{
    KBR_TRACY_FUNCTION();

    RenderScene(
        scene,
        camera.GetViewMatrix(),
        camera.GetProjectionMatrix(),
        camera.GetPosition(),
        [&camera](const glm::vec3& lightDir, const std::function<glm::vec4(float)>& getCascadeSplits) {
            return camera.GetLightSpaceMatrices(lightDir, getCascadeSplits);
        },
        dt,
        camera.GetNearClip(),
        camera.GetFarClip());
}

void Renderer::RenderSceneRuntime(const Ref<Scene>& scene,
                                  const SceneCamera& mainCamera,
                                  const glm::mat4& mainCameraTransform,
                                  const float dt)
{
    KBR_TRACY_FUNCTION();

    const glm::vec3 camPos = mainCameraTransform[3];
    RenderScene(
        scene,
        mainCamera.GetViewMatrix(),
        mainCamera.GetProjectionMatrix(),
        camPos,
        [&mainCamera](const glm::vec3& lightDir, const std::function<glm::vec4(float)>& getCascadeSplits) {
            return mainCamera.GetLightSpaceMatrices(lightDir, getCascadeSplits);
        },
        dt,
        mainCamera.GetNearClip(),
        mainCamera.GetFarClip());
}

void Renderer::RenderScene(
    const Ref<Scene>& scene,
    const glm::mat4& view,
    const glm::mat4& projection,
    const glm::vec3& camPos,
    const CalcLightSpaceMatricesFunc& calculateLightSpaceMatricesFunc,
    const float dt,
    const float nearPlane,
    const float farPlane)
{
    KBR_TRACY_FUNCTION();
    KBR_FRAME_SCOPE(Profiling::FrameScope::SceneRenderQueue);

    KBRAssert(!s_Data->PendingScene.IsValid, "Scene has already been queued for rendering!");

    PendingSceneRender& pending = s_Data->PendingScene;
    pending = {};

    if (!scene)
        return;

    pending.Scene = scene;
    pending.View = view;
    pending.Projection = projection;
    pending.CameraPosition = camPos;
    pending.CalculateLightSpaceMatricesFunc = calculateLightSpaceMatricesFunc;
    pending.DeltaTime = dt;
    pending.NearPlane = nearPlane;
    pending.FarPlane = farPlane;
    pending.IsValid = true;
}

void Renderer::BuildRenderPacket(RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();
    KBR_FRAME_SCOPE(Profiling::FrameScope::SceneRenderQueue);

    std::scoped_lock lock{ s_FrameDataMutex };

    ApplyDeferredActions();

    PendingSceneRender pending = std::move(s_Data->PendingScene);
    s_Data->PendingScene = {};

    packet = RenderPacket{};

    if (!pending.IsValid || !pending.Scene)
        return;

    const Ref<Scene>& scene = pending.Scene;
    const glm::mat4& view = pending.View;
    const glm::mat4& projection = pending.Projection;
    const glm::vec3& camPos = pending.CameraPosition;
    const CalcLightSpaceMatricesFunc& calculateLightSpaceMatricesFunc = pending.CalculateLightSpaceMatricesFunc;
    const float dt = pending.DeltaTime;
    const float nearPlane = pending.NearPlane;
    const float farPlane = pending.FarPlane;

    UpdateEnvironment(*scene);
    CreateSkyboxResources();

    auto& context = VulkanContext::Get();
    packet.Scene = scene;
    packet.Particles = s_Data->ParticleSystem.GatherSpawnRequests(scene, pending.DeltaTime);
    packet.FrameSlot = context.GetCurrentFrameIndex();
    packet.FrameNumber = context.GetFrameCount();
    packet.TemporalIndex = packet.FrameNumber % RendererData::TemporalSequenceLength + 1;
    packet.RenderSize = s_Data->RenderSize;
    packet.OutputSize = s_Data->OutputSize;
    packet.View = view;
    packet.Projection = projection;
    packet.CameraPosition = camPos;
    packet.CameraRight = glm::normalize(glm::vec3(glm::inverse(view)[0]));
    packet.CameraUp = glm::normalize(glm::vec3(glm::inverse(view)[1]));
    packet.DeltaTime = dt;
    packet.NearPlane = nearPlane;
    packet.FarPlane = farPlane;
    packet.HasTemporalHistory = s_Data->HasTemporalHistory;

    RenderSettingsSnapshot& settings = packet.Settings;
    settings = GetRenderSettingsSnapshot();

    const UpscalerFrame upscalerFrame{
        .frameIndex = packet.FrameNumber,
        .jitterX = 0.0f,
        .jitterY = 0.0f,
        .deltaTime = packet.DeltaTime,
        .resetHistory = !packet.HasTemporalHistory
    };
    s_Data->Upscaler->BeginFrame(upscalerFrame);
    const glm::vec2 jitter = s_Data->Upscaler->GetJitterOffset();

    packet.PreviousView = packet.HasTemporalHistory ? s_Data->PreviousView : view;
    packet.PreviousProjection = packet.HasTemporalHistory ? s_Data->PreviousProjection : projection;
    packet.CurrentProjection = projection;
    packet.CurrentProjection[2][0] += 2.0f * jitter.x / packet.RenderSize.x;
    packet.CurrentProjection[2][1] += 2.0f * jitter.y / packet.RenderSize.y;

    s_Data->PreviousView = view;
    s_Data->PreviousProjection = projection;

    if (s_Data->LastRenderedScene != scene.get())
    {
        s_Data->AnimationSystem.Reset();
        s_Data->SkinningSystem.Reset();
        s_Data->LastRenderedScene = scene.get();
    }

    s_Data->AnimationSystem.BeginFrame(scene, packet.FrameSlot);
    s_Data->SkinningSystem.BeginFrame(scene, s_Data->AnimationSystem.GetSkinningSnapshot(), packet.FrameSlot);
    s_Data->GrassSystem.BeginFrame(scene, packet.DeltaTime);

    constexpr size_t frameArenaSize = 1024 * 256;       // 256 KB frame budget
    std::array<std::byte, frameArenaSize> frameArenaBuffer;
    std::pmr::monotonic_buffer_resource frameArena(frameArenaBuffer.data(), frameArenaBuffer.size());

    auto [allObjects, uniqueMaterials] =
        GetRenderObjectsAndUniqueMaterialsFromScene(*scene, &frameArena);

    packet.AllObjects.assign(allObjects.begin(), allObjects.end());
    packet.UniqueMaterials.insert(uniqueMaterials.begin(), uniqueMaterials.end());

    if (settings.DisplayPhysicsColliders)
    {
        const std::vector<LineVertex> colliderLines = GetColliderLineVerticesFromScene(*scene);
        packet.DebugLines.insert(packet.DebugLines.end(), colliderLines.begin(), colliderLines.end());
    }
    if (settings.DisplayAIPerception)
    {
        const std::vector<LineVertex> perceptionLines = GetAIPerceptionLineVerticesFromScene(*scene);
        packet.DebugLines.insert(packet.DebugLines.end(), perceptionLines.begin(), perceptionLines.end());
    }
    if (settings.DisplayMeshAABBs)
    {
        constexpr glm::vec3 debugAABBColor{ 0.1f, 0.9f, 1.0f };
        for (const RenderObject& renderObject : packet.AllObjects)
        {
            const glm::vec3 halfExtents = renderObject.WorldAABB.GetSize() * 0.5f;
            ColliderDebugHelpers::AddBoxLines(
                packet.DebugLines,
                glm::translate(glm::mat4(1.0f), renderObject.WorldAABB.GetCenter()),
                halfExtents,
                debugAABBColor);
        }
    }

    for (auto& renderObject : packet.AllObjects)
    {
        Ref<Kerberos::Material> material = renderObject.Material;
        if (material == nullptr)
            material = s_Data->MaterialRegistry.Get("DebugPink");

        const auto [previousIt, inserted] =
            s_Data->PreviousObjectTransforms.emplace(renderObject.EntityID, renderObject.Transform);
        renderObject.PreviousTransform = inserted ? renderObject.Transform : previousIt->second;
        previousIt->second = renderObject.Transform;

        UpdatePerObjectUniformBuffer(packet,
                                     renderObject.UBOIndex,
                                     renderObject.Transform,
                                     renderObject.PreviousTransform,
                                     *material,
                                     renderObject.EntityID);
    }

    if (!settings.UseFrustumCulling)
    {
        packet.VisibleObjects = packet.AllObjects;
    }
    else
    {
        Frustum frustum;
        if (settings.FreezeFrustum)
        {
            frustum = s_Data->FrozenFrustum;
        }
        else
        {
            frustum = Frustum::CreateFromViewProjection(packet.Projection * packet.View);
        }

        const std::pmr::vector<RenderObject> culled =
            FrustumCullRenderObjects(packet.AllObjects, frustum, &frameArena);
        packet.VisibleObjects.assign(culled.begin(), culled.end());

        s_Data->FrozenFrustum = frustum;
    }

    s_Data->AllObjectCount = static_cast<uint32_t>(packet.AllObjects.size());
    s_Data->VisibleObjectCount = static_cast<uint32_t>(packet.VisibleObjects.size());
    s_Data->CulledObjectCount = s_Data->AllObjectCount - s_Data->VisibleObjectCount;

    RenderStatistics& renderStatistics = packet.Statistics;
    renderStatistics = {};
    renderStatistics.RenderObjectCount = static_cast<uint32_t>(packet.VisibleObjects.size());
    renderStatistics.UniqueMaterialCount = static_cast<uint32_t>(uniqueMaterials.size());
    renderStatistics.ColliderLineVertexCount = static_cast<uint32_t>(packet.DebugLines.size());

    for (const auto& renderObject : packet.VisibleObjects)
    {
        if (!renderObject.Mesh)
            continue;

        const uint32_t vertexCount = static_cast<uint32_t>(renderObject.Mesh->GetVertices().size());
        const uint32_t indexCount = static_cast<uint32_t>(renderObject.Mesh->GetIndices().size());

        renderStatistics.VertexCount += vertexCount;
        renderStatistics.IndexCount += indexCount;
        renderStatistics.FaceCount += indexCount / 3;
    }
    renderStatistics.IsValid = true;
    packet.Statistics = renderStatistics;

    s_Data->MaterialRegistry.SyncWithCurrentMaterials(uniqueMaterials);
    s_Data->MaterialRegistry.ResolveAllMaterialIndices(s_Data->TextureManager);

    packet.Sunlight = scene->GetSunlight();
    const glm::vec3 sunDirection = NormalizeOr(packet.Sunlight.Direction, glm::vec3(0.0f, -1.0f, 0.0f));
    const float sunLux = packet.Sunlight.IsEnabled
        ? SanitizeNonNegative(packet.Sunlight.Intensity, "sun")
        : 0.0f;
    packet.Sunlight.Direction = sunDirection;
    packet.Sunlight.Intensity = sunLux;

    const auto getCascadeSplits = [](const float farPlane) -> glm::vec4 {
        return { farPlane / 25.0f, farPlane / 10.0f, farPlane / 2.0f, farPlane };
    };
    std::tie(packet.LightSpaceMatrices, packet.CascadeSplits) =
        calculateLightSpaceMatricesFunc(sunDirection, getCascadeSplits);

    packet.Lights = GetLightsFromScene(*scene);
    if (packet.Lights.size() > MaxLights)
    {
        static bool warnedAboutLightCount = false;
        if (!warnedAboutLightCount)
        {
            Log::CoreWarn("Scene has {} point/spot lights, but the GPU light buffer supports {}, extra lights are dropped.",
                          packet.Lights.size(), MaxLights);
            warnedAboutLightCount = true;
        }
        packet.Lights.resize(MaxLights);
    }
    packet.LightCount = static_cast<uint32_t>(packet.Lights.size());

    AssignOmniShadowCasters(packet);

    UpdateLights(packet);
    UpdateLightCullingData(packet);

    s_Data->SceneTime += packet.DeltaTime;
    packet.Time = s_Data->SceneTime;
    packet.GTAO = packet.Settings.GTAO;

    UpdateSceneUniformBuffers(packet);
    s_Data->LatestRenderStatistics = packet.Statistics;

    const glm::mat4 viewProjection = packet.Projection * packet.View;
    packet.UI = scene->GetUISystem().BuildDrawData(
        *scene, packet.OutputSize, viewProjection,
        [](const AssetHandle& handle) -> uint32_t
        {
            if (!handle.IsValid())
                return 0;

            const Ref<Texture2D> texture = AssetManager::GetAsset<Texture2D>(handle);
            if (!texture)
                return 0;

            return TextureManager::Pack(s_Data->TextureManager.GetTextureIndex(texture),
                                        DefaultSampler::LinearClamp);
        });

    packet.IsValid = true;
    s_Data->HasTemporalHistory = true;
}

void Renderer::UpdateParticles(const RenderPacket& packet,
                               const vk::raii::CommandBuffer& cmd,
                               const uint32_t frameIndex,
                               DescriptorAllocator& frameDescriptorAllocator)
{
    const ParticleFrameData particleFrameData{
        .ViewProj = packet.CurrentProjection * packet.View,
        .CameraUp = packet.CameraUp,
        .DeltaTime = packet.DeltaTime,
        .CameraRight = packet.CameraRight,
        .Time = packet.Time,
        .CameraPosition = packet.CameraPosition,
        .NearPlane = packet.NearPlane,
        .ViewportSize = packet.RenderSize,
        .FarPlane = packet.FarPlane,
        .ExposureScale = s_Data->GlobalLightingData.lightingParams.x
    };
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ParticlesSimulateBegin));
    s_Data->ParticleSystem.Update(packet.Particles,
                                  cmd,
                                  frameIndex,
                                  particleFrameData,
                                  frameDescriptorAllocator);
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ParticlesSimulateEnd));
}

void Renderer::RenderPrePass(const vk::raii::CommandBuffer& cmd,
                             const uint32_t frameIndex,
                             const RenderPacket& packet,
                             const uint32_t currentImage,
                             std::pmr::memory_resource* arena)
{
    const RenderObjectContainer& renderObjects = packet.VisibleObjects;

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::DepthPrePassBegin));

    /*const vk::ImageMemoryBarrier2 depthBarrier = {
        .srcStageMask = s_Data->HasTemporalHistory
                            ? vk::PipelineStageFlagBits2::eComputeShader
                            : vk::PipelineStageFlagBits2::eTopOfPipe,
        .srcAccessMask = s_Data->HasTemporalHistory ? vk::AccessFlagBits2::eShaderRead : vk::AccessFlags2{},
        .dstStageMask =
        vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        .dstAccessMask =
        vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .oldLayout = s_Data->HasTemporalHistory ? vk::ImageLayout::eShaderReadOnlyOptimal
                         : vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = s_Data->DepthImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };

    const vk::ImageMemoryBarrier2 normalBarrier = {
        .srcStageMask = s_Data->HasTemporalHistory ? vk::PipelineStageFlagBits2::eFragmentShader
                            : vk::PipelineStageFlagBits2::eTopOfPipe,
        .srcAccessMask = s_Data->HasTemporalHistory ? vk::AccessFlagBits2::eShaderRead : vk::AccessFlags2{},
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = s_Data->HasTemporalHistory ? vk::ImageLayout::eShaderReadOnlyOptimal
                         : vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = s_Data->NormalImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const vk::ImageMemoryBarrier2 motionBarrier = {
        .srcStageMask = s_Data->HasTemporalHistory ? vk::PipelineStageFlagBits2::eComputeShader
                            : vk::PipelineStageFlagBits2::eTopOfPipe,
        .srcAccessMask = s_Data->HasTemporalHistory ? vk::AccessFlagBits2::eShaderRead : vk::AccessFlags2{},
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = s_Data->HasTemporalHistory ? vk::ImageLayout::eShaderReadOnlyOptimal
                         : vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = s_Data->MotionImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };

    const std::array barriers = { depthBarrier, normalBarrier, motionBarrier };

    const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                                .pImageMemoryBarriers = barriers.data() };

    cmd.pipelineBarrier2(dependencyInfo);*/

    vk::RenderingAttachmentInfo depthAttachmentInfo{ .imageView = s_Data->DepthImage.ImageView,
                                                     .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
                                                     .loadOp = vk::AttachmentLoadOp::eClear,
                                                     .storeOp = vk::AttachmentStoreOp::eStore,
                                                     .clearValue = vk::ClearDepthStencilValue{ .depth = 1.0f,
                                                         .stencil = 0 } };

    vk::RenderingAttachmentInfo normalAttachmentInfo{ .imageView = s_Data->NormalImage.ImageView,
                                                      .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                      .loadOp = vk::AttachmentLoadOp::eClear,
                                                      .storeOp = vk::AttachmentStoreOp::eStore,
                                                      .clearValue = vk::ClearColorValue{
                                                          std::array{ 0.5f, 0.5f, 1.0f, 1.0f } } };
    vk::RenderingAttachmentInfo motionAttachmentInfo{ .imageView = s_Data->MotionImage.ImageView,
                                                      .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                      .loadOp = vk::AttachmentLoadOp::eClear,
                                                      .storeOp = vk::AttachmentStoreOp::eStore,
                                                      .clearValue = vk::ClearColorValue{
                                                          std::array{ 0.0f, 0.0f, 0.0f, 0.0f } } };
    const std::array colorAttachments = { normalAttachmentInfo, motionAttachmentInfo };

    const vk::Viewport viewport{ .x = 0.0f,
                                 .y = 0.0f,
                                 .width = packet.RenderSize.x,
                                 .height = packet.RenderSize.y,
                                 .minDepth = 0.0f,
                                 .maxDepth = 1.0f };

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = static_cast<uint32_t>(packet.RenderSize.x),
                                                         .height = static_cast<uint32_t>(packet.RenderSize.y) } };

    const vk::RenderingInfo depthPrePassRenderingInfo{ .renderArea = renderArea,
                                                       .layerCount = 1,
                                                       .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                                       .pColorAttachments = colorAttachments.data(),
                                                       .pDepthAttachment = &depthAttachmentInfo };

    //BeginRenderPassDebugLabel(cmd, "Depth Pre-Pass");
    cmd.beginRendering(depthPrePassRenderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    CasterBuckets buckets = BuildCasterBuckets(renderObjects, arena, false);

    // The depth pre-pass writes depth only, so front-to-back sorting was not worth it.
    // Keep the masked grouping so alpha-tested draws stay texture-coherent.
    SortMaskedCasters(buckets.Masked);

    const auto drawBucket = [&](const std::pmr::vector<const RenderObject*>& bucket)
    {
        for (const RenderObject* renderObject : bucket)
        {
            const uint32_t dynamicOffset = static_cast<uint32_t>(renderObject->UBOIndex * s_Data->DynamicAlignment);

            cmd.bindDescriptorSets(
                vk::PipelineBindPoint::eGraphics,
                *s_Data->PBRPipelineLayout,
                0,
                { s_Data->DescriptorSets[currentImage].scene, s_Data->TextureManager.GetGlobalDescriptorSet() },
                { dynamicOffset });

            RenderMesh(cmd, *renderObject);
        }
    };

    if (!buckets.Opaque.empty())
    {
        s_Data->DepthPrePassPipeline->Bind(cmd);
        drawBucket(buckets.Opaque);
    }

    if (!buckets.Masked.empty())
    {
        s_Data->DepthPrePassMaskedPipeline->Bind(cmd);
        drawBucket(buckets.Masked);
    }

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::DepthPrePassEnd));
}

void Renderer::RenderGTAO(const vk::raii::CommandBuffer& cmd,
                          const uint32_t frameIndex,
                          const uint32_t currentImage,
                          const RenderPacket& packet)
{
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::AmbientOcclusionPassBegin));

    if (packet.GTAOEnabledThisFrame) {
        const uint32_t groupX = (static_cast<uint32_t>(packet.RenderSize.x) + 7) / 8;
        const uint32_t groupY = (static_cast<uint32_t>(packet.RenderSize.y) + 7) / 8;

        {
            BeginRenderPassDebugLabel(cmd, "GTAO Compute Pass");
            KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "GTAO Compute Pass");

            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *s_Data->GTAOPipeline->GetVulkanPipeline());
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                   *s_Data->GTAOPipelineLayout,
                                   0,
                                   { s_Data->DescriptorSets[currentImage].gtao },
                                   {});

            cmd.dispatch(groupX, groupY, 1);

            EndRenderPassDebugLabel(cmd);
        }

        if (packet.Settings.UseBlurredGTAO) {
            // Cross-bilateral blur horizontal pass

            {
                const vk::ImageMemoryBarrier2 mainImageToShaderReadBarrier{
                    .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                    .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
                    .oldLayout = vk::ImageLayout::eGeneral,
                    .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                    .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .image = s_Data->GTAOImage.Image,
                    .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                          .baseMipLevel = 0,
                                          .levelCount = 1,
                                          .baseArrayLayer = 0,
                                          .layerCount = 1 }
                };

                const std::array barriers = { mainImageToShaderReadBarrier };
                const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                            .imageMemoryBarrierCount =
                                                            static_cast<uint32_t>(barriers.size()),
                                                            .pImageMemoryBarriers = barriers.data() };
                cmd.pipelineBarrier2(dependencyInfo);
            }

            CrossBilateralBlurConstants pushConstants;

            {
                BeginRenderPassDebugLabel(cmd, "GTAO Horizontal Blur");
                KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "GTAO Horizontal Blur");

                cmd.bindPipeline(vk::PipelineBindPoint::eCompute,
                                 *s_Data->CrossBilateralBlurPipeline->GetVulkanPipeline());
                cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                       *s_Data->CrossBilateralBlurPipelineLayout,
                                       0,
                                       { s_Data->DescriptorSets[currentImage].crossBilateralBlurHorizontal },
                                       {});

                pushConstants.inverseViewportSize = glm::vec2(1.0f) / packet.RenderSize;
                pushConstants.direction = { 1.0f, 0.0f };
                cmd.pushConstants<CrossBilateralBlurConstants>(
                    *s_Data->CrossBilateralBlurPipelineLayout, vk::ShaderStageFlagBits::eCompute, 0, { pushConstants });

                cmd.dispatch(groupX, groupY, 1);

                EndRenderPassDebugLabel(cmd);
            }

            // Cross-bilateral blur vertical pass

            BeginRenderPassDebugLabel(cmd, "GTAO Vertical Blur");
            KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "GTAO Vertical Blur");

            {
                // Transition scratch image to shader read and main image to general for compute shader write
                const vk::ImageMemoryBarrier2 mainImageToGeneralBarrier{
                    .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
                    .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                    .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                    .newLayout = vk::ImageLayout::eGeneral,
                    .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .image = s_Data->GTAOImage.Image,
                    .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                          .baseMipLevel = 0,
                                          .levelCount = 1,
                                          .baseArrayLayer = 0,
                                          .layerCount = 1 }
                };
                const vk::ImageMemoryBarrier2 scratchImageToShaderReadBarrier{
                    .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                    .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
                    .oldLayout = vk::ImageLayout::eGeneral,
                    .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                    .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                    .image = s_Data->GTAOScratchImage.Image,
                    .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                          .baseMipLevel = 0,
                                          .levelCount = 1,
                                          .baseArrayLayer = 0,
                                          .layerCount = 1 }
                };
                const std::array barriers = { mainImageToGeneralBarrier, scratchImageToShaderReadBarrier };
                const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                            .imageMemoryBarrierCount =
                                                            static_cast<uint32_t>(barriers.size()),
                                                            .pImageMemoryBarriers = barriers.data() };
                cmd.pipelineBarrier2(dependencyInfo);
            }

            cmd.bindPipeline(vk::PipelineBindPoint::eCompute,
                             *s_Data->CrossBilateralBlurPipeline->GetVulkanPipeline());
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                   *s_Data->CrossBilateralBlurPipelineLayout,
                                   0,
                                   { s_Data->DescriptorSets[currentImage].crossBilateralBlurVertical },
                                   {});

            pushConstants.direction = { 0.0f, 1.0f };
            cmd.pushConstants<CrossBilateralBlurConstants>(
                *s_Data->CrossBilateralBlurPipelineLayout, vk::ShaderStageFlagBits::eCompute, 0, { pushConstants });

            cmd.dispatch(groupX, groupY, 1);

            EndRenderPassDebugLabel(cmd);
        }

        s_Data->GTAOImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        s_Data->GTAOScratchImage.CurrentLayout =
            packet.Settings.UseBlurredGTAO ? vk::ImageLayout::eShaderReadOnlyOptimal : vk::ImageLayout::eUndefined;
    }
    else {
        // GTAO disabled (user toggle or RTAO owns the ambient term): fill the
        // AO image with neutral white so any shader that still samples it keeps
        // full ambient lighting. Doing this every frame also keeps the image's
        // tracked layout in sync with the render graph's transfer-dst write.
        constexpr vk::ClearColorValue clearNoAO{ std::array<float, 4>{ 1.0f, 0.0f, 0.0f, 0.0f } };
        constexpr std::array clearRanges = { vk::ImageSubresourceRange{ .aspectMask =
                                                                        vk::ImageAspectFlagBits::eColor,
                                                                        .baseMipLevel = 0,
                                                                        .levelCount = 1,
                                                                        .baseArrayLayer = 0,
                                                                        .layerCount = 1 } };
        cmd.clearColorImage(*s_Data->GTAOImage.Image, vk::ImageLayout::eTransferDstOptimal, clearNoAO, clearRanges);

        s_Data->GTAOImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    }

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::AmbientOcclusionPassEnd));

}

void Renderer::RenderLightCulling(const vk::raii::CommandBuffer& cmd,
                                  const uint32_t frameIndex,
                                  const uint32_t currentImage,
                                  const RenderPacket& packet)
{
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::LightCullingBegin));

    if (!packet.ClusteredLightingActiveThisFrame ||
        currentImage >= s_Data->StorageBuffers.size() ||
        s_Data->StorageBuffers[currentImage].ClusterCounters == nullptr ||
        s_Data->DescriptorSets[currentImage].lightCulling == nullptr ||
        s_Data->LightClusterPipeline == nullptr)
    {
        WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::LightCullingEnd));
        return;
    }

    const auto& counterBuffer = *s_Data->StorageBuffers[currentImage].ClusterCounters;
    const vk::Buffer counterVkBuffer = counterBuffer.GetBuffer();
    const vk::DeviceSize counterOffset = counterBuffer.GetOffset();

    // The previous use of this buffer is the reservation atomicAdd from the
    // compute pass, and vkCmdFillBuffer is a transfer operation.
    const vk::BufferMemoryBarrier2 toTransferBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .buffer = counterVkBuffer,
        .offset = counterOffset,
        .size = sizeof(uint32_t)
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .dependencyFlags = {},
                                            .bufferMemoryBarrierCount = 1,
                                            .pBufferMemoryBarriers = &toTransferBarrier });

    cmd.fillBuffer(counterVkBuffer, counterOffset, sizeof(uint32_t), 0);

    const vk::BufferMemoryBarrier2 toComputeBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .buffer = counterVkBuffer,
        .offset = counterOffset,
        .size = sizeof(uint32_t)
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{ .dependencyFlags = {},
                                            .bufferMemoryBarrierCount = 1,
                                            .pBufferMemoryBarriers = &toComputeBarrier });

    s_Data->LightClusterPipeline->Bind(cmd);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                           *s_Data->LightClusterPipelineLayout,
                           0,
                           *s_Data->DescriptorSets[currentImage].lightCulling,
                           {});

    const uint32_t tilesX = s_Data->SceneUniformData.clusterGridSize.x;
    const uint32_t tilesY = s_Data->SceneUniformData.clusterGridSize.y;
    if (tilesX > 0 && tilesY > 0)
    {
        // One 16x16 workgroup per screen tile, each group fills every depth
        // slice of its tile's clusters.
        cmd.dispatch(tilesX, tilesY, 1);
    }

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::LightCullingEnd));
}

void Renderer::RenderOpaque(const vk::raii::CommandBuffer& cmd,
                            const uint32_t frameIndex,
                            const RenderPacket& packet,
                            const uint32_t currentImage,
                            const vk::Viewport& viewport,
                            const vk::Rect2D renderArea)
{
    const RenderObjectContainer& renderObjects = packet.VisibleObjects;

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::OpaqueBegin));

    vk::RenderingAttachmentInfo colorAttachmentInfo{ .imageView = s_Data->ColorImage.ImageView,
                                                     .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                     .loadOp = vk::AttachmentLoadOp::eClear,
                                                     .storeOp = vk::AttachmentStoreOp::eStore,
                                                     .clearValue = vk::ClearColorValue{
                                                         std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    
    vk::RenderingAttachmentInfo pickingAttachmentInfo{ .imageView = s_Data->PickingImage.ImageView,
                                                       .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                       .loadOp = vk::AttachmentLoadOp::eClear,
                                                       .storeOp = vk::AttachmentStoreOp::eStore,
                                                       .clearValue = vk::ClearColorValue{ std::array{
                                                           std::numeric_limits<uint32_t>::max(), 0u, 0u, 0u } } };
    
    const std::array<vk::RenderingAttachmentInfo, 2> colorAttachments = { colorAttachmentInfo,
                                                                          pickingAttachmentInfo };
    
    vk::RenderingAttachmentInfo depthAttachmentInfo{
        .imageView = s_Data->DepthImage.ImageView,
        .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    
    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = &depthAttachmentInfo };
    
    //BeginRenderPassDebugLabel(cmd, "Opaque Pass");
    cmd.beginRendering(renderingInfo);
    
    cmd.setViewport(0, viewport);
    
    cmd.setScissor(0, renderArea);
    
    if (packet.Settings.DisplaySkybox && s_Data->Skybox.SkyboxMesh) {
        s_Data->SkyboxPipeline->Bind(cmd);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                               *s_Data->PBRPipelineLayout,
                               0,
                               *s_Data->DescriptorSets[currentImage].skybox,
                               { 0 });
    
        s_Data->Skybox.SkyboxMesh->Draw(cmd);
    }
    
    {
        if (packet.Settings.UseRayQueryBasedShadows && s_Data->PBRRayQueryShadowsPipeline) {
            const auto& pipeline = packet.Settings.UseRayQueryBasedSoftShadows
                                       ? s_Data->PBRRayQuerySoftShadowsPipeline
                                       : s_Data->PBRRayQueryShadowsPipeline;
            pipeline->Bind(cmd);
        }
        else {
            const auto& opaquePipeline =
                packet.Settings.UsePCF ? s_Data->PBROpaquePipelinePCF : s_Data->PBROpaquePipeline;
            opaquePipeline->Bind(cmd);
        }
    
        for (const auto& renderObject : renderObjects) {
            if (renderObject.Material != nullptr && renderObject.Material->IsTransparent())
                continue;
    
            uint32_t dynamicOffset = static_cast<uint32_t>(renderObject.UBOIndex * s_Data->DynamicAlignment);
    
            cmd.bindDescriptorSets(
                vk::PipelineBindPoint::eGraphics,
                *s_Data->PBRPipelineLayout,
                0,
                { s_Data->DescriptorSets[currentImage].scene, s_Data->TextureManager.GetGlobalDescriptorSet() },
                { dynamicOffset });
    
            RenderMesh(cmd, renderObject);
        }
    }
    
    if (packet.Settings.DisplayDebugNormals) {
        s_Data->NormalDebugPipeline->Bind(cmd);
    
        for (const auto& renderObject : renderObjects) {
            const uint32_t dynamicOffset = static_cast<uint32_t>(renderObject.UBOIndex * s_Data->DynamicAlignment);
    
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                                   *s_Data->PBRPipelineLayout,
                                   0,
                                   { s_Data->DescriptorSets[currentImage].scene },
                                   { dynamicOffset });
    
            RenderMesh(cmd, renderObject);
        }
    }
    
    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);
    
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::OpaqueEnd));
    
    Log::CoreTrace("Opaque pass done!");
}

void Renderer::RenderTransparent(const vk::raii::CommandBuffer& cmd,
                                 const uint32_t frameIndex,
                                 const RenderPacket& packet,
                                 const uint32_t currentImage,
                                 const vk::Viewport& viewport,
                                 const vk::Rect2D renderArea) 
{
    const RenderObjectContainer& renderObjects = packet.VisibleObjects;

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TransparentBegin));

    vk::RenderingAttachmentInfo accumulationAttachmentInfo{
        .imageView = s_Data->Transparency.AccumulationImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 0.0f } }
    };

    vk::RenderingAttachmentInfo revealageAttachmentInfo{ .imageView = s_Data->Transparency.RevealageImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                         .loadOp = vk::AttachmentLoadOp::eClear,
                                                         .storeOp = vk::AttachmentStoreOp::eStore,
                                                         .clearValue = vk::ClearColorValue{
                                                             std::array{ 1.0f, 1.0f, 1.0f, 1.0f } } };

    vk::RenderingAttachmentInfo distortionAttachmentInfo{
        .imageView = s_Data->Transparency.DistortionImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 0.0f } }
    };

    const std::array<vk::RenderingAttachmentInfo, 3> colorAttachments = { accumulationAttachmentInfo,
                                                                          revealageAttachmentInfo,
                                                                          distortionAttachmentInfo };

    vk::RenderingAttachmentInfo depthAttachmentInfo{
        .imageView = s_Data->DepthImage.ImageView,
        .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eDontCare,
    };

    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = &depthAttachmentInfo };

    //BeginRenderPassDebugLabel(cmd, "Transparent Pass");
    cmd.beginRendering(renderingInfo);

    cmd.setViewport(0, viewport);

    cmd.setScissor(0, renderArea);

    s_Data->Transparency.MainPipeline->Bind(cmd);

    for (const auto& renderObject : renderObjects) {
        if (renderObject.Material != nullptr && !renderObject.Material->IsTransparent())
            continue;

        // In the case of opaque objects, we want to render them with default magenta material,
        // but of course they shouldn't be rendered in the transparent pass, so we skip them here.
        if (renderObject.Material == nullptr)
            continue;

        uint32_t dynamicOffset = static_cast<uint32_t>(renderObject.UBOIndex * s_Data->DynamicAlignment);

        cmd.bindDescriptorSets(
            vk::PipelineBindPoint::eGraphics,
            *s_Data->PBRPipelineLayout,
            0,
            { s_Data->DescriptorSets[currentImage].scene, s_Data->TextureManager.GetGlobalDescriptorSet() },
            { dynamicOffset });

        RenderMesh(cmd, renderObject);
    }

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TransparentEnd));

    Log::CoreTrace("Transparent pass done!");
}

void Renderer::RenderDebugLines(const vk::raii::CommandBuffer& cmd,
                                const std::vector<LineVertex>& debugLineVertices,
                                const uint32_t currentImage,
                                const vk::Viewport& viewport,
                                const vk::Rect2D renderArea)
{
    if (debugLineVertices.empty())
    {
        return;
    }
    
    constexpr uint32_t maxVertexCount = ColliderDebugHelpers::ColliderDebugMaxVertices;
    const uint32_t vertexCount =
        std::min<uint32_t>(static_cast<uint32_t>(debugLineVertices.size()), maxVertexCount);

    if (vertexCount < 1)
        return;

    if (vertexCount < debugLineVertices.size()) {
        Log::CoreWarn(
            "Too many debug lines to render! Max: {}, Actual: {}", maxVertexCount, debugLineVertices.size());
    }

    const auto& lineBuffer = s_Data->ColliderLineBuffers[currentImage];
    std::memcpy(lineBuffer.MappedData, debugLineVertices.data(), sizeof(LineVertex) * vertexCount);

    vk::RenderingAttachmentInfo colorAttachmentInfo{
        .imageView = s_Data->ColorImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    vk::RenderingAttachmentInfo reactiveAttachmentInfo{
        .imageView = s_Data->ReactiveImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    vk::RenderingAttachmentInfo depthAttachmentInfo{
        .imageView = s_Data->DepthImage.ImageView,
        .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eDontCare,
    };

    const std::array colorAttachments = { colorAttachmentInfo, reactiveAttachmentInfo };

    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = &depthAttachmentInfo };

    //BeginRenderPassDebugLabel(cmd, "Collider Debug Pass");
    cmd.beginRendering(renderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    s_Data->ColliderLinesPipeline->Bind(cmd);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                           *s_Data->PBRPipelineLayout,
                           0,
                           { s_Data->DescriptorSets[currentImage].scene },
                           { 0 });
    cmd.bindVertexBuffers(0, *lineBuffer.Buffer, { 0 });
    cmd.draw(vertexCount, 1, 0, 0);

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);
}

void Renderer::ResolveTransparencyPass(const vk::raii::CommandBuffer& cmd, const uint32_t frameIndex, const uint32_t currentImage, const vk::Viewport& viewport, const vk::Rect2D renderArea) 
{
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TransparencyResolveBegin));
    
    const vk::RenderingAttachmentInfo colorAttachmentInfo{ .imageView = s_Data->ResolveImage.ImageView,
                                                     .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                     .loadOp = vk::AttachmentLoadOp::eClear,
                                                     .storeOp = vk::AttachmentStoreOp::eStore,
                                                     .clearValue = vk::ClearColorValue{
                                                         std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    const vk::RenderingAttachmentInfo bloomMaskAttachmentInfo{
        .imageView = s_Data->BloomMaskImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    const std::array colorAttachments = { colorAttachmentInfo, bloomMaskAttachmentInfo };
    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = nullptr };
    //BeginRenderPassDebugLabel(cmd, "Transparency Resolve Pass");
    cmd.beginRendering(renderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);
    
    s_Data->TransparencyResolvePipeline->Bind(cmd);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                           *s_Data->TransparencyResolvePipelineLayout,
                           0,
                           *s_Data->DescriptorSets[currentImage].resolve,
                           {});
    cmd.draw(3, 1, 0, 0);
    
    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);
    
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TransparencyResolveEnd));
    
    Log::CoreTrace("Transparency resolve pass done!");
}

void Renderer::RecordRenderPacket(const RenderPacket& packet, const vk::raii::CommandBuffer& cmd)
{
    KBR_TRACY_FUNCTION();

    std::scoped_lock lock{ s_FrameDataMutex };

    if (!packet.IsValid || !packet.Scene)
        return;

    auto& context = VulkanContext::Get();
    const uint32_t frameIndex = packet.FrameSlot;
    const uint32_t currentImage = frameIndex;

    DescriptorAllocator& frameDescriptorAllocator = *s_Data->FrameDescriptorAllocators[frameIndex];
    frameDescriptorAllocator.Reset();

    if (IsUsingAccelerationStructures())
    {
        // TODO: This should happen after animation and skinning passes, so that
        // the acceleration structures are built with the final vertex positions.
        s_Data->RayTracingCache.BuildAccelerationStructures(packet.Scene, cmd, frameIndex);

        const auto& tlas = s_Data->RayTracingCache.GetTLAS(frameIndex);
        const vk::WriteDescriptorSetAccelerationStructureKHR asInfo{ .accelerationStructureCount = 1,
                                                                     .pAccelerationStructures = &tlas };
        const std::vector asWrite = { vk::WriteDescriptorSet{
            .pNext = &asInfo,
            .dstSet = *s_Data->DescriptorSets[frameIndex].scene,
            .dstBinding = 7,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eAccelerationStructureKHR,
        } };
        context.GetDevice().updateDescriptorSets(asWrite, {});
    }

    constexpr size_t frameArenaSize = 1024 * 256;       // 256 KB frame budget
    std::array<std::byte, frameArenaSize> frameArenaBuffer;
    std::pmr::monotonic_buffer_resource frameArena(frameArenaBuffer.data(), frameArenaBuffer.size());

    ResolveGPUTimings(frameIndex);
    ResolvePipelineStatistics(frameIndex);

    ResetQueryPools(cmd, frameIndex);

    s_Data->GPUTimestampWritten[frameIndex].fill(false);

    cmd.beginQuery(s_Data->PipelineStatisticsQueryPools[frameIndex], 0, {});

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::FrameBegin));

    UpdateParticles(packet, cmd, frameIndex, frameDescriptorAllocator);

    CompileAndExecuteRenderGraph(
        packet, cmd, frameIndex, currentImage, &frameArena);

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::FrameEnd));
    WriteMissingGPUTimestamps(cmd, frameIndex);

    cmd.endQuery(s_Data->PipelineStatisticsQueryPools[frameIndex], 1);
}
void Renderer::CreateDefaultMaterials()
{
    s_Data->MaterialRegistry.Add("Gold",
                                 CreateRef<Material>("Gold", glm::vec4(1.0f, 0.765557f, 0.336057f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Copper", CreateRef<Material>("Copper", glm::vec4(0.955008f, 0.637427f, 0.538163f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Chromium", CreateRef<Material>("Chromium", glm::vec4(0.549585f, 0.556114f, 0.554256f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Nickel", CreateRef<Material>("Nickel", glm::vec4(0.659777f, 0.608679f, 0.525649f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Titanium", CreateRef<Material>("Titanium", glm::vec4(0.541931f, 0.496791f, 0.449419f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Cobalt", CreateRef<Material>("Cobalt", glm::vec4(0.662124f, 0.654864f, 0.633732f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add(
        "Platinum", CreateRef<Material>("Platinum", glm::vec4(0.672411f, 0.637331f, 0.585456f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add("White", CreateRef<Material>("White", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f), 1.0f, 0.0f));
    s_Data->MaterialRegistry.Add("Red", CreateRef<Material>("Red", glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add("Blue", CreateRef<Material>("Blue", glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add("Black", CreateRef<Material>("Black", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), 0.1f, 1.0f));
    s_Data->MaterialRegistry.Add("DebugPink",
                                 CreateRef<Material>("DebugPink", glm::vec4(1.0f, 0.0f, 1.0f, 1.0f), 1.0f, 0.1f));
    s_Data->MaterialRegistry.Add("Water", CreateRef<Material>("Water", glm::vec4(0.0f, 0.0f, 1.0f, 0.5f), 1.0f, 0.1f));
}

void Renderer::CreateResources()
{
    // The bundled Pisa cube is a relative HDR asset and acts as the engine
    // fallback when a scene has no EnvironmentComponent.
    s_Data->Skybox.DefaultSkyboxTexture =
        TextureCube::FromFile(EnginePaths::Assets() / "Textures/hdr/pisa_cube.ktx2");
    s_Data->Skybox.SkyboxTexture = s_Data->Skybox.DefaultSkyboxTexture;
    s_Data->Skybox.Intensity = DefaultEnvironmentIntensity;
    s_Data->Skybox.ShowSkybox = true;
    s_Data->Skybox.CurrentEnvironmentHandle = AssetHandle::Invalid();
    s_Data->Skybox.IsSkyboxDirty = true;

    CreateSkyboxResources();

    PrepareUniformBuffers();
    PrepareStorageBuffers();
    PrepareLightClusterBuffers();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr vk::DeviceSize colliderLineBufferSize = sizeof(LineVertex) * ColliderDebugHelpers::ColliderDebugMaxVertices;
    for (auto& [Buffer, Memory, MappedData] : s_Data->ColliderLineBuffers) {
        ::CreateBuffer(device,
                     colliderLineBufferSize,
                     vk::BufferUsageFlagBits::eVertexBuffer,
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
                     Buffer,
                     Memory);
        MappedData = Memory.mapMemory(0, colliderLineBufferSize);
    }

    constexpr vk::SemaphoreTypeCreateInfo timelineSemaphoreTypeInfo{ .semaphoreType = vk::SemaphoreType::eTimeline,
                                                                     .initialValue = 0 };
    const vk::SemaphoreCreateInfo timelineSemaphoreCreateInfo{ .pNext = &timelineSemaphoreTypeInfo };
    s_Data->MousePickingReadback.TimelineSemaphore = vk::raii::Semaphore(device, timelineSemaphoreCreateInfo);
    context.SetObjectDebugName(s_Data->MousePickingReadback.TimelineSemaphore, "Mouse Picking Timeline Semaphore");

    const auto& queueSelection = context.GetQueueSelection();
    const auto queueFamilyProperties = context.GetPhysicalDevice().getQueueFamilyProperties();

    s_Data->SupportsGPUTimestamps = false;
    if (queueSelection.Graphics.FamilyIndex < queueFamilyProperties.size()) {
        s_Data->SupportsGPUTimestamps = queueFamilyProperties[queueSelection.Graphics.FamilyIndex].timestampValidBits > 0;
    }

    s_Data->GPUTimestampPeriodNanoseconds = context.GetProperties().properties.limits.timestampPeriod;

    if (s_Data->SupportsGPUTimestamps) {
        s_Data->GPUTimestampQueryPools.clear();
        s_Data->GPUTimestampQueryPools.reserve(context.GetMaxFramesInFlight());

        constexpr vk::QueryPoolCreateInfo queryPoolInfo{ .flags = {}, // vk::QueryPoolCreateFlagBits::eResetKHR,
                                                         .queryType = vk::QueryType::eTimestamp,
                                                         .queryCount =
                                                             static_cast<uint32_t>(GPUTimestampQuery::Count) };

        context.Submit(VulkanContext::OperationType::Graphics, [&](const vk::raii::CommandBuffer& cmd) {
            for (uint32_t i = 0; i < context.GetMaxFramesInFlight(); ++i) {
                s_Data->GPUTimestampQueryPools.emplace_back(device, queryPoolInfo);
                context.SetObjectDebugName(s_Data->GPUTimestampQueryPools.back(),
                                           "Renderer GPU Timestamp Query Pool[" + std::to_string(i) + "]");
                // Reset query pool at the beginning so that we can immediately start using it without waiting for the
                // first render to reset it
                cmd.resetQueryPool(
                    s_Data->GPUTimestampQueryPools.back(), 0, static_cast<uint32_t>(GPUTimestampQuery::Count));
            }
        });
    }

    // TODO: Query from VulkanContext
    s_Data->SupportsPipelineStatistics = true;

    if (s_Data->SupportsPipelineStatistics) {
        s_Data->PipelineStatisticsQueryPools.clear();
        s_Data->PipelineStatisticsQueryPools.reserve(context.GetMaxFramesInFlight());

        constexpr vk::QueryPoolCreateInfo queryPoolInfo{
            .flags = {}, // vk::QueryPoolCreateFlagBits::eResetKHR,
            .queryType = vk::QueryType::ePipelineStatistics,
            .queryCount = 2,
            .pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eInputAssemblyVertices |
                                  vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives |
                                  vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations |
                                  vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations
        };

        s_Data->MeshPipelineStatisticsQueryPools.clear();
        // Task/mesh statistics flags are only valid when the mesh shader extension and its query feature are
        // enabled, so the pool is skipped on devices without mesh shaders (e.g. integrated GPUs).
        const bool supportsMeshPipelineStatistics = context.SupportsMeshShaders();
        if (supportsMeshPipelineStatistics) {
            s_Data->MeshPipelineStatisticsQueryPools.reserve(context.GetMaxFramesInFlight());
        }

        constexpr vk::QueryPoolCreateInfo meshQueryPoolInfo{
            .flags = {}, // vk::QueryPoolCreateFlagBits::eResetKHR,
            .queryType = vk::QueryType::ePipelineStatistics,
            .queryCount = 1,
            .pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eTaskShaderInvocationsEXT |
                                  vk::QueryPipelineStatisticFlagBits::eMeshShaderInvocationsEXT |
                                  vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations
        };

        context.Submit(VulkanContext::OperationType::Graphics, [&](const vk::raii::CommandBuffer& cmd) {
            for (uint32_t i = 0; i < context.GetMaxFramesInFlight(); ++i) {
                s_Data->PipelineStatisticsQueryPools.emplace_back(device, queryPoolInfo);
                context.SetObjectDebugName(s_Data->PipelineStatisticsQueryPools.back(),
                                           "Renderer Pipeline Statistics Query Pool[" + std::to_string(i) + "]");
                // Reset query pool at the beginning so that we can immediately start using it without waiting for the
                // first render to reset it
                cmd.resetQueryPool(s_Data->PipelineStatisticsQueryPools.back(), 0, 2);

                if (supportsMeshPipelineStatistics) {
                    s_Data->MeshPipelineStatisticsQueryPools.emplace_back(device, meshQueryPoolInfo);
                    context.SetObjectDebugName(
                        s_Data->MeshPipelineStatisticsQueryPools.back(),
                        "Renderer Mesh Pipeline Statistics Query Pool[" + std::to_string(i) + "]");
                    // Reset query pool at the beginning so that we can immediately start using it without waiting for
                    // the first render to reset it
                    cmd.resetQueryPool(s_Data->MeshPipelineStatisticsQueryPools.back(), 0, 1);
                }
            }
        });
    }

    // Create samplers
    {
        const vk::SamplerCreateInfo samplerInfo{ .magFilter = vk::Filter::eLinear,
                                                 .minFilter = vk::Filter::eLinear,
                                                 .mipmapMode = vk::SamplerMipmapMode::eLinear,
                                                 .addressModeU = vk::SamplerAddressMode::eRepeat,
                                                 .addressModeV = vk::SamplerAddressMode::eRepeat,
                                                 .addressModeW = vk::SamplerAddressMode::eRepeat,
                                                 .mipLodBias = 0.0f,
                                                 .anisotropyEnable = vk::True,
                                                 .maxAnisotropy = context.GetMaxAnisotropy(),
                                                 .compareEnable = vk::False,
                                                 .compareOp = vk::CompareOp::eAlways,
                                                 .minLod = 0.0f,
                                                 .maxLod = vk::LodClampNone,
                                                 .borderColor = vk::BorderColor::eIntOpaqueBlack,
                                                 .unnormalizedCoordinates = vk::False };
        s_Data->ColorSampler = vk::raii::Sampler{ device, samplerInfo };

        context.SetObjectDebugName(s_Data->ColorSampler, "Color Texture Sampler");

        const vk::SamplerCreateInfo shadowSamplerInfo{ .magFilter = vk::Filter::eLinear,
                                                       .minFilter = vk::Filter::eLinear,
                                                       .mipmapMode = vk::SamplerMipmapMode::eLinear,
                                                       .addressModeU = vk::SamplerAddressMode::eClampToBorder,
                                                       .addressModeV = vk::SamplerAddressMode::eClampToBorder,
                                                       .addressModeW = vk::SamplerAddressMode::eClampToBorder,
                                                       .mipLodBias = 0.0f,
                                                       .anisotropyEnable = vk::True,
                                                       .maxAnisotropy = context.GetMaxAnisotropy(),
                                                       .compareEnable = vk::True,
                                                       .compareOp = vk::CompareOp::eGreaterOrEqual, // eLessOrEqual,
                                                       .minLod = 0.0f,
                                                       .maxLod = 1.0f,
                                                       .borderColor = vk::BorderColor::eFloatOpaqueWhite,
                                                       .unnormalizedCoordinates = vk::False };
        s_Data->ShadowMapSampler = vk::raii::Sampler{ device, shadowSamplerInfo };

        context.SetObjectDebugName(s_Data->ShadowMapSampler, "Shadow Map Sampler");

        constexpr vk::SamplerCreateInfo pointShadowSamplerInfo{ .magFilter = vk::Filter::eLinear,
                                                                .minFilter = vk::Filter::eLinear,
                                                                .mipmapMode = vk::SamplerMipmapMode::eNearest,
                                                                .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                                                                .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                                                                .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                                                                .mipLodBias = 0.0f,
                                                                .anisotropyEnable = vk::False,
                                                                .maxAnisotropy = 1.0f,
                                                                .compareEnable = vk::True,
                                                                .compareOp = vk::CompareOp::eGreaterOrEqual,
                                                                .minLod = 0.0f,
                                                                .maxLod = 0.0f,
                                                                .borderColor = vk::BorderColor::eFloatOpaqueWhite,
                                                                .unnormalizedCoordinates = vk::False };
        s_Data->PointShadowSampler = vk::raii::Sampler{ device, pointShadowSamplerInfo };
        
        context.SetObjectDebugName(s_Data->PointShadowSampler, "Point Shadow Map Sampler");

        const vk::SamplerCreateInfo linearSamplerInfo{ .magFilter = vk::Filter::eLinear,
                                                       .minFilter = vk::Filter::eLinear,
                                                       .mipmapMode = vk::SamplerMipmapMode::eLinear,
                                                       .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                                                       .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                                                       .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                                                       .mipLodBias = 0.0f,
                                                       .anisotropyEnable = vk::False,
                                                       .maxAnisotropy = context.GetMaxAnisotropy(),
                                                       .compareEnable = vk::False,
                                                       .compareOp = vk::CompareOp::eAlways,
                                                       .minLod = 0.0f,
                                                       .maxLod = 0.0f,
                                                       .borderColor = vk::BorderColor::eIntOpaqueBlack,
                                                       .unnormalizedCoordinates = vk::False };
        s_Data->LinearSampler = vk::raii::Sampler{ device, linearSamplerInfo };

        context.SetObjectDebugName(s_Data->LinearSampler, "Linear Sampler");

        const vk::SamplerCreateInfo pointSamplerInfo{ .magFilter = vk::Filter::eNearest,
                                                      .minFilter = vk::Filter::eNearest,
                                                      .mipmapMode = vk::SamplerMipmapMode::eNearest,
                                                      .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                                                      .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                                                      .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                                                      .mipLodBias = 0.0f,
                                                      .anisotropyEnable = vk::False,
                                                      .maxAnisotropy = context.GetMaxAnisotropy(),
                                                      .compareEnable = vk::False,
                                                      .compareOp = vk::CompareOp::eAlways,
                                                      .minLod = 0.0f,
                                                      .maxLod = 0.0f,
                                                      .borderColor = vk::BorderColor::eIntOpaqueBlack,
                                                      .unnormalizedCoordinates = vk::False };
        s_Data->PointSampler = vk::raii::Sampler{ device, pointSamplerInfo };

        context.SetObjectDebugName(s_Data->PointSampler, "Point Sampler");
    }

    // Setup resources for GTAO
    {
        // Create storage image for gtao data
        s_Data->GTAOImage.Format = context.FindSupportedFormat({ vk::Format::eR8Unorm },
                                                               vk::ImageTiling::eOptimal,
                                                               vk::FormatFeatureFlagBits::eStorageImage |
                                                                   vk::FormatFeatureFlagBits::eSampledImage);
        s_Data->GTAOScratchImage.Format = s_Data->GTAOImage.Format;

        constexpr uint32_t gtaoImageWidth = 512;
        constexpr uint32_t gtaoImageHeight = 512;

        CreateGTAOImage(gtaoImageWidth, gtaoImageHeight);

        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Constants uniform buffer
                                            .binding = 0,
                                            .descriptorType = vk::DescriptorType::eUniformBuffer,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Depth texture
                                            .binding = 1,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Normal texture
                                            .binding = 2,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // AO storage image
                                            .binding = 3,
                                            .descriptorType = vk::DescriptorType::eStorageImage,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->DescriptorSetLayouts.gtao = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->DescriptorSetLayouts.gtao, "GTAO Descriptor Set Layout");

        const std::array setLayouts = { *s_Data->DescriptorSetLayouts.gtao };

        vk::PipelineLayoutCreateInfo gtaoPipelineLayoutInfo{ .setLayoutCount = static_cast<uint32_t>(setLayouts.size()),
                                                             .pSetLayouts = setLayouts.data(),
                                                             .pushConstantRangeCount = 0,
                                                             .pPushConstantRanges = nullptr };

        s_Data->GTAOPipelineLayout = vk::raii::PipelineLayout{ device, gtaoPipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->GTAOPipelineLayout, "GTAO Pipeline Layout");

        ComputePipelineSpecification gtaoPipelineSpec{};
        gtaoPipelineSpec.Name = "GTAO Pipeline";
        gtaoPipelineSpec.Shader = CreateRef<Shader>("gtao", "GTAO");
        gtaoPipelineSpec.PipelineLayout = *s_Data->GTAOPipelineLayout;

        s_Data->GTAOPipeline = CreateRef<ComputePipeline>(gtaoPipelineSpec);

        // Setting up the cross-bilateral blur resources for GTAO

        std::vector<vk::DescriptorSetLayoutBinding> blurBindings = {
            vk::DescriptorSetLayoutBinding{ // Input AO texture
                                            .binding = 0,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Depth texture
                                            .binding = 1,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Normal texture
                                            .binding = 2,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Output AO storage image
                                            .binding = 3,
                                            .descriptorType = vk::DescriptorType::eStorageImage,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                            .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo blurLayoutInfo{ .bindingCount =
                                                                    static_cast<uint32_t>(blurBindings.size()),
                                                                .pBindings = blurBindings.data() };

        s_Data->DescriptorSetLayouts.crossBilateralBlur = vk::raii::DescriptorSetLayout{ device, blurLayoutInfo };
        context.SetObjectDebugName(s_Data->DescriptorSetLayouts.crossBilateralBlur,
                                   "Cross-Bilateral Blur Descriptor Set Layout");

        const std::array blurSetLayouts = { *s_Data->DescriptorSetLayouts.crossBilateralBlur };

        constexpr vk::PushConstantRange blurPushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                                               .offset = 0,
                                                               .size = sizeof(CrossBilateralBlurConstants) };

        vk::PipelineLayoutCreateInfo blurPipelineLayoutInfo{ .setLayoutCount =
                                                                 static_cast<uint32_t>(blurSetLayouts.size()),
                                                             .pSetLayouts = blurSetLayouts.data(),
                                                             .pushConstantRangeCount = 1,
                                                             .pPushConstantRanges = &blurPushConstantRange };

        s_Data->CrossBilateralBlurPipelineLayout = vk::raii::PipelineLayout{ device, blurPipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->CrossBilateralBlurPipelineLayout, "Cross-Bilateral Blur Pipeline Layout");

        ComputePipelineSpecification blurPipelineSpec{};
        blurPipelineSpec.Name = "Cross-Bilateral Blur Pipeline";
        blurPipelineSpec.Shader = CreateRef<Shader>("spatial_cross_bilateral_blur", "Cross-Bilateral Blur");
        blurPipelineSpec.PipelineLayout = *s_Data->CrossBilateralBlurPipelineLayout;

        s_Data->CrossBilateralBlurPipeline = CreateRef<ComputePipeline>(blurPipelineSpec);
    }

    // Setup resources for light culling
    {
        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            { .binding = 0, .descriptorType = vk::DescriptorType::eUniformBuffer,       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eStorageBuffer,       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer,       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eStorageBuffer,       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4, .descriptorType = vk::DescriptorType::eStorageBuffer,       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute },
        };
        vk::DescriptorSetLayoutCreateInfo layoutInfo{
            .bindingCount = static_cast<uint32_t>(bindings.size()),
            .pBindings = bindings.data()
        };
        s_Data->DescriptorSetLayouts.cluster = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        
        vk::PipelineLayoutCreateInfo pipelineLayoutInfo{
            .setLayoutCount = 1,
            .pSetLayouts = &*s_Data->DescriptorSetLayouts.cluster
        };
        s_Data->LightClusterPipelineLayout = vk::raii::PipelineLayout{ device, pipelineLayoutInfo };
        
        ComputePipelineSpecification spec{};
        spec.Name = "Light Culling Pipeline";
        spec.Shader = CreateRef<Shader>("light_culling", "Light Culling");
        spec.PipelineLayout = *s_Data->LightClusterPipelineLayout;
        s_Data->LightClusterPipeline = CreateRef<ComputePipeline>(spec);
    }
    
    // Create the shadow map resources
    {
        // Create shadow map image
        s_Data->ShadowMap.Format = context.FindSupportedFormat({ vk::Format::eD32Sfloat },
                                                               vk::ImageTiling::eOptimal,
                                                               vk::FormatFeatureFlagBits::eDepthStencilAttachment |
                                                                   vk::FormatFeatureFlagBits::eSampledImage);

        constexpr uint32_t shadowMapMipLevels = 1;

        vk::ImageCreateInfo imageInfo{
            //.flags = vk::ImageCreateFlagBits::e2DArrayCompatible,
            .imageType = vk::ImageType::e2D,
            .format = s_Data->ShadowMap.Format,
            .extent = { .width = s_Data->ShadowMap.Size, .height = s_Data->ShadowMap.Size, .depth = 1 },
            .mipLevels = shadowMapMipLevels,
            .arrayLayers = ShadowMap::CascadeCount,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled,
        };

        s_Data->ShadowMap.Image = vk::raii::Image(device, imageInfo);

        const vk::MemoryRequirements memRequirements = s_Data->ShadowMap.Image.getMemoryRequirements();
        const vk::MemoryAllocateInfo allocInfo{
            .allocationSize = memRequirements.size,
            .memoryTypeIndex = FindMemoryType(memRequirements.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal)
        };

        s_Data->ShadowMap.ImageMemory = vk::raii::DeviceMemory(device, allocInfo);
        s_Data->ShadowMap.Image.bindMemory(*s_Data->ShadowMap.ImageMemory, 0);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->ShadowMap.Image)),
                                   vk::ObjectType::eImage,
                                   "Shadow Map Image");
        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->ShadowMap.ImageMemory)),
            vk::ObjectType::eDeviceMemory,
            "Shadow Map Image Memory");

        const vk::ImageViewCreateInfo readViewInfo{ .image = *s_Data->ShadowMap.Image,
                                                    .viewType = vk::ImageViewType::e2DArray,
                                                    .format = s_Data->ShadowMap.Format,
                                                    .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                                                          .baseMipLevel = 0,
                                                                          .levelCount = shadowMapMipLevels,
                                                                          .baseArrayLayer = 0,
                                                                          .layerCount = ShadowMap::CascadeCount } };

        s_Data->ShadowMap.ReadImageView = vk::raii::ImageView(device, readViewInfo);

        context.SetObjectDebugName(s_Data->ShadowMap.ReadImageView, "Shadow Map Image View");

        for (uint32_t i = 0; i < ShadowMap::CascadeCount; ++i) {
            const vk::ImageViewCreateInfo attachmentViewInfo{ .image = *s_Data->ShadowMap.Image,
                                                              .viewType = vk::ImageViewType::e2D,
                                                              .format = s_Data->ShadowMap.Format,
                                                              .subresourceRange = { .aspectMask =
                                                                                        vk::ImageAspectFlagBits::eDepth,
                                                                                    .baseMipLevel = 0,
                                                                                    .levelCount = shadowMapMipLevels,
                                                                                    .baseArrayLayer = i,
                                                                                    .layerCount = 1 } };
            s_Data->ShadowMap.WriteImageViews[i] = vk::raii::ImageView(device, attachmentViewInfo);
            context.SetObjectDebugName(s_Data->ShadowMap.WriteImageViews[i],
                                       "Shadow Map Write Image View [" + std::to_string(i) + "]");
        }
        
        // Create the point shadow resources
        s_Data->PointShadowMap.Enabled = context.SupportsCubeArrays();
        if (!s_Data->PointShadowMap.Enabled)
        {
            Log::CoreWarn("Point light shadows disabled: the device does not support cube-array images. "
                          "The scene-set cube-array binding uses the CSM shadow view as a placeholder.");
        }
        if (s_Data->PointShadowMap.Enabled)
        {
            s_Data->PointShadowMap.Format = context.FindSupportedFormat(
                { vk::Format::eD32Sfloat },
                vk::ImageTiling::eOptimal,
                vk::FormatFeatureFlagBits::eDepthStencilAttachment |
                vk::FormatFeatureFlagBits::eSampledImage);
        
            const vk::ImageCreateInfo pointShadowImageInfo{
                .flags = vk::ImageCreateFlagBits::eCubeCompatible,
                .imageType = vk::ImageType::e2D,
                .format = s_Data->PointShadowMap.Format,
                .extent = { .width = PointShadowMap::Size,
                            .height = PointShadowMap::Size,
                            .depth = 1 },
                .mipLevels = 1,
                .arrayLayers = PointShadowMap::LayerCount,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eOptimal,
                .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment |
                         vk::ImageUsageFlagBits::eSampled,
            };
        
            // Same memory allocation pattern as the CSM shadow map.
            s_Data->PointShadowMap.Image = vk::raii::Image(device, pointShadowImageInfo);

            const vk::MemoryRequirements omniShadowMemRequirements = s_Data->PointShadowMap.Image.getMemoryRequirements();
            const vk::MemoryAllocateInfo omniShadowAllocInfo{
                .allocationSize = omniShadowMemRequirements.size,
                .memoryTypeIndex = FindMemoryType(omniShadowMemRequirements.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal)
            };

            s_Data->PointShadowMap.ImageMemory = vk::raii::DeviceMemory(device, omniShadowAllocInfo);
            s_Data->PointShadowMap.Image.bindMemory(*s_Data->PointShadowMap.ImageMemory, 0);

            context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->PointShadowMap.Image)),
                                       vk::ObjectType::eImage,
                                       "Omni Shadow Map Image");
            context.SetObjectDebugName(
                reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->PointShadowMap.ImageMemory)),
                vk::ObjectType::eDeviceMemory,
                "Omni Shadow Map Image Memory");
        
            const vk::ImageViewCreateInfo pointShadowReadViewInfo{
                .image = *s_Data->PointShadowMap.Image,
                .viewType = vk::ImageViewType::eCubeArray,
                .format = s_Data->PointShadowMap.Format,
                .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                      .baseMipLevel = 0,
                                      .levelCount = 1,
                                      .baseArrayLayer = 0,
                                      .layerCount = PointShadowMap::LayerCount } };
            s_Data->PointShadowMap.ReadImageView = vk::raii::ImageView(device, pointShadowReadViewInfo);
        
            s_Data->PointShadowMap.FaceImageViews.clear();
            s_Data->PointShadowMap.FaceImageViews.reserve(PointShadowMap::LayerCount);
            for (uint32_t layer = 0; layer < PointShadowMap::LayerCount; ++layer)
            {
                const vk::ImageViewCreateInfo faceViewInfo{
                    .image = *s_Data->PointShadowMap.Image,
                    .viewType = vk::ImageViewType::e2D,
                    .format = s_Data->PointShadowMap.Format,
                    .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                          .baseMipLevel = 0,
                                          .levelCount = 1,
                                          .baseArrayLayer = layer,
                                          .layerCount = 1 } };
                s_Data->PointShadowMap.FaceImageViews.emplace_back(device, faceViewInfo);
                context.SetObjectDebugName(s_Data->PointShadowMap.FaceImageViews.back(),
                                           std::format("Omni Shadow Face View [{}]", layer));
            }
            
            context.Submit(VulkanContext::OperationType::Graphics, [&](const vk::raii::CommandBuffer& transitionCmd) {
                    constexpr vk::ImageSubresourceRange pointShadowRange{
                        .aspectMask = vk::ImageAspectFlagBits::eDepth,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                        .baseArrayLayer = 0,
                        .layerCount = PointShadowMap::LayerCount
                    };
                    context.TransitionImageLayout(
                        transitionCmd,
                        s_Data->PointShadowMap.Image,
                        vk::ImageLayout::eUndefined,
                        vk::ImageLayout::eShaderReadOnlyOptimal,
                        pointShadowRange,
                        vk::PipelineStageFlagBits2::eTopOfPipe,
                        vk::PipelineStageFlagBits2::eFragmentShader);
                });
            s_Data->PointShadowMap.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        }

        // We do this here, because the descriptors will use the shadow map image view,
        // but has to happen before we create the pipeline
        SetupDescriptors();

        // Create shadow map image layout transition
        /*context.TransitionImageLayout(shadowMapImage,
                                        vk::ImageLayout::eUndefined,
                                        vk::ImageLayout::eDepthStencilAttachmentOptimal,
                                        shadowMapMipLevels);*/

        constexpr vk::PushConstantRange pushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eVertex,
                                                           .offset = 0,
                                                           .size = sizeof(uint32_t) };

        const std::array<vk::DescriptorSetLayout, 2> shadowSetLayouts = {
            s_Data->DescriptorSetLayouts.scene, s_Data->TextureManager.GetGlobalDescriptorSetLayout()
        };
        vk::PipelineLayoutCreateInfo pipelineLayoutInfo{ .setLayoutCount = static_cast<uint32_t>(shadowSetLayouts.size()),
                                                         .pSetLayouts = shadowSetLayouts.data(),
                                                         .pushConstantRangeCount = 1,
                                                         .pPushConstantRanges = &pushConstantRange };

        s_Data->ShadowMap.PipelineLayout = vk::raii::PipelineLayout{ device, pipelineLayoutInfo };
        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkPipelineLayout>(*s_Data->ShadowMap.PipelineLayout)),
            vk::ObjectType::ePipelineLayout,
            "Shadow Map Pipeline Layout");

        // Create shader for shadow mapping
        // Ref<Shader> shadowMapShader = CreateRef<Shader>("shadowmap", "ShadowMap");
        Ref<Shader> shadowMapShader = CreateRef<Shader>("shadowmap_csm", "ShadowMapCSM");

        /*constexpr vk::VertexInputBindingDescription bindingDescription = { 0, sizeof(glm::vec3),
        vk::VertexInputRate::eVertex }; constexpr std::array attributeDescriptions = {
            vk::VertexInputAttributeDescription{.location = 0, .binding = 0, .format = vk::Format::eR32G32B32Sfloat,
        .offset = 0 }
        };
        vk::PipelineVertexInputStateCreateInfo vertexInputInfo{
            .vertexBindingDescriptionCount = 1,
            .pVertexBindingDescriptions = &bindingDescription,
            .vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescriptions.size()),
            .pVertexAttributeDescriptions = attributeDescriptions.data(),
        };*/

        std::vector shadowMapDynamicState = {
            vk::DynamicState::eViewport,
            vk::DynamicState::eScissor,
            vk::DynamicState::eDepthBias,
        };

        const auto bindingDesc = Vertex::GetBindingDescription();
        const auto attributeDescs = Vertex::GetAttributeDescriptions();

        GraphicsPipelineSpecification shadowPipelineSpec{};
        shadowPipelineSpec.Name = "Shadow Map Pipeline";
        shadowPipelineSpec.Shader = shadowMapShader;
        shadowPipelineSpec.PipelineLayout = *s_Data->ShadowMap.PipelineLayout;
        shadowPipelineSpec.BindingDescription = bindingDesc;
        shadowPipelineSpec.InputAttributeDescriptions = { attributeDescs.begin(), attributeDescs.end() };
        shadowPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        shadowPipelineSpec.CullMode = CullMode::Front;
        shadowPipelineSpec.EnableDepthClamp = true;
        shadowPipelineSpec.EnableDepthBias = true;
        shadowPipelineSpec.EnableDepthTest = true;
        shadowPipelineSpec.EnableDepthWrite = true;
        shadowPipelineSpec.DepthTestFunc = DepthTestFunc::LessOrEqual;
        shadowPipelineSpec.DepthAttachmentFormat = s_Data->ShadowMap.Format;
        shadowPipelineSpec.DynamicStates = shadowMapDynamicState;

        s_Data->ShadowMap.Pipeline = CreateAlphaTestPipelineVariant(shadowPipelineSpec, false);
        s_Data->ShadowMap.MaskedPipeline = CreateAlphaTestPipelineVariant(shadowPipelineSpec, true);
        
        // Omnishadows
        if (s_Data->PointShadowMap.Enabled)
        {
            constexpr vk::PushConstantRange omniPushRange{
                .stageFlags = vk::ShaderStageFlagBits::eVertex,
                .offset = 0,
                .size = sizeof(glm::mat4) };
            
            const std::array<vk::DescriptorSetLayout, 2> omniShadowSetLayouts = {
                s_Data->DescriptorSetLayouts.scene,
                s_Data->TextureManager.GetGlobalDescriptorSetLayout()
            };
            
            const vk::PipelineLayoutCreateInfo omniShadowLayoutInfo{
                .setLayoutCount = static_cast<uint32_t>(omniShadowSetLayouts.size()),
                .pSetLayouts = omniShadowSetLayouts.data(),
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &omniPushRange };
            s_Data->PointShadowMap.PipelineLayout = vk::raii::PipelineLayout{ device, omniShadowLayoutInfo };
            
            Ref<Shader> omniShadowShader = CreateRef<Shader>("shadowmap_omni", "OmniShadowMap");
            
            const auto omniShadowBindingDesc = Vertex::GetBindingDescription();
            const auto omniShadowAttributeDescs = Vertex::GetAttributeDescriptions();
            
            GraphicsPipelineSpecification omniShadowPipelineSpec{};
            omniShadowPipelineSpec.Name = "Omni Shadow Map Pipeline";
            omniShadowPipelineSpec.Shader = omniShadowShader;
            omniShadowPipelineSpec.PipelineLayout = *s_Data->PointShadowMap.PipelineLayout;
            omniShadowPipelineSpec.BindingDescription = omniShadowBindingDesc;
            omniShadowPipelineSpec.InputAttributeDescriptions = { omniShadowAttributeDescs.begin(), omniShadowAttributeDescs.end() };
            omniShadowPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
            omniShadowPipelineSpec.CullMode = CullMode::Front;
            omniShadowPipelineSpec.EnableDepthClamp = true;
            omniShadowPipelineSpec.EnableDepthBias = true;
            omniShadowPipelineSpec.EnableDepthTest = true;
            omniShadowPipelineSpec.EnableDepthWrite = true;
            omniShadowPipelineSpec.DepthTestFunc = DepthTestFunc::LessOrEqual;
            omniShadowPipelineSpec.DepthAttachmentFormat = s_Data->PointShadowMap.Format;
            omniShadowPipelineSpec.DynamicStates = shadowMapDynamicState;
            s_Data->PointShadowMap.Pipeline = CreateAlphaTestPipelineVariant(omniShadowPipelineSpec, false);
            s_Data->PointShadowMap.MaskedPipeline = CreateAlphaTestPipelineVariant(omniShadowPipelineSpec, true);
        }
    }

    std::vector commonDynamicStates = { vk::DynamicState::eViewport, vk::DynamicState::eScissor };

    // Create the opaque pipeline resources
    {
        s_Data->ColorImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16B16A16Sfloat, vk::Format::eR32G32B32A32Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend |
                vk::FormatFeatureFlagBits::eSampledImage);
        s_Data->PickingImage.Format = context.FindSupportedFormat({ vk::Format::eR32Uint },
                                                                  vk::ImageTiling::eOptimal,
                                                                  vk::FormatFeatureFlagBits::eColorAttachment |
                                                                      vk::FormatFeatureFlagBits::eTransferSrc);
        s_Data->MotionImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage);

        s_Data->ReactiveImage.Format = context.FindSupportedFormat(
            { vk::Format::eR8Unorm },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage);

        s_Data->ResolveImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16B16A16Sfloat, vk::Format::eR32G32B32A32Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage);

        s_Data->BloomMaskImage.Format = context.FindSupportedFormat({ vk::Format::eR8Unorm, vk::Format::eR16Unorm },
                                                                    vk::ImageTiling::eOptimal,
                                                                    vk::FormatFeatureFlagBits::eColorAttachment |
                                                                        vk::FormatFeatureFlagBits::eSampledImage);

        const uint32_t initialImageWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
        const uint32_t initialImageHeight = static_cast<uint32_t>(s_Data->RenderSize.y);
        constexpr uint32_t mipLevels = 1;

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->ResolveImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->ResolveImage.Image,
                    s_Data->ResolveImage.ImageMemory);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->ResolveImage.Image)),
                                   vk::ObjectType::eImage,
                                   "Resolve Image");

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->ResolveImage.ImageMemory)),
            vk::ObjectType::eDeviceMemory,
            "Resolve Image Memory");

        s_Data->ResolveImage.ImageView = CreateImageView(device,
                                                         s_Data->ResolveImage.Image,
                                                         s_Data->ResolveImage.Format,
                                                         vk::ImageAspectFlagBits::eColor,
                                                         mipLevels);
        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->ResolveImage.ImageView)),
            vk::ObjectType::eImageView,
            "Resolve Image View");

        CreateReactiveImage(initialImageWidth, initialImageHeight);

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->BloomMaskImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->BloomMaskImage.Image,
                    s_Data->BloomMaskImage.ImageMemory);
        context.SetObjectDebugName(s_Data->BloomMaskImage.Image, "Bloom Mask Image");
        context.SetObjectDebugName(s_Data->BloomMaskImage.ImageMemory, "Bloom Mask Image Memory");
        s_Data->BloomMaskImage.ImageView = CreateImageView(device,
                                                           s_Data->BloomMaskImage.Image,
                                                           s_Data->BloomMaskImage.Format,
                                                           vk::ImageAspectFlagBits::eColor,
                                                           mipLevels);
        context.SetObjectDebugName(s_Data->BloomMaskImage.ImageView, "Bloom Mask Image View");

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->ColorImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->ColorImage.Image,
                    s_Data->ColorImage.ImageMemory);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->ColorImage.Image)),
                                   vk::ObjectType::eImage,
                                   "Color Attachment Image");

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->ColorImage.ImageMemory)),
            vk::ObjectType::eDeviceMemory,
            "Color Attachment Image Memory");

        s_Data->ColorImage.ImageView = CreateImageView(
            device, s_Data->ColorImage.Image, s_Data->ColorImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->ColorImage.ImageView)),
                                   vk::ObjectType::eImageView,
                                   "Color Attachment Image View");

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->PickingImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->PickingImage.Image,
                    s_Data->PickingImage.ImageMemory);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->PickingImage.Image)),
                                   vk::ObjectType::eImage,
                                   "Picking Attachment Image");

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->PickingImage.ImageMemory)),
            vk::ObjectType::eDeviceMemory,
            "Picking Attachment Image Memory");

        s_Data->PickingImage.ImageView = CreateImageView(device,
                                                         s_Data->PickingImage.Image,
                                                         s_Data->PickingImage.Format,
                                                         vk::ImageAspectFlagBits::eColor,
                                                         mipLevels);

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->PickingImage.ImageView)),
            vk::ObjectType::eImageView,
            "Picking Attachment Image View");

        s_Data->DepthImage.Format = context.FindSupportedFormat({ vk::Format::eD32Sfloat },
                                                                vk::ImageTiling::eOptimal,
                                                                vk::FormatFeatureFlagBits::eDepthStencilAttachment |
                                                                    vk::FormatFeatureFlagBits::eSampledImage);

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->DepthImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->DepthImage.Image,
                    s_Data->DepthImage.ImageMemory);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->DepthImage.Image)),
                                   vk::ObjectType::eImage,
                                   "Depth Attachment Image");

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->DepthImage.ImageMemory)),
            vk::ObjectType::eDeviceMemory,
            "Depth Attachment Image Memory");

        s_Data->DepthImage.ImageView = CreateImageView(
            device, s_Data->DepthImage.Image, s_Data->DepthImage.Format, vk::ImageAspectFlagBits::eDepth, mipLevels);

        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->DepthImage.ImageView)),
                                   vk::ObjectType::eImageView,
                                   "Depth Attachment Image View");

        s_Data->NormalImage.Format = context.FindSupportedFormat({ vk::Format::eA2B10G10R10UnormPack32 },
                                                                 vk::ImageTiling::eOptimal,
                                                                 vk::FormatFeatureFlagBits::eColorAttachment |
                                                                     vk::FormatFeatureFlagBits::eSampledImage);

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->NormalImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->NormalImage.Image,
                    s_Data->NormalImage.ImageMemory);

        context.SetObjectDebugName(s_Data->NormalImage.Image, "Normal Attachment Image");
        context.SetObjectDebugName(s_Data->NormalImage.ImageMemory, "Normal Attachment Image Memory");

        s_Data->NormalImage.ImageView = CreateImageView(
            device, s_Data->NormalImage.Image, s_Data->NormalImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);

        context.SetObjectDebugName(s_Data->NormalImage.ImageView, "Normal Attachment Image View");

        CreateImage(device,
                    initialImageWidth,
                    initialImageHeight,
                    mipLevels,
                    vk::SampleCountFlagBits::e1,
                    s_Data->MotionImage.Format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    s_Data->MotionImage.Image,
                    s_Data->MotionImage.ImageMemory);

        context.SetObjectDebugName(s_Data->MotionImage.Image, "Motion Vector Image");
        context.SetObjectDebugName(s_Data->MotionImage.ImageMemory, "Motion Vector Image Memory");
        s_Data->MotionImage.ImageView = CreateImageView(
            device, s_Data->MotionImage.Image, s_Data->MotionImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
        context.SetObjectDebugName(s_Data->MotionImage.ImageView, "Motion Vector Image View");

        // This is called here, since the normal and depth image has to be valid for the descriptor writes
        SetupGTAODescriptors();

        const std::array<vk::DescriptorSetLayout, 2> setLayouts = {
            s_Data->DescriptorSetLayouts.scene, s_Data->TextureManager.GetGlobalDescriptorSetLayout()
        };

        vk::PipelineLayoutCreateInfo pipelineLayoutInfo{ .setLayoutCount = static_cast<uint32_t>(setLayouts.size()),
                                                         .pSetLayouts = setLayouts.data(),
                                                         .pushConstantRangeCount = 0,
                                                         .pPushConstantRanges = nullptr };

        s_Data->PBRPipelineLayout = vk::raii::PipelineLayout{ device, pipelineLayoutInfo };

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkPipelineLayout>(*s_Data->PBRPipelineLayout)),
            vk::ObjectType::ePipelineLayout,
            "PBR Pipeline Layout");

        const auto bindingDesc = Vertex::GetBindingDescription();
        const auto attributeDescs = Vertex::GetAttributeDescriptions();

        Ref<Shader> depthPrepassShader = CreateRef<Shader>("depthprepass", "Depth Pre-Pass");

        GraphicsPipelineSpecification depthPrepassPipelineSpec{};
        depthPrepassPipelineSpec.Name = "Depth Pre-Pass Pipeline";
        depthPrepassPipelineSpec.Shader = depthPrepassShader;
        depthPrepassPipelineSpec.PipelineLayout = *s_Data->PBRPipelineLayout;
        depthPrepassPipelineSpec.BindingDescription = bindingDesc;
        depthPrepassPipelineSpec.InputAttributeDescriptions = { attributeDescs.begin(), attributeDescs.end() };
        depthPrepassPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        depthPrepassPipelineSpec.CullMode = CullMode::Back;
        depthPrepassPipelineSpec.EnableDepthClamp = false;
        depthPrepassPipelineSpec.EnableDepthBias = false;
        depthPrepassPipelineSpec.EnableDepthTest = true;
        depthPrepassPipelineSpec.EnableDepthWrite = true;
        depthPrepassPipelineSpec.DepthTestFunc = DepthTestFunc::LessOrEqual;
        depthPrepassPipelineSpec.BlendModes = { BlendMode::None, BlendMode::None };
        depthPrepassPipelineSpec.ColorAttachmentFormats = { s_Data->NormalImage.Format, s_Data->MotionImage.Format };
        depthPrepassPipelineSpec.DepthAttachmentFormat = s_Data->DepthImage.Format;
        depthPrepassPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->DepthPrePassPipeline = CreateAlphaTestPipelineVariant(depthPrepassPipelineSpec, false);
        s_Data->DepthPrePassMaskedPipeline = CreateAlphaTestPipelineVariant(depthPrepassPipelineSpec, true);

        Ref<Shader> pbrShader = CreateRef<Shader>("pbrtextured", "PBR");

        uint32_t enablePCF = 0;
        vk::SpecializationMapEntry specializationMapEntry{ .constantID = 0, .offset = 0, .size = sizeof(uint32_t) };
        vk::SpecializationInfo specializationInfo{ .mapEntryCount = 1,
                                                   .pMapEntries = &specializationMapEntry,
                                                   .dataSize = sizeof(uint32_t),
                                                   .pData = &enablePCF };

        GraphicsPipelineSpecification opaquePipelineSpec{};
        opaquePipelineSpec.Name = "PBR Opaque Pipeline";
        opaquePipelineSpec.Shader = pbrShader;
        opaquePipelineSpec.PipelineLayout = *s_Data->PBRPipelineLayout;
        opaquePipelineSpec.BindingDescription = bindingDesc;
        opaquePipelineSpec.InputAttributeDescriptions = { attributeDescs.begin(), attributeDescs.end() };
        opaquePipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        opaquePipelineSpec.CullMode = CullMode::Back;
        opaquePipelineSpec.EnableDepthClamp = false;
        opaquePipelineSpec.EnableDepthBias = false;
        opaquePipelineSpec.EnableDepthTest = true;
        opaquePipelineSpec.EnableDepthWrite = true;
        opaquePipelineSpec.DepthTestFunc = DepthTestFunc::Equal;
        opaquePipelineSpec.BlendModes = { BlendMode::None, BlendMode::None };
        opaquePipelineSpec.ColorAttachmentFormats = { s_Data->ColorImage.Format, s_Data->PickingImage.Format };
        opaquePipelineSpec.DepthAttachmentFormat = s_Data->DepthImage.Format;
        opaquePipelineSpec.DynamicStates = commonDynamicStates;
        opaquePipelineSpec.SpecializationMapEntries = { { vk::ShaderStageFlagBits::eFragment, specializationInfo } };

        s_Data->PBROpaquePipeline = CreateRef<GraphicsPipeline>(opaquePipelineSpec);

        enablePCF = 1;
        opaquePipelineSpec.Name = "PBR Opaque Pipeline with PCF Shadows";
        s_Data->PBROpaquePipelinePCF = CreateRef<GraphicsPipeline>(opaquePipelineSpec);

        if (context.SupportsRayTracing()) {
            Ref<Shader> pbrRayQueryShadowsShader =
                CreateRef<Shader>("pbr_ray_query_shadows", "PBR Ray Query Shadows");

            uint32_t enableRayQuerySoftShadows = 0;
            vk::SpecializationMapEntry rayQuerySoftShadowsSpecializationMapEntry{ .constantID = 0,
                                                                                  .offset = 0,
                                                                                  .size = sizeof(uint32_t) };
            vk::SpecializationInfo rayQuerySoftShadowsSpecializationInfo{ .mapEntryCount = 1,
                                                                          .pMapEntries =
                                                                              &rayQuerySoftShadowsSpecializationMapEntry,
                                                                          .dataSize = sizeof(uint32_t),
                                                                          .pData = &enableRayQuerySoftShadows };

            opaquePipelineSpec.Name = "PBR Ray Query Shadows Pipeline";
            opaquePipelineSpec.Shader = pbrRayQueryShadowsShader;
            opaquePipelineSpec.SpecializationMapEntries = { { vk::ShaderStageFlagBits::eFragment,
                                                              rayQuerySoftShadowsSpecializationInfo } };
            s_Data->PBRRayQueryShadowsPipeline = CreateRef<GraphicsPipeline>(opaquePipelineSpec);

            enableRayQuerySoftShadows = 1;
            opaquePipelineSpec.Name = "PBR Ray Query Soft Shadows Pipeline";
            s_Data->PBRRayQuerySoftShadowsPipeline = CreateRef<GraphicsPipeline>(opaquePipelineSpec);
        }
        else {
            Log::CoreWarn("Ray query based shadows disabled: the device does not provide acceleration structures "
                          "and ray queries");
            s_Data->PBRRayQueryShadowsPipeline = nullptr;
            s_Data->PBRRayQuerySoftShadowsPipeline = nullptr;
            s_Data->UseRayQueryBasedShadows = false;
            s_Data->UseRayQueryBasedSoftShadows = false;
        }

        Ref<Shader> normalDebugShader = CreateRef<Shader>("normaldebug", "NormalDebug");

        opaquePipelineSpec.Name = "Normal Debug Pipeline";
        opaquePipelineSpec.Shader = normalDebugShader;
        opaquePipelineSpec.SpecializationMapEntries = {};
        s_Data->NormalDebugPipeline = CreateRef<GraphicsPipeline>(opaquePipelineSpec);

        Ref<Shader> colliderLinesShader = CreateRef<Shader>("collider_lines", "Collider Lines");
        const auto lineBindingDesc = LineVertex::GetBindingDescription();
        const auto lineAttributeDescs = LineVertex::GetAttributeDescriptions();

        GraphicsPipelineSpecification colliderPipelineSpec{};
        colliderPipelineSpec.Name = "Collider Lines Pipeline";
        colliderPipelineSpec.Shader = colliderLinesShader;
        colliderPipelineSpec.PipelineLayout = *s_Data->PBRPipelineLayout;
        colliderPipelineSpec.BindingDescription = lineBindingDesc;
        colliderPipelineSpec.InputAttributeDescriptions = { lineAttributeDescs.begin(), lineAttributeDescs.end() };
        colliderPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        colliderPipelineSpec.CullMode = CullMode::None;
        colliderPipelineSpec.EnableDepthClamp = false;
        colliderPipelineSpec.EnableDepthBias = false;
        colliderPipelineSpec.EnableDepthTest = true;
        colliderPipelineSpec.EnableDepthWrite = false;
        colliderPipelineSpec.DepthTestFunc = DepthTestFunc::LessOrEqual;
        colliderPipelineSpec.Topology = PrimitiveTopology::LineList;
        colliderPipelineSpec.BlendModes = { BlendMode::None, BlendMode::Additive };
        colliderPipelineSpec.ColorAttachmentFormats = { s_Data->ColorImage.Format, s_Data->ReactiveImage.Format };
        colliderPipelineSpec.DepthAttachmentFormat = s_Data->DepthImage.Format;
        colliderPipelineSpec.DynamicStates = commonDynamicStates;
        s_Data->ColliderLinesPipeline = CreateRef<GraphicsPipeline>(colliderPipelineSpec);

        Ref<Shader> skyboxShader = CreateRef<Shader>("skybox", "Skybox");

        GraphicsPipelineSpecification skyboxPipelineSpec{};
        skyboxPipelineSpec.Name = "Skybox Pipeline";
        skyboxPipelineSpec.Shader = skyboxShader;
        skyboxPipelineSpec.PipelineLayout = *s_Data->PBRPipelineLayout;
        skyboxPipelineSpec.BindingDescription = bindingDesc;
        skyboxPipelineSpec.InputAttributeDescriptions = { attributeDescs.begin(), attributeDescs.end() };
        skyboxPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        skyboxPipelineSpec.CullMode = CullMode::Front;
        skyboxPipelineSpec.EnableDepthClamp = false;
        skyboxPipelineSpec.EnableDepthBias = false;
        skyboxPipelineSpec.EnableDepthTest = true;
        skyboxPipelineSpec.EnableDepthWrite = false;
        skyboxPipelineSpec.DepthTestFunc = DepthTestFunc::LessOrEqual;
        skyboxPipelineSpec.BlendModes = { BlendMode::None, BlendMode::None };
        skyboxPipelineSpec.ColorAttachmentFormats = { s_Data->ColorImage.Format, s_Data->PickingImage.Format };
        skyboxPipelineSpec.DepthAttachmentFormat = s_Data->DepthImage.Format;
        skyboxPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->SkyboxPipeline = CreateRef<GraphicsPipeline>(skyboxPipelineSpec);
    }

    s_Data->AnimationSystem.Initialize(s_Data->PersistentDescriptorAllocator);
    s_Data->SkinningSystem.Initialize(s_Data->PersistentDescriptorAllocator,
                                      s_Data->AnimationSystem.GetSkinMatricesBufferHandles(),
                                      s_Data->AnimationSystem.GetSkinMatricesBufferSizes());

    s_Data->ParticleSystem.Initialize(s_Data->ColorImage.Format,
                                      s_Data->DepthImage.Format,
                                      s_Data->ReactiveImage.Format,
                                      s_Data->DepthImage.ImageView,
                                      s_Data->PersistentDescriptorAllocator);
    s_Data->GrassSystem.Init(s_Data->PersistentDescriptorAllocator);

    // Create transparent pipeline resources
    {
        s_Data->Transparency.AccumulationImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16B16A16Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend |
                vk::FormatFeatureFlagBits::eSampledImage);

        s_Data->Transparency.RevealageImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16Unorm, vk::Format::eR8Unorm },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend |
                vk::FormatFeatureFlagBits::eSampledImage);

        s_Data->Transparency.DistortionImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend |
                vk::FormatFeatureFlagBits::eSampledImage);

        const uint32_t initialImageWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
        const uint32_t initialImageHeight = static_cast<uint32_t>(s_Data->RenderSize.y);

        CreateTransparencyResources(initialImageWidth, initialImageHeight);

        const auto bindingDesc = Vertex::GetBindingDescription();
        const auto attributeDescs = Vertex::GetAttributeDescriptions();

        Ref<Shader> wboitShader = CreateRef<Shader>("transparent", "Weighted-Blended OIT");

        GraphicsPipelineSpecification transparentPipelineSpec{};
        transparentPipelineSpec.Name = "PBR Transparent Pipeline";
        transparentPipelineSpec.Shader = wboitShader;
        transparentPipelineSpec.PipelineLayout = *s_Data->PBRPipelineLayout;
        transparentPipelineSpec.BindingDescription = bindingDesc;
        transparentPipelineSpec.InputAttributeDescriptions = { attributeDescs.begin(), attributeDescs.end() };
        transparentPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        transparentPipelineSpec.CullMode = CullMode::None;
        transparentPipelineSpec.EnableDepthClamp = false;
        transparentPipelineSpec.EnableDepthBias = false;
        transparentPipelineSpec.EnableDepthTest = true;
        transparentPipelineSpec.EnableDepthWrite = false;
        transparentPipelineSpec.DepthTestFunc = DepthTestFunc::Less;
        transparentPipelineSpec.BlendModes = { BlendMode::Additive, BlendMode::Multiplicative, BlendMode::Additive };
        transparentPipelineSpec.ColorAttachmentFormats = { s_Data->Transparency.AccumulationImage.Format,
                                                           s_Data->Transparency.RevealageImage.Format,
                                                           s_Data->Transparency.DistortionImage.Format };
        transparentPipelineSpec.DepthAttachmentFormat = s_Data->DepthImage.Format;
        transparentPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->Transparency.MainPipeline = CreateRef<GraphicsPipeline>(transparentPipelineSpec);
    }

    // Has to be created before setting up transparency descriptors, since currently the resolve pass does the
    // tonemapping
    CreateBloomResources(static_cast<uint32_t>(s_Data->RenderSize.x), static_cast<uint32_t>(s_Data->RenderSize.y));

    SetupTransparencyDescriptors();

    SetupBloomDescriptors();

    // Create composite pipeline resources
    {
        const std::array setLayouts = { *s_Data->DescriptorSetLayouts.composite };

        vk::PipelineLayoutCreateInfo compositePipelineLayoutInfo{ .setLayoutCount =
                                                                      static_cast<uint32_t>(setLayouts.size()),
                                                                  .pSetLayouts = setLayouts.data(),
                                                                  .pushConstantRangeCount = 0,
                                                                  .pPushConstantRanges = nullptr };

        s_Data->TransparencyResolvePipelineLayout = vk::raii::PipelineLayout{ device, compositePipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->TransparencyResolvePipelineLayout, "Transparency Resolve Pipeline Layout");

        Ref<Shader> compositeShader = CreateRef<Shader>("transparency_resolve", "Transparency Resolve");

        GraphicsPipelineSpecification compositePipelineSpec{};
        compositePipelineSpec.Name = "Transparency Resolve Pipeline";
        compositePipelineSpec.Shader = compositeShader;
        compositePipelineSpec.PipelineLayout = *s_Data->TransparencyResolvePipelineLayout;
        compositePipelineSpec.BindingDescription = {};
        compositePipelineSpec.InputAttributeDescriptions = {};
        compositePipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        compositePipelineSpec.CullMode = CullMode::None;
        compositePipelineSpec.EnableDepthClamp = false;
        compositePipelineSpec.EnableDepthBias = false;
        compositePipelineSpec.EnableDepthTest = false;
        compositePipelineSpec.EnableDepthWrite = false;
        compositePipelineSpec.BlendModes = { BlendMode::None, BlendMode::None };
        compositePipelineSpec.ColorAttachmentFormats = { s_Data->ResolveImage.Format, s_Data->BloomMaskImage.Format };
        compositePipelineSpec.DepthAttachmentFormat = std::nullopt;
        compositePipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->TransparencyResolvePipeline = CreateRef<GraphicsPipeline>(compositePipelineSpec);
    }

    // Create tonemapping resolve pipeline resources
    {
        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Scene color
                                            .binding = 0,
                                            .descriptorType = vk::DescriptorType::eSampledImage,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Linear sampler
                                            .binding = 1,
                                            .descriptorType = vk::DescriptorType::eSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Bloom texture
                                            .binding = 2,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Global lighting buffer
                                            .binding = 3,
                                            .descriptorType = vk::DescriptorType::eUniformBuffer,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->DescriptorSetLayouts.tonemappingResolve = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->DescriptorSetLayouts.tonemappingResolve,
                                   "Tonemapping Resolve Descriptor Set Layout");

        const std::array setLayouts = { *s_Data->DescriptorSetLayouts.tonemappingResolve };

        constexpr vk::PushConstantRange tonemappingPushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                                                      .offset = 0,
                                                                      .size = sizeof(TonemappingResolvePushConstants) };

        vk::PipelineLayoutCreateInfo tonemappingPipelineLayoutInfo{ .setLayoutCount =
                                                                        static_cast<uint32_t>(setLayouts.size()),
                                                                    .pSetLayouts = setLayouts.data(),
                                                                    .pushConstantRangeCount = 1,
                                                                    .pPushConstantRanges =
                                                                        &tonemappingPushConstantRange };

        s_Data->TonemappingResolvePipelineLayout = vk::raii::PipelineLayout{ device, tonemappingPipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->TonemappingResolvePipelineLayout, "Tonemapping Resolve Pipeline Layout");

        Ref<Shader> tonemappingShader = CreateRef<Shader>("tonemapping_resolve", "Tonemapping Resolve");

        GraphicsPipelineSpecification tonemappingPipelineSpec{};
        tonemappingPipelineSpec.Name = "Tonemapping Resolve Pipeline";
        tonemappingPipelineSpec.Shader = tonemappingShader;
        tonemappingPipelineSpec.PipelineLayout = *s_Data->TonemappingResolvePipelineLayout;
        tonemappingPipelineSpec.BindingDescription = {};
        tonemappingPipelineSpec.InputAttributeDescriptions = {};
        tonemappingPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        tonemappingPipelineSpec.CullMode = CullMode::None;
        tonemappingPipelineSpec.EnableDepthClamp = false;
        tonemappingPipelineSpec.EnableDepthBias = false;
        tonemappingPipelineSpec.EnableDepthTest = false;
        tonemappingPipelineSpec.EnableDepthWrite = false;
        tonemappingPipelineSpec.BlendModes = { BlendMode::None };
        tonemappingPipelineSpec.ColorAttachmentFormats = { s_Data->ResolveImage.Format };
        tonemappingPipelineSpec.DepthAttachmentFormat = std::nullopt;
        tonemappingPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->TonemappingResolvePipeline = CreateRef<GraphicsPipeline>(tonemappingPipelineSpec);
    }

    // Create fxaa pipeline resources
    {
        const uint32_t initialImageWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
        const uint32_t initialImageHeight = static_cast<uint32_t>(s_Data->RenderSize.y);

        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Scene color with Luma
                                            .binding = 0,
                                            .descriptorType = vk::DescriptorType::eSampledImage,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Linear sampler
                                            .binding = 1,
                                            .descriptorType = vk::DescriptorType::eSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Bloom texture
                                            .binding = 2,
                                            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Global lighting buffer
                                            .binding = 3,
                                            .descriptorType = vk::DescriptorType::eUniformBuffer,
                                            .descriptorCount = 1,
                                            .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                            .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->DescriptorSetLayouts.fxaa = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->DescriptorSetLayouts.fxaa, "FXAA Descriptor Set Layout");

        const std::array setLayouts = { *s_Data->DescriptorSetLayouts.fxaa };

        constexpr vk::PushConstantRange fxaaPushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eFragment,
                                                               .offset = 0,
                                                               .size = sizeof(FXAAPushConstants) };

        vk::PipelineLayoutCreateInfo fxaaPipelineLayoutInfo{ .setLayoutCount = static_cast<uint32_t>(setLayouts.size()),
                                                             .pSetLayouts = setLayouts.data(),
                                                             .pushConstantRangeCount = 1,
                                                             .pPushConstantRanges = &fxaaPushConstantRange };

        s_Data->FXAAPipelineLayout = vk::raii::PipelineLayout{ device, fxaaPipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->FXAAPipelineLayout, "FXAA Pipeline Layout");

        s_Data->CompositeImage.Format = context.FindSupportedFormat(
            { vk::Format::eR16G16B16A16Sfloat, vk::Format::eR32G32B32A32Sfloat },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage |
                vk::FormatFeatureFlagBits::eStorageImage);
        s_Data->OutputImage.Format = s_Data->CompositeImage.Format;

        // Sanity check
        KBRAssert(s_Data->CompositeImage.Format == s_Data->ResolveImage.Format,
                        "FXAA composite image format does not match resolve image format!");

        CreateFXAAImage(initialImageWidth, initialImageHeight);
        CreateOutputImage(static_cast<uint32_t>(s_Data->OutputSize.x),
                          static_cast<uint32_t>(s_Data->OutputSize.y));
        CreateFinalImage(static_cast<uint32_t>(s_Data->OutputSize.x),
                         static_cast<uint32_t>(s_Data->OutputSize.y));
        SetupTonemappingResolveDescriptors();
        SetupFXAADescriptors();

        Ref<Shader> fxaaShader = CreateRef<Shader>("fxaa", "FXAA");

        GraphicsPipelineSpecification fxaaPipelineSpec{};
        fxaaPipelineSpec.Name = "FXAA Pipeline";
        fxaaPipelineSpec.Shader = fxaaShader;
        fxaaPipelineSpec.PipelineLayout = *s_Data->FXAAPipelineLayout;
        fxaaPipelineSpec.BindingDescription = {};
        fxaaPipelineSpec.InputAttributeDescriptions = {};
        fxaaPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        fxaaPipelineSpec.CullMode = CullMode::None;
        fxaaPipelineSpec.EnableDepthClamp = false;
        fxaaPipelineSpec.EnableDepthBias = false;
        fxaaPipelineSpec.EnableDepthTest = false;
        fxaaPipelineSpec.EnableDepthWrite = false;
        fxaaPipelineSpec.BlendModes = { BlendMode::None };
        fxaaPipelineSpec.ColorAttachmentFormats = { s_Data->CompositeImage.Format };
        fxaaPipelineSpec.DepthAttachmentFormat = std::nullopt;
        fxaaPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->FXAAPipeline = CreateRef<GraphicsPipeline>(fxaaPipelineSpec);

        Ref<Shader> noopPostProcessShader = CreateRef<Shader>("noop_post_process", "No-op Post Process");

        GraphicsPipelineSpecification noopPostProcessPipelineSpec{};
        noopPostProcessPipelineSpec.Name = "No-op Post Process Pipeline";
        noopPostProcessPipelineSpec.Shader = noopPostProcessShader;
        noopPostProcessPipelineSpec.PipelineLayout = *s_Data->FXAAPipelineLayout;
        noopPostProcessPipelineSpec.BindingDescription = {};
        noopPostProcessPipelineSpec.InputAttributeDescriptions = {};
        noopPostProcessPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        noopPostProcessPipelineSpec.CullMode = CullMode::None;
        noopPostProcessPipelineSpec.EnableDepthClamp = false;
        noopPostProcessPipelineSpec.EnableDepthBias = false;
        noopPostProcessPipelineSpec.EnableDepthTest = false;
        noopPostProcessPipelineSpec.EnableDepthWrite = false;
        noopPostProcessPipelineSpec.BlendModes = { BlendMode::None };
        noopPostProcessPipelineSpec.ColorAttachmentFormats = { s_Data->CompositeImage.Format };
        noopPostProcessPipelineSpec.DepthAttachmentFormat = std::nullopt;
        noopPostProcessPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->NoopPostProcessPipeline = CreateRef<GraphicsPipeline>(noopPostProcessPipelineSpec);
    }

    // Create SMAA resources
    {
        CreateSMAATextures();

        s_Data->SMAAResources.EdgesImage.Format = context.FindSupportedFormat(
            { vk::Format::eR8G8Unorm },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage);
        s_Data->SMAAResources.BlendImage.Format = context.FindSupportedFormat(
            { vk::Format::eR8G8B8A8Unorm },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eSampledImage);

        const uint32_t initialImageWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
        const uint32_t initialImageHeight = static_cast<uint32_t>(s_Data->RenderSize.y);

        CreateSMAADescriptorSetAndPipelineLayouts();
        CreateSMAAImages(initialImageWidth, initialImageHeight);
        SetupSMAADescriptors();

        GraphicsPipelineSpecification smaaEdgeDetectionPipelineSpec{};
        smaaEdgeDetectionPipelineSpec.Name = "SMAA Edge Detection Pipeline";
        smaaEdgeDetectionPipelineSpec.Shader = CreateRef<Shader>("smaa_edge", "SMAA Edge Detection");
        smaaEdgeDetectionPipelineSpec.PipelineLayout = *s_Data->SMAAResources.EdgeDetectionPipelineLayout;
        smaaEdgeDetectionPipelineSpec.BindingDescription = {};
        smaaEdgeDetectionPipelineSpec.InputAttributeDescriptions = {};
        smaaEdgeDetectionPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        smaaEdgeDetectionPipelineSpec.CullMode = CullMode::None;
        smaaEdgeDetectionPipelineSpec.EnableDepthClamp = false;
        smaaEdgeDetectionPipelineSpec.EnableDepthBias = false;
        smaaEdgeDetectionPipelineSpec.EnableDepthTest = false;
        smaaEdgeDetectionPipelineSpec.EnableDepthWrite = false;
        smaaEdgeDetectionPipelineSpec.BlendModes = { BlendMode::None };
        smaaEdgeDetectionPipelineSpec.ColorAttachmentFormats = { s_Data->SMAAResources.EdgesImage.Format };
        smaaEdgeDetectionPipelineSpec.DepthAttachmentFormat = std::nullopt;
        smaaEdgeDetectionPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->SMAAResources.EdgeDetectionPipeline = CreateRef<GraphicsPipeline>(smaaEdgeDetectionPipelineSpec);

        GraphicsPipelineSpecification smaaBlendWeightPipelineSpec{};
        smaaBlendWeightPipelineSpec.Name = "SMAA Blend Weight Pipeline";
        smaaBlendWeightPipelineSpec.Shader = CreateRef<Shader>("smaa_weights", "SMAA Blend Weights");
        smaaBlendWeightPipelineSpec.PipelineLayout = *s_Data->SMAAResources.BlendWeightPipelineLayout;
        smaaBlendWeightPipelineSpec.BindingDescription = {};
        smaaBlendWeightPipelineSpec.InputAttributeDescriptions = {};
        smaaBlendWeightPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        smaaBlendWeightPipelineSpec.CullMode = CullMode::None;
        smaaBlendWeightPipelineSpec.EnableDepthClamp = false;
        smaaBlendWeightPipelineSpec.EnableDepthBias = false;
        smaaBlendWeightPipelineSpec.EnableDepthTest = false;
        smaaBlendWeightPipelineSpec.EnableDepthWrite = false;
        smaaBlendWeightPipelineSpec.BlendModes = { BlendMode::None };
        smaaBlendWeightPipelineSpec.ColorAttachmentFormats = { s_Data->SMAAResources.BlendImage.Format };
        smaaBlendWeightPipelineSpec.DepthAttachmentFormat = std::nullopt;
        smaaBlendWeightPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->SMAAResources.BlendWeightPipeline = CreateRef<GraphicsPipeline>(smaaBlendWeightPipelineSpec);

        GraphicsPipelineSpecification smaaNeighbourhoodBlendPipelineSpec{};
        smaaNeighbourhoodBlendPipelineSpec.Name = "SMAA Neighbourhood Blend Pipeline";
        smaaNeighbourhoodBlendPipelineSpec.Shader =
            CreateRef<Shader>("smaa_neighbourhood_blend", "SMAA Neighbourhood Blend");
        smaaNeighbourhoodBlendPipelineSpec.PipelineLayout = *s_Data->SMAAResources.NeighborhoodBlendingPipelineLayout;
        smaaNeighbourhoodBlendPipelineSpec.BindingDescription = {};
        smaaNeighbourhoodBlendPipelineSpec.InputAttributeDescriptions = {};
        smaaNeighbourhoodBlendPipelineSpec.SampleCount = vk::SampleCountFlagBits::e1;
        smaaNeighbourhoodBlendPipelineSpec.CullMode = CullMode::None;
        smaaNeighbourhoodBlendPipelineSpec.EnableDepthClamp = false;
        smaaNeighbourhoodBlendPipelineSpec.EnableDepthBias = false;
        smaaNeighbourhoodBlendPipelineSpec.EnableDepthTest = false;
        smaaNeighbourhoodBlendPipelineSpec.EnableDepthWrite = false;
        smaaNeighbourhoodBlendPipelineSpec.BlendModes = { BlendMode::None };
        smaaNeighbourhoodBlendPipelineSpec.ColorAttachmentFormats = { s_Data->CompositeImage.Format };
        smaaNeighbourhoodBlendPipelineSpec.DepthAttachmentFormat = std::nullopt;
        smaaNeighbourhoodBlendPipelineSpec.DynamicStates = commonDynamicStates;

        s_Data->SMAAResources.NeighborhoodBlendingPipeline =
            CreateRef<GraphicsPipeline>(smaaNeighbourhoodBlendPipelineSpec);
    }

    // Transition sampled post-process inputs to shader read layout
    {
        const vk::ImageMemoryBarrier2 resolveImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->ResolveImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 compositeImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->CompositeImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 bloomMaskImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->BloomMaskImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 colorOutputImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->ColorImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 bloomImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->Bloom.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = s_Data->Bloom.MipLevels,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const std::array barriers = {
            resolveImageBarrier, bloomMaskImageBarrier, compositeImageBarrier, colorOutputImageBarrier, bloomImageBarrier
        };
        const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                    .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                                    .pImageMemoryBarriers = barriers.data() };

        const auto cmd = context.BeginSingleTimeCommands();
        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkCommandBuffer>(*cmd)),
            vk::ObjectType::eCommandBuffer,
            "EditorLayer Single Time Command Buffer for Composite/Color Image Layout Transition");
        cmd.pipelineBarrier2(dependencyInfo);
        context.EndSingleTimeCommands(cmd);
    }

    // Create descriptor set for the output image for ImGui rendering
    {
        s_Data->ColorOutputDescriptorSet =
            VulkanContext::GenerateImGuiDescriptorSet(s_Data->LinearSampler, s_Data->FinalImage.ImageView);

        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->ColorOutputDescriptorSet)),
            vk::ObjectType::eDescriptorSet,
            "Color Output Descriptor Set for ImGui");

        for (uint32_t i = 0; i < ShadowMap::CascadeCount; ++i) {
            s_Data->ShadowMapDescriptorSet[i] =
                VulkanContext::GenerateImGuiDescriptorSet(s_Data->ColorSampler, s_Data->ShadowMap.WriteImageViews[i]);
            
            context.SetObjectDebugName(
                reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->ShadowMapDescriptorSet[i])),
                vk::ObjectType::eDescriptorSet,
                std::format("Shadow Map Descriptor Set for ImGui {}", i));
        }
        
        if (s_Data->PointShadowMap.Enabled)
        {
            for (uint32_t layer = 0; layer < PointShadowMap::LayerCount; ++layer)
            {
                s_Data->PointShadowMap.PreviewDescriptorSets[layer] =
                    VulkanContext::GenerateImGuiDescriptorSet(
                        s_Data->ColorSampler,
                        s_Data->PointShadowMap.FaceImageViews[layer]);

                context.SetObjectDebugName(
                    reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->PointShadowMap.PreviewDescriptorSets[layer])),
                    vk::ObjectType::eDescriptorSet,
                    std::format("Omni Shadow Map Descriptor Set for ImGui {}", layer));
            }
        }
    }

    for (uint32_t i = 0; i < Renderer::MousePickingReadbackFrameLag; ++i) {
        auto& slot = s_Data->MousePickingReadback.Slots[i];
        ::CreateBuffer(device,
                     sizeof(uint32_t),
                     vk::BufferUsageFlagBits::eTransferDst,
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
                     slot.Buffer,
                     slot.Memory);

        slot.MappedData = slot.Memory.mapMemory(0, sizeof(uint32_t));
    }

    // m_OutputSize = m_ViewportSize;
}

void Renderer::ResizeResources(const uint32_t width, const uint32_t height)
{
    KBR_TRACY_FUNCTION();

    std::scoped_lock lock{ s_FrameDataMutex };

    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    // Resize the color and depth image, the shadowmap image can keep its size
    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    device.waitIdle();

    // Handle the resize first in the upscaler, so we know what will be the render size
    s_Data->Upscaler->Resize(width, height);
    if (const auto fsrUpscaler = dynamic_cast<FSR3Upscaler*>(s_Data->Upscaler.get());
        fsrUpscaler != nullptr && !fsrUpscaler->IsInitialized())
    {
        Log::CoreWarn("FidelityFX FSR3 resize failed; falling back to native presentation.");
        s_Data->Upscaler = CreateOwner<NativeUpscaler>(*device);
        s_Data->Upscaler->Initialize({
            .displayWidth = width,
            .displayHeight = height,
            .quality = s_Data->UpscalingQuality
        });
        s_Data->UpscalingMode = UpscalerType::Native;
    }
    const float upscaleRatio = s_Data->Upscaler->GetInverseUpscaleRatio();
    s_Data->RenderSize = { static_cast<uint32_t>(width * upscaleRatio), static_cast<uint32_t>(height * upscaleRatio) };

    const uint32_t renderWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
    const uint32_t renderHeight = static_cast<uint32_t>(s_Data->RenderSize.y);

    // Destroy old resources
    VulkanContext::DestroyImGuiDescriptorSet(s_Data->ColorOutputDescriptorSet);

    s_Data->ColorImage.Clear();
    s_Data->PickingImage.Clear();
    s_Data->DepthImage.Clear();
    s_Data->Transparency.AccumulationImage.Clear();
    s_Data->Transparency.RevealageImage.Clear();
    s_Data->Transparency.DistortionImage.Clear();
    s_Data->ResolveImage.Clear();
    s_Data->ReactiveImage.Clear();
    s_Data->BloomMaskImage.Clear();
    s_Data->CompositeImage.Clear();
    s_Data->FinalImage.Clear();
    s_Data->OutputImage.Clear();
    s_Data->NormalImage.Clear();
    s_Data->MotionImage.Clear();
    s_Data->GTAOImage.Clear();
    s_Data->GTAOScratchImage.Clear();
    s_Data->SMAAResources.EdgesImage.Clear();
    s_Data->SMAAResources.BlendImage.Clear();

    // Recreate resources with new size

    CreateReactiveImage(renderWidth, renderHeight);
    CreateFXAAImage(renderWidth, renderHeight);
    CreateOutputImage(width, height);
    CreateFinalImage(width, height);

    CreateBloomImage(renderWidth, renderHeight);

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->ResolveImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->ResolveImage.Image,
                s_Data->ResolveImage.ImageMemory);

    context.SetObjectDebugName(s_Data->ResolveImage.Image, "Resolve Image");

    context.SetObjectDebugName(s_Data->ResolveImage.ImageMemory, "Resolve Image Memory");

    s_Data->ResolveImage.ImageView = CreateImageView(
        device, s_Data->ResolveImage.Image, s_Data->ResolveImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    context.SetObjectDebugName(s_Data->ResolveImage.ImageView, "Resolve Image View");

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->BloomMaskImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->BloomMaskImage.Image,
                s_Data->BloomMaskImage.ImageMemory);
    context.SetObjectDebugName(s_Data->BloomMaskImage.Image, "Bloom Mask Image");
    context.SetObjectDebugName(s_Data->BloomMaskImage.ImageMemory, "Bloom Mask Image Memory");
    s_Data->BloomMaskImage.ImageView = CreateImageView(device,
                                                       s_Data->BloomMaskImage.Image,
                                                       s_Data->BloomMaskImage.Format,
                                                       vk::ImageAspectFlagBits::eColor,
                                                       mipLevels);
    context.SetObjectDebugName(s_Data->BloomMaskImage.ImageView, "Bloom Mask Image View");

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->ColorImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->ColorImage.Image,
                s_Data->ColorImage.ImageMemory);

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->ColorImage.Image)),
                               vk::ObjectType::eImage,
                               "Color Attachment Image");

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->ColorImage.ImageMemory)),
                               vk::ObjectType::eDeviceMemory,
                               "Color Attachment Image Memory");

    s_Data->ColorImage.ImageView = CreateImageView(
        device, s_Data->ColorImage.Image, s_Data->ColorImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->ColorImage.ImageView)),
                               vk::ObjectType::eImageView,
                               "Color Attachment Image View");

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->PickingImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->PickingImage.Image,
                s_Data->PickingImage.ImageMemory);

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->PickingImage.Image)),
                               vk::ObjectType::eImage,
                               "Picking Attachment Image");

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->PickingImage.ImageMemory)),
        vk::ObjectType::eDeviceMemory,
        "Picking Attachment Image Memory");

    s_Data->PickingImage.ImageView = CreateImageView(
        device, s_Data->PickingImage.Image, s_Data->PickingImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->PickingImage.ImageView)),
                               vk::ObjectType::eImageView,
                               "Picking Attachment Image View");

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->DepthImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->DepthImage.Image,
                s_Data->DepthImage.ImageMemory);

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->DepthImage.Image)),
                               vk::ObjectType::eImage,
                               "Depth Attachment Image");

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->DepthImage.ImageMemory)),
                               vk::ObjectType::eDeviceMemory,
                               "Depth Attachment Image Memory");

    s_Data->DepthImage.ImageView = CreateImageView(
        device, s_Data->DepthImage.Image, s_Data->DepthImage.Format, vk::ImageAspectFlagBits::eDepth, mipLevels);

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->DepthImage.ImageView)),
                               vk::ObjectType::eImageView,
                               "Depth Attachment Image View");

    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->NormalImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->NormalImage.Image,
                s_Data->NormalImage.ImageMemory);

    context.SetObjectDebugName(s_Data->NormalImage.Image, "Normal Attachment Image");
    context.SetObjectDebugName(s_Data->NormalImage.ImageMemory, "Normal Attachment Image Memory");

    s_Data->NormalImage.ImageView = CreateImageView(
        device, s_Data->NormalImage.Image, s_Data->NormalImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);

    context.SetObjectDebugName(s_Data->NormalImage.ImageView, "Normal Attachment Image View");
    CreateImage(device,
                renderWidth,
                renderHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->MotionImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->MotionImage.Image,
                s_Data->MotionImage.ImageMemory);
    s_Data->MotionImage.ImageView = CreateImageView(
        device, s_Data->MotionImage.Image, s_Data->MotionImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    CreateTransparencyResources(renderWidth, renderHeight);

    CreateGTAOImage(renderWidth, renderHeight);

    CreateSMAAImages(renderWidth, renderHeight);

    SetupTonemappingResolveDescriptors();
    SetupFXAADescriptors();
    SetupBloomDescriptors();
    SetupSMAADescriptors();

    // Update the transparency resolve descriptor sets to point to the new images
    {
        std::array<vk::DescriptorImageInfo, 5> imageInfos;

        imageInfos[0] = { .sampler = s_Data->LinearSampler,
                          .imageView = s_Data->ColorImage.ImageView,
                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        imageInfos[1] = { .sampler = s_Data->PointSampler,
                          .imageView = s_Data->DepthImage.ImageView,
                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        imageInfos[2] = { .sampler = s_Data->PointSampler,
                          .imageView = s_Data->Transparency.AccumulationImage.ImageView,
                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        imageInfos[3] = { .sampler = s_Data->PointSampler,
                          .imageView = s_Data->Transparency.RevealageImage.ImageView,
                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        imageInfos[4] = { .sampler = s_Data->LinearSampler,
                          .imageView = s_Data->Transparency.DistortionImage.ImageView,
                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        for (size_t frameIndex = 0; frameIndex < VulkanContext::MaxFramesInFlight; frameIndex++) {
            std::array<vk::WriteDescriptorSet, 5> descriptorWrites;
            for (size_t i = 0; i < 5; i++) {
                descriptorWrites[i] = { .dstSet = s_Data->DescriptorSets[frameIndex].resolve,
                                        .dstBinding = static_cast<uint32_t>(i),
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &imageInfos[i] };
            }

            // Overwrite the old bindings with the new ones
            device.updateDescriptorSets(descriptorWrites, nullptr);
        }
    }

    // Update the gtao descriptor sets to point to the new images
    {
        const vk::DescriptorImageInfo depthImageInfo = { .sampler = s_Data->PointSampler,
                                                         .imageView = s_Data->DepthImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        const vk::DescriptorImageInfo normalImageInfo = { .sampler = s_Data->LinearSampler,
                                                          .imageView = s_Data->NormalImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        const vk::DescriptorImageInfo aoImageInfo = { .sampler = s_Data->PointSampler,
                                                      .imageView = s_Data->GTAOImage.ImageView,
                                                      .imageLayout = vk::ImageLayout::eGeneral };

        for (size_t frameIndex = 0; frameIndex < VulkanContext::MaxFramesInFlight; frameIndex++) {
            std::array<vk::WriteDescriptorSet, 3> descriptorWrites;

            descriptorWrites[0] = { .dstSet = s_Data->DescriptorSets[frameIndex].gtao,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &depthImageInfo };
            descriptorWrites[1] = { .dstSet = s_Data->DescriptorSets[frameIndex].gtao,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalImageInfo };
            descriptorWrites[2] = { .dstSet = s_Data->DescriptorSets[frameIndex].gtao,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &aoImageInfo };

            // Overwrite the old bindings with the new ones
            device.updateDescriptorSets(descriptorWrites, nullptr);
        }
    }

    // Update the GTAO blur descriptor sets to point to the new images
    {
        const vk::DescriptorImageInfo depthImageInfo = { .sampler = s_Data->PointSampler,
                                                         .imageView = s_Data->DepthImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        const vk::DescriptorImageInfo normalImageInfo = { .sampler = s_Data->LinearSampler,
                                                          .imageView = s_Data->NormalImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo mainImageWriteInfo = { .sampler = s_Data->PointSampler,
                                                             .imageView = s_Data->GTAOImage.ImageView,
                                                             .imageLayout = vk::ImageLayout::eGeneral };
        const vk::DescriptorImageInfo mainImageReadInfo = { .sampler = s_Data->PointSampler,
                                                            .imageView = s_Data->GTAOImage.ImageView,
                                                            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        const vk::DescriptorImageInfo scratchImageWriteInfo = { .sampler = s_Data->PointSampler,
                                                                .imageView = s_Data->GTAOScratchImage.ImageView,
                                                                .imageLayout = vk::ImageLayout::eGeneral };
        const vk::DescriptorImageInfo scratchImageReadInfo = { .sampler = s_Data->PointSampler,
                                                               .imageView = s_Data->GTAOScratchImage.ImageView,
                                                               .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        for (size_t frameIndex = 0; frameIndex < VulkanContext::MaxFramesInFlight; frameIndex++) {
            std::array<vk::WriteDescriptorSet, 8> descriptorWrites;

            descriptorWrites[0] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurHorizontal,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &mainImageReadInfo };
            descriptorWrites[1] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurHorizontal,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &depthImageInfo };
            descriptorWrites[2] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurHorizontal,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalImageInfo };
            descriptorWrites[3] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurHorizontal,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &scratchImageWriteInfo };

            descriptorWrites[4] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurVertical,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &scratchImageReadInfo };
            descriptorWrites[5] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurVertical,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &depthImageInfo };
            descriptorWrites[6] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurVertical,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalImageInfo };
            descriptorWrites[7] = { .dstSet = s_Data->DescriptorSets[frameIndex].crossBilateralBlurVertical,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &mainImageWriteInfo };

            device.updateDescriptorSets(descriptorWrites, nullptr);
        }
    }

    // Update the AO texture in the PBR descriptor sets
    {
        const vk::DescriptorImageInfo aoImageInfo = { .sampler = s_Data->LinearSampler,
                                                      .imageView = s_Data->GTAOImage.ImageView,
                                                      .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        for (size_t frameIndex = 0; frameIndex < VulkanContext::MaxFramesInFlight; frameIndex++) {
            const std::array descriptorWrites = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[frameIndex].scene,
                                        .dstBinding = 9,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &aoImageInfo },
            };

            device.updateDescriptorSets(descriptorWrites, nullptr);
        }
    }

    // Update the FXAA descriptor set to use the resized tonemapped image
    {
        const vk::DescriptorImageInfo sceneColorWithLumaImageInfo = { .sampler = nullptr,
                                                                      .imageView = s_Data->ResolveImage.ImageView,
                                                                      .imageLayout =
                                                                          vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo bloomImageInfo = { .sampler = s_Data->LinearSampler,
                                                         .imageView = s_Data->Bloom.ImageViews[0],
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        for (size_t frameIndex = 0; frameIndex < VulkanContext::MaxFramesInFlight; frameIndex++) {
            const std::array descriptorWrites = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[frameIndex].fxaa,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampledImage,
                                        .pImageInfo = &sceneColorWithLumaImageInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[frameIndex].fxaa,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &bloomImageInfo }
            };

            device.updateDescriptorSets(descriptorWrites, nullptr);
        }
    }

    // Transition sampled post-process inputs to shader read layout
    {
        const vk::ImageMemoryBarrier2 resolveImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->ResolveImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 compositeImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->CompositeImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 colorOutputImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->ColorImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 bloomImageBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->Bloom.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = s_Data->Bloom.MipLevels,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 bloomMaskImageBarrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .srcAccessMask = {},
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->BloomMaskImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const std::array barriers = { resolveImageBarrier,
                                      compositeImageBarrier,
                                      colorOutputImageBarrier,
                                      bloomImageBarrier,
                                      bloomMaskImageBarrier };
        const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                    .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                                    .pImageMemoryBarriers = barriers.data() };
        const auto cmd = context.BeginSingleTimeCommands();
        context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkCommandBuffer>(*cmd)),
                                   vk::ObjectType::eCommandBuffer,
                                   "EditorLayer Single Time Command Buffer for Composite Image Layout Transition");
        cmd.pipelineBarrier2(dependencyInfo);
        context.EndSingleTimeCommands(cmd);
    }

    // Recreate descriptor set for the output image for ImGui rendering
    {
        KBRAssert(s_Data->LinearSampler != nullptr && s_Data->FinalImage.ImageView != nullptr,
                        "Sampler and image view has to be initialized to create an ImGui descriptor set");

        s_Data->ColorOutputDescriptorSet =
            VulkanContext::GenerateImGuiDescriptorSet(s_Data->LinearSampler, s_Data->FinalImage.ImageView);
        context.SetObjectDebugName(
            reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->ColorOutputDescriptorSet)),
            vk::ObjectType::eDescriptorSet,
            "Color Output Descriptor Set for ImGui");
    }

    s_Data->OutputSize = { static_cast<float>(width), static_cast<float>(height) };
    s_Data->HasTemporalHistory = false;
    s_Data->PreviousObjectTransforms.clear();

    s_Data->ParticleSystem.OnResize(renderWidth, renderHeight, s_Data->DepthImage.ImageView);
}

void Renderer::RecompileShaders()
{
    KBR_TRACY_FUNCTION();

    std::scoped_lock lock{ s_FrameDataMutex };

    VulkanContext::Get().WaitIdle();

    if (const auto& shadowMapPipeline = s_Data->ShadowMap.Pipeline)
        shadowMapPipeline->Recompile();
    if (const auto& shadowMapMaskedPipeline = s_Data->ShadowMap.MaskedPipeline)
        shadowMapMaskedPipeline->Recompile(true);
    if (const auto& omniShadowPipeline = s_Data->PointShadowMap.Pipeline)
        omniShadowPipeline->Recompile();
    if (const auto& omniShadowMaskedPipeline = s_Data->PointShadowMap.MaskedPipeline)
        omniShadowMaskedPipeline->Recompile(true);
    if (const auto& depthPrePassPipeline = s_Data->DepthPrePassPipeline)
        depthPrePassPipeline->Recompile();
    if (const auto& depthPrePassMaskedPipeline = s_Data->DepthPrePassMaskedPipeline)
        depthPrePassMaskedPipeline->Recompile(true);
    if (const auto& pbrOpaquePipeline = s_Data->PBROpaquePipeline)
        pbrOpaquePipeline->Recompile();
    if (const auto& pbrOpaquePipelinePCF = s_Data->PBROpaquePipelinePCF)
        pbrOpaquePipelinePCF->Recompile(true);
    if (const auto& pbrRayQueryShadowsPipeline = s_Data->PBRRayQueryShadowsPipeline)
        pbrRayQueryShadowsPipeline->Recompile();
    if (const auto& pbrRayQuerySoftShadowsPipeline = s_Data->PBRRayQuerySoftShadowsPipeline)
        pbrRayQuerySoftShadowsPipeline->Recompile(true);
    if (const auto& normalDebugPipeline = s_Data->NormalDebugPipeline)
        normalDebugPipeline->Recompile();
    if (const auto& colliderLinesPipeline = s_Data->ColliderLinesPipeline)
        colliderLinesPipeline->Recompile();
    if (const auto& transparentPipeline = s_Data->Transparency.MainPipeline)
        transparentPipeline->Recompile();
    if (const auto& skyboxPipeline = s_Data->SkyboxPipeline)
        skyboxPipeline->Recompile();
    if (const auto& compositePipeline = s_Data->TransparencyResolvePipeline)
        compositePipeline->Recompile();
    if (const auto& gtaoPipeline = s_Data->GTAOPipeline)
        gtaoPipeline->Recompile();
    if (const auto& tonemappingPipeline = s_Data->TonemappingResolvePipeline)
        tonemappingPipeline->Recompile();
    if (const auto& fxaaPipeline = s_Data->FXAAPipeline)
        fxaaPipeline->Recompile();
    if (const auto& noopPostProcessPipeline = s_Data->NoopPostProcessPipeline)
        noopPostProcessPipeline->Recompile();
    if (const auto& bloomDownsamplePipeline = s_Data->Bloom.DownsamplePipeline)
        bloomDownsamplePipeline->Recompile();
    if (const auto& bloomUpsamplePipeline = s_Data->Bloom.UpsamplePipeline)
        bloomUpsamplePipeline->Recompile();
    if (const auto& crossBilateralBlurPipeline = s_Data->CrossBilateralBlurPipeline)
        crossBilateralBlurPipeline->Recompile();
    if (const auto& smaaEdgePipeline = s_Data->SMAAResources.EdgeDetectionPipeline)
        smaaEdgePipeline->Recompile();
    if (const auto& smaaBlendPipeline = s_Data->SMAAResources.BlendWeightPipeline)
        smaaBlendPipeline->Recompile();
    if (const auto& smaaNeighborhoodPipeline = s_Data->SMAAResources.NeighborhoodBlendingPipeline)
        smaaNeighborhoodPipeline->Recompile();
    if (const auto& clusteredLightingPipeline = s_Data->LightClusterPipeline)
        clusteredLightingPipeline->Recompile();

    s_Data->AnimationSystem.RecompileShaders();
    s_Data->ParticleSystem.RecompileShaders();
    s_Data->SkinningSystem.RecompileShaders();
    s_Data->UIRender.RecompileShaders();
}

void Renderer::MarkGrassFieldDirty(const UUID entity)
{
    std::scoped_lock lock{ s_FrameDataMutex };
    if (s_Data)
        s_Data->GrassSystem.MarkFieldDirty(entity);
}

void Renderer::RebakeGrassFields()
{
    std::scoped_lock lock{ s_FrameDataMutex };
    if (s_Data)
        s_Data->GrassSystem.MarkAllDirty();
}

glm::vec3 Renderer::GetLightPositionForShadowMapCalculation()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->ShadowMap.LightPosForCalculation;
}

DepthBias& Renderer::GetShadowMapDepthBiasSettings()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DepthBias;
}

bool& Renderer::GetIsPCFEnabledForShadowMap()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->ShadowMap.EnablePCF;
}

bool& Renderer::GetDisplayDebugNormals()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DisplayDebugNormals;
}

bool& Renderer::GetDisplayGrassLODColoring()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DisplayGrassLODColoring;
}

bool& Renderer::GetDisplayPhysicsColliders()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DisplayPhysicsColliders;
}

bool& Renderer::GetDisplayAIPerception()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DisplayAIPerception;
}

bool& Renderer::GetDisplayMeshAABBs()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->DisplayMeshAABBs;
}

bool& Renderer::GetDisplaySkybox()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->Skybox.ShowSkybox;
}

bool& Renderer::GetUseRayQueryBasedShadows()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->UseRayQueryBasedShadows;
}

bool& Renderer::GetUseRayQueryBasedSoftShadows()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->UseRayQueryBasedSoftShadows;
}

bool& Renderer::GetUseRayQueryAmbientOcclusion()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->UseRayQueryAmbientOcclusion;
}

bool& Renderer::GetUseGTAO()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->UseGTAO;
}

bool& Renderer::GetUseBlurForGTAO()
{
    return s_Data->UseBlurredGTAO;
}

GTAOConstants& Renderer::GetGTAOConstants()
{
    return s_Data->GTAOData;
}

bool& Renderer::GetUseClusteredLighting()
{
    return s_Data->UseClusteredLighting;
}

float Renderer::GetExposure()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->GlobalLightingData.lightingParams.x;
}

float& Renderer::GetExposureEV100()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->ExposureEV100;
}

float& Renderer::GetExposureCompensation()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    return s_Data->ExposureCompensation;
}

uint32_t Renderer::GetShadowMapCascadeCount()
{
    return ShadowMap::CascadeCount;
}

uint32_t Renderer::GetShadowMapResolution()
{
    return s_Data->ShadowMap.Size;
}

AntiAliasingMode& Renderer::GetAntiAliasingMode()
{
    return s_Data->AntiAliasingMode;
}

uint32_t Renderer::GetBloomMipLevels()
{
    return s_Data->Bloom.MipLevels;
}

void Renderer::SetBloomMipLevels(uint32_t levels)
{
    if (levels > BloomData::MaxMipLevels) {
        Log::CoreWarn("Attempted to set bloom mip levels to {}, which exceeds the maximum of {}. Clamping to maximum.",
                      levels,
                      BloomData::MaxMipLevels);
        levels = BloomData::MaxMipLevels;
    }
    s_Data->Bloom.MipLevels = levels;
}

float& Renderer::GetBloomIntensity()
{
    return s_Data->Bloom.Intensity;
}

BloomMode& Renderer::GetBloomMode()
{
    return s_Data->Bloom.Mode;
}

float& Renderer::GetBloomThreshold()
{
    return s_Data->Bloom.Threshold;
}

float& Renderer::GetBloomKnee()
{
    return s_Data->Bloom.Knee;
}

float& Renderer::GetBloomMaxBrightness()
{
    return s_Data->Bloom.MaxBrightness;
}

TonemappingOperator& Renderer::GetTonemappingOperator()
{
    return s_Data->TonemappingOperator;
}

bool& Renderer::GetUseFrustumCulling()
{
    return s_Data->UseFrustumCulling;
}

bool& Renderer::GetFreezeFrustum()
{
    return s_Data->FreezeFrustum;
}

uint32_t Renderer::GetAllObjectCount()
{
    return s_Data->AllObjectCount;
}

uint32_t Renderer::GetVisibleObjectCount()
{
    return s_Data->VisibleObjectCount;
}

uint32_t Renderer::GetCulledObjectCount()
{
    return s_Data->CulledObjectCount;
}

UpscalerType Renderer::GetUpscalingMode()
{
    return s_Data->UpscalingMode;
}

void Renderer::SetUpscalingMode(const UpscalerType mode)
{
    if (s_Data->UpscalingMode == mode)
        return;

    EnqueueDeferredAction([mode]() { 
        s_Data->UpscalingMode = mode;

        s_Data->Upscaler = CreateUpscaler(mode);

        const UpscalerCreateInfo upscalerCreateInfo{ .displayWidth = static_cast<uint32_t>(s_Data->OutputSize.x),
                                                     .displayHeight = static_cast<uint32_t>(s_Data->OutputSize.y),
                                                     .quality = s_Data->UpscalingQuality };
        s_Data->Upscaler->Initialize(upscalerCreateInfo);

        ResizeResources(static_cast<uint32_t>(s_Data->OutputSize.x), static_cast<uint32_t>(s_Data->OutputSize.y));
    });
}

UpscalerQuality Renderer::GetUpscalingQuality()
{
    return s_Data->UpscalingQuality;
}


void Renderer::SetUpscalingQuality(const UpscalerQuality quality)
{
    if (s_Data->UpscalingQuality == quality)
        return;

    EnqueueDeferredAction([quality]() { 
        s_Data->UpscalingQuality = quality;

        s_Data->Upscaler->SetQuality(quality);

        ResizeResources(static_cast<uint32_t>(s_Data->OutputSize.x), static_cast<uint32_t>(s_Data->OutputSize.y));
    });
}

bool& Renderer::GetPointShadowsEnabled()
{
    return s_Data->PointShadowsEnabled;
}

uint32_t& Renderer::GetMaxPointShadowCasters()
{
    return s_Data->PointShadowMaxCasters;
}

bool& Renderer::GetUseWidePointShadowPCF()
{
    return s_Data->UseWidePointShadowPCF;
}

DepthBias& Renderer::GetPointShadowDepthBiasSettings()
{
    return s_Data->PointShadowDepthBias;
}

bool Renderer::IsPointShadowSupported()
{
    return s_Data && s_Data->PointShadowMap.Enabled;
}

uint32_t Renderer::GetPointShadowCasterCapacity()
{
    return s_Data->PointShadowMap.MaxCasters;
}

uint32_t Renderer::GetPointShadowResolution()
{
    return s_Data->PointShadowMap.Size;
}

uint64_t Renderer::GetPointShadowDepthImageID(const uint32_t slot, const uint32_t face)
{
    const uint32_t idx = slot * PointShadowMap::FaceCount + face; 
    
    KBRAssert(s_Data->PointShadowMap.PreviewDescriptorSets[idx],
                    "ImGui descriptor set is not created for omni shadowmap image!");

    return reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->PointShadowMap.PreviewDescriptorSets[idx]));
}

glm::vec2 Renderer::GetOutputImageSize()
{
    return s_Data->OutputSize;
}

glm::vec2 Renderer::GetRenderImageSize()
{
    return s_Data->RenderSize;
}

uint64_t Renderer::GetCompositedOutputImageID()
{
    KBRAssert(s_Data->ColorOutputDescriptorSet,
                    "ImGui descriptor set is not created for composited color output image!");

    return reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->ColorOutputDescriptorSet));
}

bool Renderer::CaptureOutputImage(const std::filesystem::path& path, std::string& error)
{
    error.clear();
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    std::scoped_lock lock{ s_FrameDataMutex };

    if (*s_Data->FinalImage.Image == nullptr)
    {
        error = "The renderer has no composited output image yet";
        return false;
    }
    if (s_Data->FinalImage.CurrentLayout == vk::ImageLayout::eUndefined)
    {
        error = "The composited output image has not been rendered yet";
        return false;
    }

    const uint32_t width = static_cast<uint32_t>(s_Data->OutputSize.x);
    const uint32_t height = static_cast<uint32_t>(s_Data->OutputSize.y);
    if (width == 0 || height == 0)
    {
        error = "The composited output image has a zero size";
        return false;
    }

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const vk::FormatProperties sourceProperties =
        context.GetFormatProperties(s_Data->FinalImage.Format).formatProperties;
    if (!(sourceProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitSrc))
    {
        error = "The composited output format does not support image blits";
        return false;
    }
    
    context.WaitIdle();

    // Blit the HDR output image into an 8-bit format so the GPU performs the
    // float to UNORM conversion exactly like presentation does.
    vk::Format targetFormat = vk::Format::eUndefined;
    try
    {
        targetFormat = context.FindSupportedFormat(
            { vk::Format::eB8G8R8A8Unorm, vk::Format::eR8G8B8A8Unorm },
            vk::ImageTiling::eOptimal,
            vk::FormatFeatureFlagBits::eBlitDst | vk::FormatFeatureFlagBits::eTransferSrc |
                vk::FormatFeatureFlagBits::eTransferDst);
    }
    catch (const std::exception& exception)
    {
        error = std::format("No supported screenshot format: {}", exception.what());
        return false;
    }

    vk::raii::Image captureImage = nullptr;
    vk::raii::DeviceMemory captureImageMemory = nullptr;
    CreateImage(device,
                width,
                height,
                1,
                vk::SampleCountFlagBits::e1,
                targetFormat,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                captureImage,
                captureImageMemory);
    context.SetObjectDebugName(captureImage, "Screenshot Capture Image");

    const vk::DeviceSize readbackSize = static_cast<vk::DeviceSize>(width) * height * 4;
    vk::raii::Buffer readbackBuffer = nullptr;
    vk::raii::DeviceMemory readbackMemory = nullptr;
    ::CreateBuffer(device,
                   readbackSize,
                   vk::BufferUsageFlagBits::eTransferDst,
                   vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
                   readbackBuffer,
                   readbackMemory);
    context.SetObjectDebugName(readbackBuffer, "Screenshot Readback Buffer");

    const vk::ImageSubresourceRange range{ .aspectMask = vk::ImageAspectFlagBits::eColor,
                                           .baseMipLevel = 0,
                                           .levelCount = 1,
                                           .baseArrayLayer = 0,
                                           .layerCount = 1 };

    const auto cmd = context.BeginSingleTimeCommands();
    VulkanContext::TransitionImageLayout(cmd,
                                         s_Data->FinalImage.Image,
                                         s_Data->FinalImage.CurrentLayout,
                                         vk::ImageLayout::eTransferSrcOptimal,
                                         range,
                                         vk::PipelineStageFlagBits2::eAllCommands,
                                         vk::PipelineStageFlagBits2::eTransfer);
    VulkanContext::TransitionImageLayout(cmd,
                                         captureImage,
                                         vk::ImageLayout::eUndefined,
                                         vk::ImageLayout::eTransferDstOptimal,
                                         range,
                                         vk::PipelineStageFlagBits2::eTopOfPipe,
                                         vk::PipelineStageFlagBits2::eTransfer);

    vk::ImageBlit scaledBlit{};
    scaledBlit.srcSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .mipLevel = 0,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 };
    scaledBlit.srcOffsets[0] = vk::Offset3D{ 0, 0, 0 };
    scaledBlit.srcOffsets[1] = vk::Offset3D{ static_cast<int32_t>(width), static_cast<int32_t>(height), 1 };
    scaledBlit.dstSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .mipLevel = 0,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 };
    scaledBlit.dstOffsets[0] = vk::Offset3D{ 0, 0, 0 };
    scaledBlit.dstOffsets[1] = vk::Offset3D{ static_cast<int32_t>(width), static_cast<int32_t>(height), 1 };
    const std::array blits{ scaledBlit };
    cmd.blitImage(*s_Data->FinalImage.Image,
                  vk::ImageLayout::eTransferSrcOptimal,
                  *captureImage,
                  vk::ImageLayout::eTransferDstOptimal,
                  blits,
                  vk::Filter::eNearest);

    VulkanContext::TransitionImageLayout(cmd,
                                         captureImage,
                                         vk::ImageLayout::eTransferDstOptimal,
                                         vk::ImageLayout::eTransferSrcOptimal,
                                         range,
                                         vk::PipelineStageFlagBits2::eTransfer,
                                         vk::PipelineStageFlagBits2::eTransfer);

    const vk::BufferImageCopy copyRegion{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .mipLevel = 0,
                              .baseArrayLayer = 0,
                              .layerCount = 1 },
        .imageOffset = { .x = 0, .y = 0, .z = 0 },
        .imageExtent = { .width = width, .height = height, .depth = 1 }
    };
    cmd.copyImageToBuffer(*captureImage, vk::ImageLayout::eTransferSrcOptimal, *readbackBuffer, copyRegion);

    VulkanContext::TransitionImageLayout(cmd,
                                         s_Data->FinalImage.Image,
                                         vk::ImageLayout::eTransferSrcOptimal,
                                         vk::ImageLayout::eShaderReadOnlyOptimal,
                                         range,
                                         vk::PipelineStageFlagBits2::eTransfer,
                                         vk::PipelineStageFlagBits2::eAllCommands);
    context.EndSingleTimeCommands(cmd);

    s_Data->FinalImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;

    const void* mapped = readbackMemory.mapMemory(0, readbackSize);
    const auto* pixels = static_cast<const uint8_t*>(mapped);
    std::vector<uint8_t> rgba;
    if (targetFormat == vk::Format::eB8G8R8A8Unorm)
        rgba = BgraToRgba(pixels, static_cast<size_t>(width) * height);
    else
        rgba.assign(pixels, pixels + readbackSize);
    readbackMemory.unmapMemory();

    return WriteScreenshotPng(path, width, height, rgba, error);
}

uint64_t Renderer::GetShadowMapDepthImageID(uint32_t index)
{
    KBRAssert(index < s_Data->ShadowMapDescriptorSet.size(), "Out of bounds index for shadow map depth image!");
    KBRAssert(s_Data->ShadowMapDescriptorSet[index],
                    std::format("ImGui descriptor set is not created for shadow map depth image {}!", index));

    return reinterpret_cast<uint64_t>(static_cast<VkDescriptorSet>(s_Data->ShadowMapDescriptorSet[index]));
}

void Renderer::RequestMousePickingPixel(const uint32_t x, const uint32_t y)
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    if (x >= static_cast<uint32_t>(s_Data->OutputSize.x) || y >= static_cast<uint32_t>(s_Data->OutputSize.y))
        return;

    const glm::vec2 scale = s_Data->RenderSize / s_Data->OutputSize;
    s_Data->MousePickingReadback.RequestedPixel = {
        std::min(static_cast<uint32_t>(static_cast<float>(x) * scale.x),
                 static_cast<uint32_t>(s_Data->RenderSize.x) - 1),
        std::min(static_cast<uint32_t>(static_cast<float>(y) * scale.y),
                 static_cast<uint32_t>(s_Data->RenderSize.y) - 1)
    };
    s_Data->MousePickingReadback.RequestPending = true;
}

std::optional<uint32_t> Renderer::GetMousePickingEntityID()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    std::scoped_lock lock{ s_FrameDataMutex };
    return s_Data->MousePickingReadback.LatestEntityID;
}

bool Renderer::ConsumePendingMousePickingTimelineSignal(vk::Semaphore& semaphore, uint64_t& value)
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    std::scoped_lock lock{ s_FrameDataMutex };

    if (s_Data->MousePickingReadback.PendingTimelineSignalValue == 0 ||
        s_Data->MousePickingReadback.TimelineSemaphore == nullptr)
        return false;

    semaphore = s_Data->MousePickingReadback.TimelineSemaphore;
    value = s_Data->MousePickingReadback.PendingTimelineSignalValue;
    s_Data->MousePickingReadback.PendingTimelineSignalValue = 0;
    return true;
}

GPUTimings Renderer::GetLatestGPUTimings()
{
    std::scoped_lock lock{ s_FrameDataMutex };
    return s_Data->LatestGPUTimings;
}

uint64_t Renderer::GetLatestGPUTimingsFrame()
{
    std::scoped_lock lock{ s_FrameDataMutex };
    return s_Data->LatestGPUTimingsFrame;
}

bool Renderer::SupportsGPUTimings()
{
    return s_Data != nullptr && s_Data->SupportsGPUTimestamps;
}

RenderSettingsSnapshot Renderer::GetRenderSettingsSnapshot()
{
    KBRAssert(s_Data != nullptr, "Renderer not initialized!");

    RenderSettingsSnapshot settings;
    settings.DisplayDebugNormals = s_Data->DisplayDebugNormals;
    settings.DisplayGrassLODColoring = s_Data->DisplayGrassLODColoring;
    settings.DisplayPhysicsColliders = s_Data->DisplayPhysicsColliders;
    settings.DisplayAIPerception = s_Data->DisplayAIPerception;
    settings.DisplayMeshAABBs = s_Data->DisplayMeshAABBs;
    settings.DisplaySkybox = s_Data->Skybox.ShowSkybox;

    settings.UseGTAO = s_Data->UseGTAO;
    settings.UseBlurredGTAO = s_Data->UseBlurredGTAO;
    settings.UseRayQueryBasedShadows = s_Data->UseRayQueryBasedShadows;
    settings.UseRayQueryBasedSoftShadows = s_Data->UseRayQueryBasedSoftShadows;
    settings.UseRayQueryAmbientOcclusion = s_Data->UseRayQueryAmbientOcclusion;
    settings.UseFrustumCulling = s_Data->UseFrustumCulling;
    settings.FreezeFrustum = s_Data->FreezeFrustum;
    settings.UseClusteredLighting = s_Data->UseClusteredLighting;

    settings.PointShadowsEnabled = s_Data->PointShadowsEnabled;
    settings.UseWidePointShadowPCF = s_Data->UseWidePointShadowPCF;
    settings.UsePCF = s_Data->ShadowMap.EnablePCF;
    settings.PointShadowMaxCasters = s_Data->PointShadowMaxCasters;
    settings.ShadowDepthBias = s_Data->DepthBias;
    settings.PointShadowDepthBias = s_Data->PointShadowDepthBias;

    settings.ExposureEV100 = s_Data->ExposureEV100;
    settings.ExposureCompensation = s_Data->ExposureCompensation;

    settings.BloomMipLevels = s_Data->Bloom.MipLevels;
    settings.BloomIntensity = s_Data->Bloom.Intensity;
    settings.BloomThreshold = s_Data->Bloom.Threshold;
    settings.BloomKnee = s_Data->Bloom.Knee;
    settings.BloomMaxBrightness = s_Data->Bloom.MaxBrightness;
    settings.Bloom = s_Data->Bloom.Mode;

    settings.AntiAliasing = s_Data->AntiAliasingMode;
    settings.Tonemapping = s_Data->TonemappingOperator;
    settings.Upscaling = s_Data->UpscalingMode;
    settings.UpscalingQuality = s_Data->UpscalingQuality;

    settings.GTAO = s_Data->GTAOData;
    return settings;
}

RenderStatistics Renderer::GetLatestRenderStatistics()
{
    std::scoped_lock lock{ s_FrameDataMutex };
    return s_Data->LatestRenderStatistics;
}

PipelineStatistics Renderer::GetLatestPipelineStatistics()
{
    std::scoped_lock lock{ s_FrameDataMutex };
    return s_Data->LatestPipelineStatistics;
}

void Renderer::WriteGPUTimestamp(const vk::raii::CommandBuffer& cmd, const uint32_t frameIndex, const uint32_t index)
{
    if (!s_Data->SupportsGPUTimestamps || frameIndex >= s_Data->GPUTimestampQueryPools.size() ||
        s_Data->GPUTimestampQueryPools[frameIndex] == nullptr)
        return;

    auto& written = s_Data->GPUTimestampWritten[frameIndex];
    if (index < written.size())
        written[index] = true;

    cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eBottomOfPipe, s_Data->GPUTimestampQueryPools[frameIndex], index);
}

void Renderer::WriteMissingGPUTimestamps(const vk::raii::CommandBuffer& cmd, const uint32_t frameIndex)
{
    if (!s_Data->SupportsGPUTimestamps || frameIndex >= s_Data->GPUTimestampQueryPools.size() ||
        s_Data->GPUTimestampQueryPools[frameIndex] == nullptr)
        return;

    auto& written = s_Data->GPUTimestampWritten[frameIndex];
    for (size_t i = 0; i < written.size(); ++i)
    {
        if (written[i])
            continue;

        // A skipped pass still needs both of its timestamp queries written, or
        // vkGetQueryPoolResults reports the whole pool as not ready.
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eBottomOfPipe,
                            s_Data->GPUTimestampQueryPools[frameIndex],
                            static_cast<uint32_t>(i));
        written[i] = true;
    }
}

void Renderer::ResolveGPUTimings(const uint32_t frameIndex)
{
    KBR_TRACY_FUNCTION();

    if (!s_Data->SupportsGPUTimestamps || frameIndex >= s_Data->GPUTimestampQueryPools.size() ||
        s_Data->GPUTimestampQueryPools[frameIndex] == nullptr) {
        s_Data->LatestGPUTimings.IsValid = false;
        return;
    }

    std::array<uint64_t, static_cast<size_t>(GPUTimestampQuery::Count)> timestamps{};
    const auto& device = VulkanContext::Get().GetDevice();
    const vk::Result result =
        static_cast<vk::Device>(device).getQueryPoolResults(s_Data->GPUTimestampQueryPools[frameIndex],
                                                            0,
                                                            static_cast<uint32_t>(timestamps.size()),
                                                            timestamps.size() * sizeof(uint64_t),
                                                            timestamps.data(),
                                                            sizeof(uint64_t),
                                                            vk::QueryResultFlagBits::e64);

    if (result != vk::Result::eSuccess) 
    {
        if (result != vk::Result::eNotReady)
        {
            Log::CoreWarn("Could not get timestamp query results: {}", to_string(result));
        }
        s_Data->LatestGPUTimings.IsValid = false;
        return;
    }

    auto toMilliseconds = [&](const GPUTimestampQuery begin, const GPUTimestampQuery end) -> float {
        const auto beginTicks = timestamps[static_cast<size_t>(begin)];
        const auto endTicks = timestamps[static_cast<size_t>(end)];
        if (endTicks <= beginTicks)
            return 0.0f;

        const double deltaTicks = static_cast<double>(endTicks - beginTicks);
        const double nanoseconds = deltaTicks * static_cast<double>(s_Data->GPUTimestampPeriodNanoseconds);
        return static_cast<float>(nanoseconds * 1e-6);
    };

    s_Data->LatestGPUTimings.FrameMilliseconds =
        toMilliseconds(GPUTimestampQuery::FrameBegin, GPUTimestampQuery::FrameEnd);
    s_Data->LatestGPUTimings.DepthPrePassMilliseconds =
        toMilliseconds(GPUTimestampQuery::DepthPrePassBegin, GPUTimestampQuery::DepthPrePassEnd);
    s_Data->LatestGPUTimings.ShadowPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::ShadowBegin, GPUTimestampQuery::ShadowEnd);
    s_Data->LatestGPUTimings.OmniShadowPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::OmniShadowBegin, GPUTimestampQuery::OmniShadowEnd);
    s_Data->LatestGPUTimings.LightCullingPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::LightCullingBegin, GPUTimestampQuery::LightCullingEnd);
    s_Data->LatestGPUTimings.OpaquePassMilliseconds =
        toMilliseconds(GPUTimestampQuery::OpaqueBegin, GPUTimestampQuery::OpaqueEnd);
    s_Data->LatestGPUTimings.GrassPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::GrassBegin, GPUTimestampQuery::GrassEnd);
    s_Data->LatestGPUTimings.ParticlesSimulateMilliseconds =
        toMilliseconds(GPUTimestampQuery::ParticlesSimulateBegin, GPUTimestampQuery::ParticlesSimulateEnd);
    s_Data->LatestGPUTimings.ParticlesDrawMilliseconds =
        toMilliseconds(GPUTimestampQuery::ParticlesDrawBegin, GPUTimestampQuery::ParticlesDrawEnd);
    s_Data->LatestGPUTimings.TransparentPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::TransparentBegin, GPUTimestampQuery::TransparentEnd);
    s_Data->LatestGPUTimings.TransparencyResolvePassMilliseconds =
        toMilliseconds(GPUTimestampQuery::TransparencyResolveBegin, GPUTimestampQuery::TransparencyResolveEnd);
    s_Data->LatestGPUTimings.BloomPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::BloomPassBegin, GPUTimestampQuery::BloomPassEnd);
    s_Data->LatestGPUTimings.AmbientOcclusionPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::AmbientOcclusionPassBegin, GPUTimestampQuery::AmbientOcclusionPassEnd);
    s_Data->LatestGPUTimings.AntialiasingPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::AntialiasingPassBegin, GPUTimestampQuery::AntialiasingPassEnd);
    s_Data->LatestGPUTimings.TonemappingPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::TonemappingPassBegin, GPUTimestampQuery::TonemappingPassEnd);
    s_Data->LatestGPUTimings.UpscalingPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::UpscalingPassBegin, GPUTimestampQuery::UpscalingPassEnd);
    s_Data->LatestGPUTimings.GameUIPassMilliseconds =
        toMilliseconds(GPUTimestampQuery::GameUIPassBegin, GPUTimestampQuery::GameUIPassEnd);
    s_Data->LatestGPUTimings.IsValid = true;

    const uint32_t currentFrameCount = VulkanContext::Get().GetFrameCount();
    s_Data->LatestGPUTimingsFrame = currentFrameCount >= VulkanContext::MaxFramesInFlight
        ? currentFrameCount - VulkanContext::MaxFramesInFlight
        : 0;

    GatherProfilingDataFromGPUTimestamps(s_Data->LatestGPUTimings);
}

void Renderer::ResetQueryPools(const vk::raii::CommandBuffer& cmd, const uint32_t frameIndex)
{
    if (s_Data->SupportsGPUTimestamps) {
        KBRAssert(frameIndex < s_Data->GPUTimestampQueryPools.size(),
                        "Current frame index exceeds GPU Timestamp Query Pools size!");
        KBRAssert(s_Data->GPUTimestampQueryPools[frameIndex] != nullptr,
                        "GPU Timestamp Query Pool for current frame is null!");

        cmd.resetQueryPool(
            s_Data->GPUTimestampQueryPools[frameIndex], 0, static_cast<uint32_t>(GPUTimestampQuery::Count));
    }
    if (s_Data->SupportsPipelineStatistics) {
        KBRAssert(frameIndex < s_Data->PipelineStatisticsQueryPools.size(),
                        "Current frame index exceeds Pipeline Statistics Query Pools size!");
        KBRAssert(s_Data->PipelineStatisticsQueryPools[frameIndex] != nullptr,
                        "Pipeline Statistics Query Pool for current frame is null!");

        cmd.resetQueryPool(s_Data->PipelineStatisticsQueryPools[frameIndex], 0, 2);

        if (!s_Data->MeshPipelineStatisticsQueryPools.empty()) {
            KBRAssert(frameIndex < s_Data->MeshPipelineStatisticsQueryPools.size(),
                      "Current frame index exceeds Mesh Pipeline Statistics Query Pools size!");
            KBRAssert(s_Data->MeshPipelineStatisticsQueryPools[frameIndex] != nullptr,
                      "Mesh Pipeline Statistics Query Pool for current frame is null!");

            cmd.resetQueryPool(s_Data->MeshPipelineStatisticsQueryPools[frameIndex], 0, 1);
        }
    }
}

void Renderer::ResolvePipelineStatistics(const uint32_t frameIndex)
{
    KBR_TRACY_FUNCTION();

    if (!s_Data->SupportsPipelineStatistics)
        return;

    KBRAssert(frameIndex < s_Data->PipelineStatisticsQueryPools.size(),
                    "Current frame index exceeds Pipeline Statistics Query Pools size!");
    KBRAssert(s_Data->PipelineStatisticsQueryPools[frameIndex] != nullptr,
                    "Pipeline Statistics Query Pool for current frame is null!");

    // Traditional pipeline statistics

    constexpr uint32_t statisticsPerQuery = 4;
    constexpr uint32_t totalStatisticsCount = statisticsPerQuery * 2;
    std::array<uint64_t, totalStatisticsCount> results{};
    const auto& device = VulkanContext::Get().GetDevice();

    vk::Result result =
        static_cast<vk::Device>(device).getQueryPoolResults(s_Data->PipelineStatisticsQueryPools[frameIndex],
                                                            0,
                                                            2,
                                                            results.size() * sizeof(uint64_t),
                                                            results.data(),
                                                            statisticsPerQuery * sizeof(uint64_t),
                                                            vk::QueryResultFlagBits::e64);

    // On the first VulkanContext::GetMaxFramesInFlight calls, this will return NotReady
    if (result != vk::Result::eSuccess && result != vk::Result::eNotReady) {
        Log::CoreError("Failed to retrieve pipeline statistics query results: {}", vk::to_string(result));
        return;
    }

    s_Data->LatestPipelineStatistics.InputAssemblyVertices = results[0] + results[4];
    s_Data->LatestPipelineStatistics.InputAssemblyPrimitives = results[1] + results[5];
    s_Data->LatestPipelineStatistics.VertexShaderInvocations = results[2] + results[6];
    s_Data->LatestPipelineStatistics.FragmentShaderInvocations = results[3] + results[7];

    // Mesh pipeline statistics
    if (s_Data->MeshPipelineStatisticsQueryPools.empty())
        return;

    constexpr uint32_t statisticsPerMeshQuery = 3;
    constexpr uint32_t totalMeshStatisticsCount = statisticsPerMeshQuery * 1;
    std::array<uint64_t, totalMeshStatisticsCount> meshResults{};

    result = static_cast<vk::Device>(device).getQueryPoolResults(s_Data->MeshPipelineStatisticsQueryPools[frameIndex],
                                                                 0,
                                                                 1,
                                                                 meshResults.size() * sizeof(uint64_t),
                                                                 meshResults.data(),
                                                                 statisticsPerMeshQuery * sizeof(uint64_t),
                                                                 vk::QueryResultFlagBits::e64);

    // On the first VulkanContext::GetMaxFramesInFlight calls, this will return NotReady
    if (result != vk::Result::eSuccess && result != vk::Result::eNotReady) {
        Log::CoreError("Failed to retrieve mesh pipeline statistics query results: {}", vk::to_string(result));
        return;
    }

    s_Data->LatestPipelineStatistics.TaskShaderInvocations = meshResults[0];
    s_Data->LatestPipelineStatistics.MeshShaderInvocations = meshResults[1];
    s_Data->LatestPipelineStatistics.FragmentShaderInvocations += meshResults[2];
}

void Renderer::GatherProfilingDataFromGPUTimestamps(const GPUTimings& timings)
{
    if (!timings.IsValid)
        return;
    
    KBR_TRACY_PLOT("GPU Frame Time (ms)", timings.FrameMilliseconds);
    KBR_TRACY_PLOT("GPU Prepass Time (ms)", timings.DepthPrePassMilliseconds);
    KBR_TRACY_PLOT("GPU CSM Pass Time (ms)", timings.ShadowPassMilliseconds);
    KBR_TRACY_PLOT("GPU Omni Shadow Pass Time (ms)", timings.OmniShadowPassMilliseconds);
    KBR_TRACY_PLOT("GPU Light Culling Pass Time (ms)", timings.LightCullingPassMilliseconds);
    KBR_TRACY_PLOT("GPU Opaque Pass Time (ms)", timings.OpaquePassMilliseconds);
    KBR_TRACY_PLOT("GPU Grass Pass Time (ms)", timings.GrassPassMilliseconds);
    KBR_TRACY_PLOT("GPU Particles Draw Time (ms)", timings.ParticlesDrawMilliseconds);
    KBR_TRACY_PLOT("GPU Particles Simulate Time (ms)", timings.ParticlesSimulateMilliseconds);
    KBR_TRACY_PLOT("GPU Transparent Pass Time (ms)", timings.TransparentPassMilliseconds);
    KBR_TRACY_PLOT("GPU Transparency Resolve Pass Time (ms)", timings.TransparencyResolvePassMilliseconds);
    KBR_TRACY_PLOT("GPU Bloom Pass Time (ms)", timings.BloomPassMilliseconds);
    KBR_TRACY_PLOT("GPU Ambient Occlusion Pass Time (ms)", timings.AmbientOcclusionPassMilliseconds);
    KBR_TRACY_PLOT("GPU Tonemapping Pass Time (ms)", timings.TonemappingPassMilliseconds);
    KBR_TRACY_PLOT("GPU Antialiasing Pass Time (ms)", timings.AntialiasingPassMilliseconds);
    KBR_TRACY_PLOT("GPU Upscaling Pass Time (ms)", timings.UpscalingPassMilliseconds);
    KBR_TRACY_PLOT("GPU GameUI Pass Time (ms)", timings.GameUIPassMilliseconds);
}

void Renderer::UpdateLights(RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    const uint32_t currentImage = packet.FrameSlot;
    const float ev100 = std::clamp(packet.Settings.ExposureEV100, -10.0f, 30.0f);
    const float compensation = std::clamp(packet.Settings.ExposureCompensation, -10.0f, 10.0f);
    const float exposureScale = 1.0f / (1.2f * std::exp2(ev100 + compensation));

    s_Data->GlobalLightingData.sunDirection = glm::vec4(
        packet.Sunlight.Direction,
        (packet.Sunlight.IsEnabled && packet.Sunlight.Intensity > 0.0f) ? 1.0f : 0.0f);
    s_Data->GlobalLightingData.sunColor = glm::vec4(
        SanitizeLightColor(packet.Sunlight.Color, "sun"), packet.Sunlight.Intensity);

    s_Data->GlobalLightingData.lightingParams.x = exposureScale;
    s_Data->GlobalLightingData.lightingParams.y = std::isfinite(s_Data->Skybox.Intensity)
        ? std::max(s_Data->Skybox.Intensity, 0.0f)
        : DefaultEnvironmentIntensity;
    
    s_Data->GlobalLightingData.lightingParams.z = packet.Settings.UseWidePointShadowPCF ? 1.0f : 0.0f;

    // RTAO only exists in the ray-query PBR path. The two AO sources are
    // mutually exclusive for a frame: RTAO replaces GTAO rather than stacking
    // on top of it.
    const bool useRTAO = packet.Settings.UseRayQueryAmbientOcclusion &&
        packet.Settings.UseRayQueryBasedShadows &&
        IsUsingAccelerationStructures();
    packet.GTAOEnabledThisFrame = packet.Settings.UseGTAO && !useRTAO;
    s_Data->GlobalLightingData.lightingParams.w = useRTAO ? 1.0f : 0.0f;

    std::memcpy(s_Data->UniformBuffers[currentImage].globalLighting->GetMappedData(),
                &s_Data->GlobalLightingData,
                sizeof(GlobalLighting));
    s_Data->UniformBuffers[currentImage].globalLighting->Flush(0, sizeof(GlobalLighting));

    const size_t lightCount = std::min<size_t>(packet.Lights.size(), MaxLights);
    std::memcpy(s_Data->StorageBuffers[currentImage].Lights->GetMappedData(),
                packet.Lights.data(),
                lightCount * sizeof(GPULight));
    s_Data->StorageBuffers[currentImage].Lights->Flush(0, lightCount * sizeof(GPULight));
}

void Renderer::UpdateLightCullingData(RenderPacket& packet)
{
    uint32_t tilesX = (static_cast<uint32_t>(packet.RenderSize.x) + LightClusters::ClusterTileSize - 1) /
                      LightClusters::ClusterTileSize;
    uint32_t tilesY = (static_cast<uint32_t>(packet.RenderSize.y) + LightClusters::ClusterTileSize - 1) /
                      LightClusters::ClusterTileSize;
    
    tilesX = std::min(tilesX, LightClusters::MaxTilesX);
    tilesY = std::min(tilesY, LightClusters::MaxTilesY);

    // Sanitize the slice range to avoid division by zero or log(0) in the shader.
    const float nearZ = std::max(packet.NearPlane, 1e-4f);
    const float farZ = std::max(packet.FarPlane, nearZ * 1.001f);

    const bool clusterGridValid = packet.Settings.UseClusteredLighting &&
                                  tilesX > 0 && tilesY > 0 && packet.LightCount > 0;
    packet.ClusteredLightingActiveThisFrame = clusterGridValid;
    
    const uint32_t clusterSlices = clusterGridValid ? LightClusters::ClusterSlicesMax : 0;
    const float clusterSliceScale = clusterGridValid
        ? static_cast<float>(LightClusters::ClusterSlicesMax) / std::log(farZ / nearZ)
        : 0.0f;

    // slices == 0 is the "clustered lighting off" flag 
    s_Data->SceneUniformData.clusterGridSize = { tilesX, tilesY, clusterSlices, packet.LightCount };
    s_Data->SceneUniformData.clusterDepthParams = { nearZ, farZ,
        clusterSliceScale, static_cast<float>(LightClusters::MaxLightsPerCluster) };
}

void Renderer::UpdateSceneUniformBuffers(const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    const uint32_t currentImage = packet.FrameSlot;
    const glm::mat4& view = packet.View;
    const glm::mat4& projection = packet.CurrentProjection;

    s_Data->SceneUniformData.projection = projection;
    s_Data->SceneUniformData.view = view;
    s_Data->SceneUniformData.previousView = packet.PreviousView;
    s_Data->SceneUniformData.previousProjection = packet.PreviousProjection;
    s_Data->SceneUniformData.motionProjection = packet.Projection;
    s_Data->SceneUniformData.camPos = packet.CameraPosition;
    s_Data->SceneUniformData.cascadeSplits = packet.CascadeSplits;
    s_Data->SceneUniformData.lightCount = packet.LightCount;
    s_Data->SceneUniformData.viewportSize = packet.RenderSize;

    s_Data->SceneUniformData.cameraRight = glm::vec4(view[0][0], view[1][0], view[2][0], 0.0f);
    s_Data->SceneUniformData.cameraUp = glm::vec4(view[0][1], view[1][1], view[2][1], 0.0f);
    s_Data->SceneUniformData.deltaTime = packet.DeltaTime;
    s_Data->SceneUniformData.time = packet.Time;

    for (size_t i = 0; i < s_Data->SceneUniformData.lightSpaceMatrices.size(); ++i) {
        s_Data->SceneUniformData.lightSpaceMatrices[i] = packet.LightSpaceMatrices[i];
    }

    if (s_Data->SceneUniformData.lightSpaceMatrices.size() != packet.LightSpaceMatrices.size()) {
        Log::CoreError("Number of light space matrices exceeds the maximum supported count of {}",
                       s_Data->SceneUniformData.lightSpaceMatrices.size());
    }
    
    s_Data->SceneUniformData.shadowMapSize = { s_Data->ShadowMap.Size, s_Data->ShadowMap.Size };

    std::memcpy(s_Data->UniformBuffers[currentImage].scene->GetMappedData(),
                &s_Data->SceneUniformData,
                sizeof(SceneUniformData));
    s_Data->UniformBuffers[currentImage].scene->Flush(0, sizeof(SceneUniformData));

    const glm::mat4 skyboxModel = glm::mat4(glm::mat3(view));
    s_Data->SkyboxData.model = skyboxModel;
    s_Data->SkyboxData.projection = projection;
    std::memcpy(s_Data->UniformBuffers[currentImage].skybox->GetMappedData(), &s_Data->SkyboxData, sizeof(SkyboxData));
    s_Data->UniformBuffers[currentImage].skybox->Flush(0, sizeof(SkyboxData));

    s_Data->GTAOData = packet.GTAO;
    s_Data->GTAOData.projectionMatrix = projection;
    s_Data->GTAOData.invProjectionMatrix = glm::inverse(projection);
    s_Data->GTAOData.viewportSize = packet.RenderSize;
    s_Data->GTAOData.temporalIndex = 1.0f;
    // s_Data->GTAOData.temporalIndex = static_cast<float>(packet.TemporalIndex); // TODO: Add temporal-spatial denoiser
    std::memcpy(s_Data->UniformBuffers[currentImage].gtao->GetMappedData(), &s_Data->GTAOData, sizeof(GTAOConstants));
    s_Data->UniformBuffers[currentImage].gtao->Flush(0, sizeof(GTAOConstants));
}

void Renderer::UpdatePerObjectUniformBuffer(const RenderPacket& packet,
                                            const uint32_t objectIndex,
                                            const glm::mat4& model,
                                            const glm::mat4& previousModel,
                                            const Material& material,
                                            const uint32_t entityID)
{
    KBR_TRACY_FUNCTION();

    const uint32_t currentImage = packet.FrameSlot;

    Material::UniformBlock materialParams = material.Params;
    if (material.ColorEncoding == ColorEncoding::Srgb)
    {
        materialParams.AlbedoFactor = SrgbToLinear(materialParams.AlbedoFactor);
        materialParams.Emissive = SrgbToLinear(material.EmissiveColor) * material.EmissiveIntensity;
    }

    s_Data->PerObjectData = {
        .model = model,
        .previousModel = previousModel,
        .worldNormal = glm::inverseTranspose(model),
        .material = materialParams,
        .alphaMode = static_cast<uint32_t>(material.AlphaMode),
        .alphaCutoff = std::clamp(material.AlphaCutoff, 0.0f, 1.0f),
        .entityID = entityID
    };

    char* data = static_cast<char*>(s_Data->UniformBuffers[currentImage].perObject->GetMappedData());
    data += static_cast<size_t>(objectIndex) * s_Data->DynamicAlignment;

    std::memcpy(data, &s_Data->PerObjectData, sizeof(PerObjectData));
    s_Data->UniformBuffers[currentImage].perObject->Flush(
        static_cast<vk::DeviceSize>(objectIndex) * s_Data->DynamicAlignment,
        sizeof(PerObjectData));
}

std::vector<GPULight> Renderer::GetLightsFromScene(const Scene& scene)
{
    KBR_TRACY_FUNCTION();

    std::vector<GPULight> sceneLights;

    const auto pointLightView = scene.m_Registry.view<PointLightComponent, TransformComponent>();
    for (const auto entity : pointLightView) {
        auto& pl = pointLightView.get<PointLightComponent>(entity);
        if (!pl.IsEnabled)
            continue;

        const auto& tsc = pointLightView.get<TransformComponent>(entity);
        const glm::vec3 position = tsc.WorldTransform[3];
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            Log::CoreWarn("Point light has a non-finite world position, skipping");
            continue;
        }

        GPULight gpuLight{};
        gpuLight.Type = static_cast<uint32_t>(LightType::Point);
        gpuLight.Position = position;
        gpuLight.Color = SanitizeLightColor(pl.Light.Color, "point light");
        gpuLight.Intensity = SanitizeNonNegative(pl.Light.Intensity, "point light intensity");
        gpuLight.Range = std::max(SanitizeNonNegative(pl.Light.Radius, "point light radius"), 0.01f);
        // Used by the omni shadow pass to exclude the light's own lamp/fixture mesh.
        gpuLight.ShadowCasterEntityID = static_cast<uint32_t>(entity);
        sceneLights.push_back(gpuLight);
    }

    const auto spotLightView = scene.m_Registry.view<SpotLightComponent, TransformComponent>();
    for (const auto entity : spotLightView) {
        const auto& sl = spotLightView.get<SpotLightComponent>(entity);
        if (!sl.IsEnabled)
            continue;

        const auto& tsc = spotLightView.get<TransformComponent>(entity);
        const glm::vec3 position = tsc.WorldTransform[3];
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            Log::CoreWarn("Spot light has a non-finite world position; skipping");
            continue;
        }

        float innerAngle = std::clamp(sl.Light.CutOffAngleRadians, 0.0f, glm::pi<float>());
        float outerAngle = std::clamp(sl.Light.OuterCutOffAngleRadians, 0.0f, glm::pi<float>());
        if (innerAngle > outerAngle)
            std::swap(innerAngle, outerAngle);

        GPULight gpuLight{};
        gpuLight.Type = static_cast<uint32_t>(LightType::Spot);
        gpuLight.Position = position;
        gpuLight.Direction = GetWorldLightDirection(tsc.WorldTransform, sl.Light.Direction);
        gpuLight.Color = SanitizeLightColor(sl.Light.Color, "spot light");
        gpuLight.Intensity = SanitizeNonNegative(sl.Light.Intensity, "spot light intensity");
        gpuLight.Range = std::max(SanitizeNonNegative(sl.Light.Radius, "spot light radius"), 0.01f);
        gpuLight.InnerConeCos = glm::cos(innerAngle);
        gpuLight.OuterConeCos = glm::cos(outerAngle);
        sceneLights.push_back(gpuLight);
    }

    // TODO: Add area light when they are implemented

    return sceneLights;
}

static AABB CalculateWorldAABB(const AABB& localAABB, const glm::mat4& worldTransform)
{
    KBR_TRACY_FUNCTION();

    AABB worldAABB;

    const glm::mat3 rotScaleMatrix = glm::mat3(worldTransform);

    glm::mat3 absRotScaleMat;
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            absRotScaleMat[col][row] = std::abs(rotScaleMatrix[col][row]);
        }
    }

    const glm::vec3 localMin = localAABB.Min;
    const glm::vec3 localMax = localAABB.Max;

    const glm::vec3 worldCenter = glm::vec3(worldTransform * glm::vec4((localMin + localMax) * 0.5f, 1.0f));

    const glm::vec3 localExtents = (localMax - localMin) * 0.5f;

    const glm::vec3 worldExtents = absRotScaleMat * localExtents;

    worldAABB.Min = worldCenter - worldExtents;
    worldAABB.Max = worldCenter + worldExtents;

    return worldAABB;
}

std::pair<std::pmr::vector<RenderObject>, std::pmr::set<Ref<Material>>> Renderer::GetRenderObjectsAndUniqueMaterialsFromScene(const Scene& scene, std::pmr::memory_resource* arena)
{
    KBR_TRACY_FUNCTION();

    static uint32_t renderObjectCountFromLastFrame = 0;

    std::pmr::vector<RenderObject> renderObjects(arena);
    std::pmr::set<Ref<Material>> uniqueMaterials(arena);
    renderObjects.reserve(renderObjectCountFromLastFrame);

    uint32_t entityCount = 0;

    const auto meshView = scene.m_Registry.view<TransformComponent, StaticMeshComponent, TagComponent>();
    for (const auto entity : meshView) {
        auto& transform = meshView.get<TransformComponent>(entity);
        auto& staticMesh = meshView.get<StaticMeshComponent>(entity);
        if (!staticMesh.Visible || !staticMesh.StaticMesh /* || !staticMesh.MeshMaterial*/)
            continue;

        if (!staticMesh.StaticMesh->IsReady())
            continue;

        RenderObject renderObject{};
        // renderObject.Transform = transform.GetTransform();
        renderObject.Transform = transform.WorldTransform;
        renderObject.Mesh = staticMesh.StaticMesh;
        renderObject.Material = staticMesh.MeshMaterial;
        renderObject.EntityID = static_cast<uint32_t>(entity);
        renderObject.CastShadows = staticMesh.CastShadows;
        renderObject.DebugName = meshView.get<TagComponent>(entity).Tag;

        renderObject.WorldAABB = CalculateWorldAABB(staticMesh.StaticMesh->GetBoundingBox(), renderObject.Transform);

        renderObject.UBOIndex = entityCount++;

        renderObjects.push_back(renderObject);
        if (renderObject.Material)
            uniqueMaterials.insert(renderObject.Material);
    }

    const auto skinnedView = scene.m_Registry.view<TransformComponent, SkinnedMeshComponent, TagComponent>();
    for (const auto entity : skinnedView) {
        auto& transform = skinnedView.get<TransformComponent>(entity);
        auto& skinnedMesh = skinnedView.get<SkinnedMeshComponent>(entity);
        if (!skinnedMesh.Visible || !skinnedMesh.Mesh)
            continue;

        RenderObject renderObject{};
        renderObject.Transform = transform.WorldTransform;
        renderObject.Material = skinnedMesh.Material;
        renderObject.EntityID = static_cast<uint32_t>(entity);
        renderObject.CastShadows = skinnedMesh.CastShadows;
        renderObject.DebugName = skinnedView.get<TagComponent>(entity).Tag;

        renderObject.WorldAABB = CalculateWorldAABB(skinnedMesh.Mesh->GetBoundingBox(), renderObject.Transform);

        const UUID entityUUID = scene.m_Registry.get<IDComponent>(entity).ID;
        const std::optional<SkinnedDrawView> skinnedMeshDataOpt = s_Data->SkinningSystem.FindMesh(entityUUID);
        if (!skinnedMeshDataOpt.has_value())
        {
            Log::CoreWarn("Skipping skinned mesh render object for entity {}: no runtime skinning instance",
                          static_cast<uint32_t>(entity));
            continue;
        }

        const SkinnedDrawView skinnedMeshData = skinnedMeshDataOpt.value();

        renderObject.Skinned = SkinnedDraw{
            .VertexBuffer = skinnedMeshData.VertexBuffer,
            .VertexOffset = skinnedMeshData.VertexOffsetBytes,
            .VertexCount = skinnedMeshData.VertexCount,
            .IndexBuffer = skinnedMeshData.IndexBuffer,
            .IndexOffset = skinnedMeshData.IndexOffsetBytes,
            .IndexCount = skinnedMeshData.IndexCount,
            .SkinVersion = skinnedMeshData.SkinVersion
        };

        renderObject.UBOIndex = entityCount++;

        renderObjects.push_back(renderObject);
        if (renderObject.Material)
            uniqueMaterials.insert(renderObject.Material);
    }

    renderObjectCountFromLastFrame = static_cast<uint32_t>(renderObjects.size());

    return { renderObjects, uniqueMaterials };
}

std::vector<LineVertex> Renderer::GetAIPerceptionLineVerticesFromScene(const Scene& scene)
{
    KBR_TRACY_FUNCTION();

    std::vector<LineVertex> vertices;
    const auto perceptionView = scene.m_Registry.view<TransformComponent, AIPerceptionComponent>();

    for (const entt::entity handle : perceptionView)
    {
        const TransformComponent& transform = perceptionView.get<TransformComponent>(handle);
        const AIPerceptionComponent& perception =
            perceptionView.get<AIPerceptionComponent>(handle);

        const glm::vec3 feet = glm::vec3(transform.WorldTransform[3]);
        const glm::vec3 forward = glm::quat(transform.Rotation) * glm::vec3(0.0f, 0.0f, 1.0f);

        AIPerceptionDebugHelpers::AppendConeLines(vertices, feet, forward,
            perception.SightRadius, perception.LoseRadius,
            glm::radians(perception.FieldOfViewDegrees), perception.EyeHeight);

        const AIBlackboardComponent* blackboard = scene.m_Registry.try_get<AIBlackboardComponent>(handle);
        if (!blackboard)
            continue;

        const glm::vec3 eye = feet + glm::vec3(0.0f, perception.EyeHeight, 0.0f);
        const UUID* targetID = blackboard->Get<UUID>(perception.TargetKey);

        if (targetID && targetID->IsValid())
        {
            const Entity target = scene.TryGetEntityByUUID(*targetID);
            if (target && target.HasComponent<TransformComponent>())
            {
                const glm::vec3 targetEye =
                    glm::vec3(target.GetComponent<TransformComponent>().WorldTransform[3]) +
                    glm::vec3(0.0f, perception.EyeHeight, 0.0f);

                const bool* hasLineOfSight = blackboard->Get<bool>(AI::HasLineOfSight);
                const bool visible = !hasLineOfSight || *hasLineOfSight;

                ColliderDebugHelpers::AddLine(vertices, eye, targetEye,
                    visible ? AIPerceptionDebugHelpers::SightColor
                            : glm::vec3(1.0f, 0.2f, 0.2f));
            }
        }
        else if (const glm::vec3* lastKnown =
                     blackboard->Get<glm::vec3>(AI::LastKnownPosition))
        {
            const glm::vec3 lastEye = *lastKnown + glm::vec3(0.0f, perception.EyeHeight, 0.0f);
            ColliderDebugHelpers::AddLine(vertices, eye, lastEye,
                                          AIPerceptionDebugHelpers::LoseColor);
        }
    }

    return vertices;
}

std::vector<LineVertex> Renderer::GetColliderLineVerticesFromScene(const Scene& scene)
{
    KBR_TRACY_FUNCTION();

    std::vector<LineVertex> vertices;
    vertices.reserve(4096);

    const auto boxView = scene.m_Registry.view<TransformComponent, BoxCollider3DComponent>();
    for (const auto entity : boxView) {
        const auto& transform = boxView.get<TransformComponent>(entity);
        const auto& collider = boxView.get<BoxCollider3DComponent>(entity);
        const glm::mat4 base =
            GetWorldTransformWithoutScale(transform) * glm::translate(glm::mat4(1.0f), collider.Offset);
        ColliderDebugHelpers::AddBoxLines(vertices, base, collider.Size);
    }

    const auto sphereView = scene.m_Registry.view<TransformComponent, SphereCollider3DComponent>();
    for (const auto entity : sphereView) {
        const auto& transform = sphereView.get<TransformComponent>(entity);
        const auto& collider = sphereView.get<SphereCollider3DComponent>(entity);
        const glm::mat4 base =
            GetWorldTransformWithoutScale(transform) * glm::translate(glm::mat4(1.0f), collider.Offset);
        ColliderDebugHelpers::AddCircleLines(vertices, base, 0, 1, collider.Radius);
        ColliderDebugHelpers::AddCircleLines(vertices, base, 1, 2, collider.Radius);
        ColliderDebugHelpers::AddCircleLines(vertices, base, 2, 0, collider.Radius);
    }

    const auto capsuleView = scene.m_Registry.view<TransformComponent, CapsuleCollider3DComponent>();
    for (const auto entity : capsuleView) {
        const auto& transform = capsuleView.get<TransformComponent>(entity);
        const auto& collider = capsuleView.get<CapsuleCollider3DComponent>(entity);
        const glm::mat4 base =
            GetWorldTransformWithoutScale(transform) * glm::translate(glm::mat4(1.0f), collider.Offset);
        ColliderDebugHelpers::AddCapsuleLines(vertices, base, collider.Radius, collider.Height * 0.5f);
    }

    const auto meshColliderView = scene.m_Registry.view<TransformComponent, MeshCollider3DComponent>();
    for (const auto entity : meshColliderView) {
        const auto& transform = meshColliderView.get<TransformComponent>(entity);
        const auto& collider = meshColliderView.get<MeshCollider3DComponent>(entity);

        Ref<Mesh> mesh = collider.Mesh;
        if (!mesh && scene.m_Registry.all_of<StaticMeshComponent>(entity)) {
            mesh = scene.m_Registry.get<StaticMeshComponent>(entity).StaticMesh;
        }
        if (!mesh || mesh->GetVertices().empty()) {
            continue;
        }

        glm::vec3 minPoint(std::numeric_limits<float>::max());
        glm::vec3 maxPoint(-std::numeric_limits<float>::max());
        for (const auto& vertex : mesh->GetVertices()) {
            minPoint = glm::min(minPoint, vertex.Position);
            maxPoint = glm::max(maxPoint, vertex.Position);
        }
        const glm::vec3 halfExtents = (maxPoint - minPoint) * 0.5f;
        const glm::vec3 center = (maxPoint + minPoint) * 0.5f;

        const glm::mat4 base =
            GetWorldTransformWithoutScale(transform) * glm::translate(glm::mat4(1.0f), collider.Offset + center);
        ColliderDebugHelpers::AddBoxLines(vertices, base, halfExtents);
    }

    return vertices;
}

RenderObjectContainer Renderer::FrustumCullRenderObjects(const RenderObjectContainer& renderObjects,
                                                                   const Frustum& frustum,
                                                                   std::pmr::memory_resource* arena)
{
    KBR_TRACY_FUNCTION();

    RenderObjectContainer culledObjects(arena);
    culledObjects.reserve(renderObjects.size());

    for (const auto& renderObject : renderObjects) {
        if (renderObject.WorldAABB.IsInsideFrustum(frustum)) {
            culledObjects.push_back(renderObject);
        }
    }

    return culledObjects;
}

void Renderer::CompileAndExecuteRenderGraph(const RenderPacket& packet,
                                            const vk::raii::CommandBuffer& cmd,
                                            const uint32_t frameIndex,
                                            const uint32_t currentImage,
                                            std::pmr::memory_resource* frameArena)
{
    KBR_TRACY_FUNCTION();

    const std::vector<LineVertex>& debugLineVertices = packet.DebugLines;

    s_Data->RenderGraph.Clear();

    const vk::Viewport viewport{ .x = 0.0f, .y = 0.0f, .width = packet.RenderSize.x, .height = packet.RenderSize.y, .minDepth = 0.0f, .maxDepth = 1.0f };
    const vk::Rect2D renderArea{
        .offset = { .x = 0, .y = 0 }, .extent = { .width = static_cast<uint32_t>(packet.RenderSize.x), .height = static_cast<uint32_t>(packet.RenderSize.y) }
    };
    /*const uint32_t outputWidth = static_cast<uint32_t>(s_Data->OutputSize.x);
    const uint32_t outputHeight = static_cast<uint32_t>(s_Data->OutputSize.y);*/

    using namespace RenderGraph;

    constexpr ImageState undefinedState{ 
        .Layout = vk::ImageLayout::eUndefined,
        .Stages = vk::PipelineStageFlagBits2::eTopOfPipe,
        .Access = vk::AccessFlags2{} 
    };
    const auto stateForLayout = [](const vk::ImageLayout layout,
                                   const vk::PipelineStageFlags2 fallbackStages,
                                   const vk::AccessFlags2 fallbackAccess) {
        if (layout == vk::ImageLayout::eUndefined)
            return ImageState{ .Layout = layout,
                               .Stages = vk::PipelineStageFlagBits2::eTopOfPipe,
                               .Access = vk::AccessFlags2{} };
        return ImageState{ .Layout = layout, .Stages = fallbackStages, .Access = fallbackAccess };
    };
    const ImageState depthState =
        s_Data->DepthImage.CurrentLayout == vk::ImageLayout::eUndefined
            ? undefinedState
            : s_Data->DepthImage.CurrentLayout == vk::ImageLayout::eShaderReadOnlyOptimal
            ? ImageState{
                .Layout = s_Data->DepthImage.CurrentLayout,
                .Stages = vk::PipelineStageFlagBits2::eFragmentShader,
                .Access = vk::AccessFlagBits2::eShaderRead
            }
            : ImageState{
                .Layout = s_Data->DepthImage.CurrentLayout,
                .Stages = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                          vk::PipelineStageFlagBits2::eLateFragmentTests,
                .Access = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                          vk::AccessFlagBits2::eDepthStencilAttachmentWrite
            };
    const ImageState normalState = stateForLayout(
        s_Data->NormalImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState motionState = stateForLayout(
        s_Data->MotionImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState reactiveState = stateForLayout(
        s_Data->ReactiveImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState shadowState = stateForLayout(
        s_Data->ShadowMap.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState gtaoScratchState = stateForLayout(
        s_Data->GTAOScratchImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderRead);

    const ImageState gtaoState{
        .Layout = s_Data->GTAOImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::ImageLayout::eUndefined
                      : s_Data->GTAOImage.CurrentLayout,
        .Stages = s_Data->GTAOImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::PipelineStageFlagBits2::eTopOfPipe : vk::PipelineStageFlagBits2::eFragmentShader,
        .Access = s_Data->GTAOImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::AccessFlags2{} : vk::AccessFlagBits2::eShaderRead
    };
    const ImageState pickingState{ 
        .Layout = s_Data->PickingImage.CurrentLayout == vk::ImageLayout::eUndefined
                      ? vk::ImageLayout::eUndefined
                      : s_Data->PickingImage.CurrentLayout,
        .Stages = s_Data->PickingImage.CurrentLayout == vk::ImageLayout::eTransferSrcOptimal ? vk::PipelineStageFlagBits2::eTransfer : vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .Access = s_Data->PickingImage.CurrentLayout == vk::ImageLayout::eTransferSrcOptimal ? vk::AccessFlagBits2::eTransferRead : vk::AccessFlagBits2::eColorAttachmentWrite 
    };
    const ImageState outputState{ .Layout = s_Data->OutputImage.CurrentLayout == vk::ImageLayout::eUndefined
                                                ? vk::ImageLayout::eUndefined
                                                : s_Data->OutputImage.CurrentLayout,
                                  .Stages = s_Data->OutputImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::PipelineStageFlagBits2::eTopOfPipe : vk::PipelineStageFlagBits2::eFragmentShader,
                                  .Access = s_Data->OutputImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::AccessFlags2{} : vk::AccessFlagBits2::eShaderRead
    };
    const ImageState finalState{ 
        .Layout = s_Data->FinalImage.CurrentLayout == vk::ImageLayout::eUndefined ? vk::ImageLayout::eUndefined
                      : s_Data->FinalImage.CurrentLayout, 
        .Stages = s_Data->FinalImage.CurrentLayout == vk::ImageLayout::eUndefined
                      ? vk::PipelineStageFlagBits2::eTopOfPipe
                      : vk::PipelineStageFlagBits2::eFragmentShader, 
        .Access = s_Data->FinalImage.CurrentLayout == vk::ImageLayout::eUndefined
                      ? vk::AccessFlags2{}
                      : vk::AccessFlagBits2::eShaderRead
    };

    const ImageState colorState = stateForLayout(
        s_Data->ColorImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState accumState = stateForLayout(
        s_Data->Transparency.AccumulationImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState revealState = stateForLayout(
        s_Data->Transparency.RevealageImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState distortState = stateForLayout(
        s_Data->Transparency.DistortionImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState resolveState = stateForLayout(
        s_Data->ResolveImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState bloomMaskState = stateForLayout(
        s_Data->BloomMaskImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState bloomState = stateForLayout(
        s_Data->Bloom.CurrentLayout,
        vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState compositeState = stateForLayout(
        s_Data->CompositeImage.CurrentLayout,
        vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderRead);
    const ImageState omniShadowState = stateForLayout(
        s_Data->PointShadowMap.CurrentLayout,
vk::PipelineStageFlagBits2::eFragmentShader,
        vk::AccessFlagBits2::eShaderRead);

    constexpr vk::ImageSubresourceRange depthRange{ .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                                    .baseMipLevel = 0,
                                                    .levelCount = 1,
                                                    .baseArrayLayer = 0,
                                                    .layerCount = 1 };
    constexpr vk::ImageSubresourceRange colorRange{ .aspectMask = vk::ImageAspectFlagBits::eColor,
                                                    .baseMipLevel = 0,
                                                    .levelCount = 1,
                                                    .baseArrayLayer = 0,
                                                    .layerCount = 1 };
    constexpr vk::ImageSubresourceRange shadowRange{ .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                                     .baseMipLevel = 0,
                                                     .levelCount = 1,
                                                     .baseArrayLayer = 0,
                                                     .layerCount = ShadowMap::CascadeCount };
    const vk::ImageSubresourceRange bloomRange{ .aspectMask = vk::ImageAspectFlagBits::eColor,
                                                .baseMipLevel = 0,
                                                .levelCount = packet.Settings.BloomMipLevels,
                                                .baseArrayLayer = 0,
                                                .layerCount = 1 };
    constexpr vk::ImageSubresourceRange omniShadowRange{
        .aspectMask = vk::ImageAspectFlagBits::eDepth,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = PointShadowMap::LayerCount
    };

    {
        KBR_TRACY_SCOPE("Rendergraph Compilation");

        const auto hDepth = s_Data->RenderGraph.ImportImage(*s_Data->DepthImage.Image, depthState, depthRange);
        const auto hNormal = s_Data->RenderGraph.ImportImage(*s_Data->NormalImage.Image, normalState, colorRange);
        const auto hMotion = s_Data->RenderGraph.ImportImage(*s_Data->MotionImage.Image, motionState, colorRange);
        const auto hReactive = s_Data->RenderGraph.ImportImage(*s_Data->ReactiveImage.Image, reactiveState, colorRange);
        const auto hShadow = s_Data->RenderGraph.ImportImage(*s_Data->ShadowMap.Image, shadowState, shadowRange);
        const auto hGTAO = s_Data->RenderGraph.ImportImage(*s_Data->GTAOImage.Image, gtaoState, colorRange);
        const auto hGTAOScratch =
            s_Data->RenderGraph.ImportImage(*s_Data->GTAOScratchImage.Image, gtaoScratchState, colorRange);
        const auto hColor = s_Data->RenderGraph.ImportImage(*s_Data->ColorImage.Image, colorState, colorRange);
        const auto hPicking = s_Data->RenderGraph.ImportImage(*s_Data->PickingImage.Image, pickingState, colorRange);
        const auto hAccum = s_Data->RenderGraph.ImportImage(*s_Data->Transparency.AccumulationImage.Image, accumState, colorRange);
        const auto hReveal = s_Data->RenderGraph.ImportImage(*s_Data->Transparency.RevealageImage.Image, revealState, colorRange);
        const auto hDistort = s_Data->RenderGraph.ImportImage(*s_Data->Transparency.DistortionImage.Image, distortState, colorRange);
        const auto hResolve = s_Data->RenderGraph.ImportImage(*s_Data->ResolveImage.Image, resolveState, colorRange);
        const auto hBloomMask = s_Data->RenderGraph.ImportImage(*s_Data->BloomMaskImage.Image, bloomMaskState, colorRange);
        const auto hBloom = s_Data->RenderGraph.ImportImage(*s_Data->Bloom.Image, bloomState, bloomRange);
        const auto hComposite = s_Data->RenderGraph.ImportImage(*s_Data->CompositeImage.Image, compositeState, colorRange);
        const auto hOutput = s_Data->RenderGraph.ImportImage(*s_Data->OutputImage.Image, outputState, colorRange);
        const auto hFinal = s_Data->RenderGraph.ImportImage(*s_Data->FinalImage.Image, finalState, colorRange);

        BufferHandle hClusterGrid{};
        BufferHandle hClusterIndices{};
        if (packet.ClusteredLightingActiveThisFrame)
        {
            constexpr BufferState computeReadWriteState{
                .Stages = vk::PipelineStageFlagBits2::eComputeShader,
                .Access = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite };

            hClusterGrid    = s_Data->RenderGraph.ImportBuffer(s_Data->StorageBuffers[currentImage].ClusterGrid->GetBuffer(), computeReadWriteState);
            hClusterIndices = s_Data->RenderGraph.ImportBuffer(s_Data->StorageBuffers[currentImage].ClusterLightIndices->GetBuffer(), computeReadWriteState);
        }
        
        ImageHandle hPointShadow{};
        if (s_Data->PointShadowMap.Enabled)
        {
            hPointShadow = s_Data->RenderGraph.ImportImage(*s_Data->PointShadowMap.Image, omniShadowState, omniShadowRange);
        }
        
        s_Data->AnimationSystem.AddPasses(s_Data->RenderGraph, frameIndex);
        s_Data->SkinningSystem.AddPasses(s_Data->RenderGraph, frameIndex);

        s_Data->RenderGraph.AddPass("Depth Pre-Pass", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Write(hDepth,
                          vk::ImageLayout::eDepthAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                          vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
            builder.Write(hNormal,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hMotion,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            return [&](const vk::raii::CommandBuffer& execCmd) {
                Renderer::RenderPrePass(execCmd, frameIndex, packet, currentImage, frameArena);
            };
        });

        s_Data->RenderGraph.AddPass("Shadow Pass", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Write(hShadow,
                          vk::ImageLayout::eDepthAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                          vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
            return [=](const vk::raii::CommandBuffer& execCmd) {
                Renderer::RenderShadowPass(execCmd, frameIndex, packet, frameArena);
            };
        });
        
        if (packet.OmniShadowsActive)
        {
            s_Data->RenderGraph.AddPass("Omni Shadow Pass", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
                {
                    builder.Write(hPointShadow,
                                  vk::ImageLayout::eDepthAttachmentOptimal,
                                  vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                  vk::PipelineStageFlagBits2::eLateFragmentTests,
                                  vk::AccessFlagBits2::eDepthStencilAttachmentWrite);

                    return [=](const vk::raii::CommandBuffer& execCmd)
                    {
                        Renderer::RenderOmniShadowPass(execCmd, frameIndex, packet, frameArena);
                    };
                });
        }

        s_Data->RenderGraph.AddPass("GTAO Compute", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            if (packet.GTAOEnabledThisFrame) {
                builder.Read(hNormal,
                             vk::ImageLayout::eShaderReadOnlyOptimal,
                             vk::PipelineStageFlagBits2::eComputeShader,
                             vk::AccessFlagBits2::eShaderRead);
                builder.Read(hDepth,
                             vk::ImageLayout::eShaderReadOnlyOptimal,
                             vk::PipelineStageFlagBits2::eComputeShader,
                             vk::AccessFlagBits2::eShaderRead);
                builder.Write(hGTAO,
                              vk::ImageLayout::eGeneral,
                              vk::PipelineStageFlagBits2::eComputeShader,
                              vk::AccessFlagBits2::eShaderStorageWrite);

                if (packet.Settings.UseBlurredGTAO) {
                    builder.Write(hGTAOScratch,
                                  vk::ImageLayout::eGeneral,
                                  vk::PipelineStageFlagBits2::eComputeShader,
                                  vk::AccessFlagBits2::eShaderStorageWrite);
                }
            }
            else {
                builder.Write(hGTAO,
                              vk::ImageLayout::eTransferDstOptimal,
                              vk::PipelineStageFlagBits2::eTransfer,
                              vk::AccessFlagBits2::eTransferWrite);
            }
            return [&](const vk::raii::CommandBuffer& execCmd) { Renderer::RenderGTAO(execCmd, frameIndex, currentImage, packet); };
        });
        
        if (packet.ClusteredLightingActiveThisFrame)
        {
            s_Data->RenderGraph.AddPass("Light Culling", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
                builder.Write(hClusterGrid,    vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
                builder.Write(hClusterIndices, vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
                return [&](const vk::raii::CommandBuffer& execCmd) {
                    RenderLightCulling(execCmd, frameIndex, currentImage, packet);
                };
            });
        }

        s_Data->RenderGraph.AddPass("Opaque", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Read(hShadow,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hGTAO,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            if (hPointShadow)
            {
                builder.Read(hPointShadow,
                             vk::ImageLayout::eShaderReadOnlyOptimal,
                             vk::PipelineStageFlagBits2::eFragmentShader,
                             vk::AccessFlagBits2::eShaderRead);
            }
            if (hClusterGrid && hClusterIndices)
            {
                builder.Read(hClusterGrid,    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
                builder.Read(hClusterIndices, vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
            }

            builder.Write(hColor,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hPicking,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);

            // Depth is read (loadOp = load) and written
            builder.Write(hDepth,
                          vk::ImageLayout::eDepthAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                          vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                          vk::AccessFlagBits2::eDepthStencilAttachmentRead);

            return [=](const vk::raii::CommandBuffer& execCmd) {
                Renderer::RenderOpaque(execCmd, frameIndex, packet, currentImage, viewport, renderArea);
            };
        });

        s_Data->RenderGraph.AddPass("Grass", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            // We write to color and motion, and we restore Depth to optimal write for depth testing
            builder.Write(hColor,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hMotion,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hDepth,
                          vk::ImageLayout::eDepthAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                          vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                          vk::AccessFlagBits2::eDepthStencilAttachmentRead);

            const bool grassSupported = s_Data->GrassSystem.IsSupported();

            return [=](const vk::raii::CommandBuffer& execCmd)
            {
                execCmd.endQuery(s_Data->PipelineStatisticsQueryPools[frameIndex], 0);

                // The mesh statistics pool only exists on devices with mesh shaders, and grass rendering also
                // requires shader objects and descriptor buffers.
                if (grassSupported)
                {
                    execCmd.beginQuery(s_Data->MeshPipelineStatisticsQueryPools[frameIndex], 0, {});

                    RenderGrass(execCmd, frameIndex, packet);

                    execCmd.endQuery(s_Data->MeshPipelineStatisticsQueryPools[frameIndex], 0);
                }

                execCmd.beginQuery(s_Data->PipelineStatisticsQueryPools[frameIndex], 1, {});
            };
        });
        
        s_Data->RenderGraph.AddPass("Particles", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Write(hColor,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hReactive,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Read(hDepth,
                         vk::ImageLayout::eDepthReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eShaderRead);

            return [&](const vk::raii::CommandBuffer& execCmd) { Renderer::RenderParticles(execCmd, frameIndex, packet); };
        });

        s_Data->RenderGraph.AddPass("Transparent", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Read(hDepth,
                         vk::ImageLayout::eDepthAttachmentOptimal,
                         vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
                         vk::AccessFlagBits2::eDepthStencilAttachmentRead);
            builder.Read(hShadow,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            if (hPointShadow)
            {
                builder.Read(hPointShadow,
                             vk::ImageLayout::eShaderReadOnlyOptimal,
                             vk::PipelineStageFlagBits2::eFragmentShader,
                             vk::AccessFlagBits2::eShaderRead);
            }
            if (hClusterGrid && hClusterIndices)
            {
                builder.Read(hClusterGrid,    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
                builder.Read(hClusterIndices, vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
            }
            
            builder.Write(hAccum,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hReveal,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hDistort,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);

            // Debug line overlays (physics colliders, mesh AABBs, and AI
            // perception) render into the opaque color target from within this
            // pass, so declare the color write here as well.
            builder.Write(hColor,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hReactive,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);

            return [=](const vk::raii::CommandBuffer& execCmd) {
                Renderer::RenderTransparent(execCmd, frameIndex, packet, currentImage, viewport, renderArea);
                Renderer::RenderDebugLines(execCmd, debugLineVertices, currentImage, viewport, renderArea);
            };
        });

        s_Data->RenderGraph.AddPass("Transparency Resolve", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Read(hColor,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hDepth,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hAccum,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hReveal,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hDistort,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);

            builder.Write(hResolve,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);
            builder.Write(hBloomMask,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);

            return [=](const vk::raii::CommandBuffer& execCmd) {
                Renderer::ResolveTransparencyPass(execCmd, frameIndex, currentImage, viewport, renderArea);
            };
        });

        s_Data->RenderGraph.AddPass("Bloom", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Read(hResolve,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hBloomMask,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Write(hBloom,
                          vk::ImageLayout::eGeneral,
                          vk::PipelineStageFlagBits2::eComputeShader,
                          vk::AccessFlagBits2::eShaderStorageWrite);

            return [&](const vk::raii::CommandBuffer& execCmd) { Renderer::ApplyBloom(execCmd, frameIndex, packet); };
        });

        const bool useFsrInput = packet.Settings.Upscaling == UpscalerType::FSR3;
        const auto hUpscaleInput = useFsrInput ? hResolve : hComposite;

        if (!useFsrInput)
        {
            s_Data->RenderGraph.AddPass("Anti-Aliasing", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
            {
                builder.Read(hResolve,
                             vk::ImageLayout::eShaderReadOnlyOptimal,
                             vk::PipelineStageFlagBits2::eFragmentShader,
                             vk::AccessFlagBits2::eShaderRead);
                builder.Write(hComposite,
                              vk::ImageLayout::eColorAttachmentOptimal,
                              vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                              vk::AccessFlagBits2::eColorAttachmentWrite);

                if (packet.Settings.AntiAliasing == AntiAliasingMode::SMAA)
                {
                    const auto hSMAAEdges = s_Data->RenderGraph.ImportImage(*s_Data->SMAAResources.EdgesImage.Image, undefinedState, colorRange);
                    const auto hSMAABlend = s_Data->RenderGraph.ImportImage(*s_Data->SMAAResources.BlendImage.Image, undefinedState, colorRange);

                    builder.Write(hSMAAEdges,
                                  vk::ImageLayout::eColorAttachmentOptimal,
                                  vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                  vk::AccessFlagBits2::eColorAttachmentWrite);
                    builder.Write(hSMAABlend,
                                  vk::ImageLayout::eColorAttachmentOptimal,
                                  vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                  vk::AccessFlagBits2::eColorAttachmentWrite);
                }

                return [&](const vk::raii::CommandBuffer& execCmd) { Renderer::ApplyAntiAliasing(execCmd, frameIndex, packet); };
            });
        }

        s_Data->RenderGraph.AddPass("Upscaling", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
        {
            builder.Read(hUpscaleInput,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hDepth,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hMotion,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hReactive,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);

            builder.Write(hOutput,
                          vk::ImageLayout::eGeneral,
                          vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer,
                          vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite);

            return [=](const vk::raii::CommandBuffer& execCmd)
            {
                Renderer::ApplyUpscaling(execCmd, frameIndex, packet);
            };
        });

        s_Data->RenderGraph.AddPass("Tonemapping", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
        {
            builder.Read(hOutput,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Read(hBloom,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            builder.Write(hFinal,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentWrite);

            return [=](const vk::raii::CommandBuffer& execCmd)
            {
                Renderer::ApplyTonemapping(execCmd, frameIndex, packet);
            };
        });

        s_Data->RenderGraph.AddPass("Game UI", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
        {
            builder.Write(hFinal,
                          vk::ImageLayout::eColorAttachmentOptimal,
                          vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                          vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);

            return [=](const vk::raii::CommandBuffer& execCmd)
            {
                RenderGameUI(execCmd, frameIndex, packet);
            };
        });

        s_Data->RenderGraph.AddPass("Presentation", [&](Graph::PassBuilder& builder) -> PassExecuteFunction {
            builder.Read(hFinal,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::PipelineStageFlagBits2::eFragmentShader,
                         vk::AccessFlagBits2::eShaderRead);
            return [](const vk::raii::CommandBuffer&) {};
        });

        s_Data->RenderGraph.AddPass("Mouse Picking", [&](Graph::PassBuilder& builder) -> PassExecuteFunction
        {
            builder.Read(hPicking,
                         vk::ImageLayout::eTransferSrcOptimal,
                         vk::PipelineStageFlagBits2::eTransfer,
                         vk::AccessFlagBits2::eTransferRead);
            return [=](const vk::raii::CommandBuffer& execCmd)
            {
                Renderer::HandleMousePickingReadback(execCmd);
            };
        });

        s_Data->RenderGraph.Compile();
    }
    {
        KBR_TRACY_SCOPE("Rendergraph Execution");

        s_Data->RenderGraph.Execute(cmd);
    }

    s_Data->DepthImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->NormalImage.CurrentLayout =
        packet.GTAOEnabledThisFrame ? vk::ImageLayout::eShaderReadOnlyOptimal
            : vk::ImageLayout::eColorAttachmentOptimal;
    s_Data->MotionImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->ShadowMap.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    if (s_Data->PointShadowMap.Enabled)
        s_Data->PointShadowMap.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->ReactiveImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->PickingImage.CurrentLayout = vk::ImageLayout::eTransferSrcOptimal;
    s_Data->OutputImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->FinalImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->ColorImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->Transparency.AccumulationImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->Transparency.RevealageImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->Transparency.DistortionImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->ResolveImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->BloomMaskImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    s_Data->Bloom.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    if (packet.Settings.Upscaling == UpscalerType::Native)
        s_Data->CompositeImage.CurrentLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
}

void Renderer::RenderShadowPass(const vk::raii::CommandBuffer& cmd,
                                const uint32_t frameIndex,
                                const RenderPacket& packet,
                                std::pmr::memory_resource* arena)
{
    KBR_TRACY_FUNCTION();

    const RenderObjectContainer& renderObjects = packet.AllObjects;

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ShadowBegin));

    /*vk::ImageMemoryBarrier2 barrier = { .srcStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                                        vk::PipelineStageFlagBits2::eLateFragmentTests,
                                        .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
                                        .dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                                        vk::PipelineStageFlagBits2::eLateFragmentTests,
                                        .dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
                                        .oldLayout = vk::ImageLayout::eUndefined,
                                        .newLayout = vk::ImageLayout::eDepthAttachmentOptimal,
                                        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
                                        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
                                        .image = s_Data->ShadowMap.Image,
                                        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                                                              .baseMipLevel = 0,
                                                              .levelCount = 1,
                                                              .baseArrayLayer = 0,
                                                              .layerCount = ShadowMap::CascadeCount } };

    const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                .imageMemoryBarrierCount = 1,
                                                .pImageMemoryBarriers = &barrier };

    cmd.pipelineBarrier2(dependencyInfo);*/

    // Bind the default variant once so the pipeline layout is bound before the
    // per-cascade push constants are recorded. Buckets rebind as needed.
    s_Data->ShadowMap.Pipeline->Bind(cmd);
    cmd.setDepthBias(packet.Settings.ShadowDepthBias.ConstantFactor,
                     packet.Settings.ShadowDepthBias.Clamp,
                     packet.Settings.ShadowDepthBias.SlopeFactor);

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = s_Data->ShadowMap.Size,
                                                         .height = s_Data->ShadowMap.Size } };

    static constexpr std::array<std::string_view, ShadowMap::CascadeCount> ShadowCascadePassLabels = {
        "Shadow Pass (Cascade 0)", "Shadow Pass (Cascade 1)", "Shadow Pass (Cascade 2)", "Shadow Pass (Cascade 3)"
    };

    // One light-space depth sort covers every cascade: all cascades share the
    // sun direction and only differ in their orthographic extents, so the
    // front-to-back order along the light axis is identical. Masked casters are
    // grouped by albedo texture/mesh once here as well. Filtering these lists
    // per cascade preserves the order, so no cascade needs its own sort.
    const glm::mat4& sortLightSpaceMatrix = s_Data->SceneUniformData.lightSpaceMatrices[0];
    std::pmr::vector<const RenderObject*> sortedOpaqueCasters(arena);
    std::pmr::vector<const RenderObject*> sortedMaskedCasters(arena);
    sortedOpaqueCasters.reserve(renderObjects.size());
    sortedMaskedCasters.reserve(renderObjects.size());

    for (const RenderObject& renderObject : renderObjects)
    {
        if (!renderObject.CastShadows)
            continue;
        if (renderObject.Material != nullptr && renderObject.Material->IsTransparent())
            continue;

        if (renderObject.Material != nullptr && renderObject.Material->IsMasked())
            sortedMaskedCasters.push_back(&renderObject);
        else
            sortedOpaqueCasters.push_back(&renderObject);
    }

    SortCasterBucket(sortedOpaqueCasters,
                     [&sortLightSpaceMatrix](const RenderObject& object)
                     {
                         const glm::vec4 clip =
                             sortLightSpaceMatrix * glm::vec4(object.WorldAABB.GetCenter(), 1.0f);
                         const float depth = clip.w != 0.0f ? clip.z / clip.w : clip.z;
                         return std::tuple{ depth, object.Mesh.get() };
                     });
    SortMaskedCasters(sortedMaskedCasters);

    for (uint32_t cascadeIndex = 0; cascadeIndex < ShadowMap::CascadeCount; ++cascadeIndex) 
    {
        KBR_TRACY_SCOPE("CSM Shadow Cascade Pass");
        const std::string_view label = ShadowCascadePassLabels[cascadeIndex];
        KBR_TRACY_ZONE_NAME(label.data(), label.size());
        
        vk::RenderingAttachmentInfo shadowMapDepthAttachmentInfo{
            .imageView = s_Data->ShadowMap.WriteImageViews[cascadeIndex],
            .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearDepthStencilValue{ .depth = 1.0f, .stencil = 0 }
        };

        const vk::RenderingInfo shadowMapRenderingInfo{ .renderArea = renderArea,
                                                        .layerCount = 1,
                                                        .colorAttachmentCount = 0,
                                                        .pColorAttachments = nullptr,
                                                        .pDepthAttachment = &shadowMapDepthAttachmentInfo };

        BeginRenderPassDebugLabel(cmd, label);
        KBR_TRACY_GPU_ZONE_TRANSIENT(Kerberos::GetTracyContext(), *cmd, label.data());
        cmd.beginRendering(shadowMapRenderingInfo);
        cmd.setViewport(0,
                        vk::Viewport{ .x = 0.0f,
                                      .y = 0.0f,
                                      .width = static_cast<float>(s_Data->ShadowMap.Size),
                                      .height = static_cast<float>(s_Data->ShadowMap.Size),
                                      .minDepth = 0.0f,
                                      .maxDepth = 1.0f });
        cmd.setScissor(0, renderArea);

        cmd.pushConstants<uint32_t>(
            *s_Data->ShadowMap.PipelineLayout, vk::ShaderStageFlagBits::eVertex, 0, { cascadeIndex });

        // Cull the pre-sorted casters into draw buckets. Filtering preserves
        // their order, so the cascade stays front-to-back without re-sorting.
        const Frustum frustum =
            Frustum::CreateFromViewProjection(s_Data->SceneUniformData.lightSpaceMatrices[cascadeIndex]);

        CasterBuckets buckets(arena);
        buckets.Opaque.reserve(sortedOpaqueCasters.size());
        buckets.Masked.reserve(sortedMaskedCasters.size());

        for (const RenderObject* renderObject : sortedOpaqueCasters)
        {
            if (renderObject->WorldAABB.IsInsideFrustum(frustum))
                buckets.Opaque.push_back(renderObject);
        }

        for (const RenderObject* renderObject : sortedMaskedCasters)
        {
            if (renderObject->WorldAABB.IsInsideFrustum(frustum))
                buckets.Masked.push_back(renderObject);
        }

        const auto drawBucket = [&](const std::pmr::vector<const RenderObject*>& bucket)
        {
            for (const RenderObject* renderObject : bucket)
            {
                const uint32_t dynamicOffset = static_cast<uint32_t>(renderObject->UBOIndex * s_Data->DynamicAlignment);

                cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                                       *s_Data->ShadowMap.PipelineLayout,
                                       0,
                                       { s_Data->DescriptorSets[frameIndex].scene,
                                         s_Data->TextureManager.GetGlobalDescriptorSet() },
                                       { dynamicOffset });

                RenderMesh(cmd, *renderObject);
            }
        };

        if (!buckets.Opaque.empty())
        {
            s_Data->ShadowMap.Pipeline->Bind(cmd);
            drawBucket(buckets.Opaque);
        }

        if (!buckets.Masked.empty())
        {
            s_Data->ShadowMap.MaskedPipeline->Bind(cmd);
            drawBucket(buckets.Masked);
        }

        cmd.endRendering();

        EndRenderPassDebugLabel(cmd);
    }

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ShadowEnd));
}

void Renderer::RenderOmniShadowPass(const vk::raii::CommandBuffer& cmd,
                                    uint32_t frameIndex,
                                    const RenderPacket& packet,
                                    std::pmr::memory_resource* arena)
{
    KBR_TRACY_FUNCTION();

    const RenderObjectContainer& renderObjects = packet.AllObjects;
    
    static constexpr std::array<glm::vec3, 6> FaceDirections = {
        glm::vec3( 1.0f,  0.0f,  0.0f),
        glm::vec3(-1.0f,  0.0f,  0.0f),
        glm::vec3( 0.0f,  1.0f,  0.0f),
        glm::vec3( 0.0f, -1.0f,  0.0f),
        glm::vec3( 0.0f,  0.0f,  1.0f),
        glm::vec3( 0.0f,  0.0f, -1.0f)
    };

    static constexpr std::array<glm::vec3, 6> FaceUps = {
        glm::vec3(0.0f, -1.0f,  0.0f),
        glm::vec3(0.0f, -1.0f,  0.0f),
        glm::vec3(0.0f,  0.0f,  1.0f),
        glm::vec3(0.0f,  0.0f, -1.0f),
        glm::vec3(0.0f, -1.0f,  0.0f),
        glm::vec3(0.0f, -1.0f,  0.0f)
    };
    
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::OmniShadowBegin));
    
    if (!packet.OmniShadowsActive || packet.PointShadowCasters.empty())
    {
        WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::OmniShadowEnd));
        return;
    }

    constexpr vk::Rect2D renderArea{
        .offset = { .x = 0, .y = 0 },
        .extent = { .width = PointShadowMap::Size, .height = PointShadowMap::Size } };

    // Bind the default variant once so the pipeline layout is bound before the
    // per-face push constants are recorded. Buckets rebind as needed.
    s_Data->PointShadowMap.Pipeline->Bind(cmd);
    cmd.setDepthBias(packet.Settings.PointShadowDepthBias.ConstantFactor,
                     packet.Settings.PointShadowDepthBias.Clamp,
                     packet.Settings.PointShadowDepthBias.SlopeFactor);

    CasterBuckets lightBuckets(arena);

    for (const PointShadowCaster& caster : packet.PointShadowCasters)
    {
        lightBuckets.Opaque.clear();
        lightBuckets.Masked.clear();

        for (const RenderObject& renderObject : renderObjects)
        {
            if (!renderObject.CastShadows)
                continue;
            if (renderObject.Material && renderObject.Material->IsTransparent())
                continue;

            // Skip the point light entity's own mesh
            // TODO: Does not work for submeshes
            if (renderObject.EntityID == caster.EntityID)
                continue;

            if (renderObject.WorldAABB.Contains(caster.Position))
            {
                const glm::vec3 size = renderObject.WorldAABB.GetSize();
                const float maxExtent = std::max(size.x, std::max(size.y, size.z));
                if (maxExtent <= caster.Far * 0.02f)
                    continue;
            }

            if (!IsAABBIntersectingSphere(
                    renderObject.WorldAABB, caster.Position, caster.Far))
                continue;

            if (renderObject.Material && renderObject.Material->IsMasked())
                lightBuckets.Masked.push_back(&renderObject);
            else
                lightBuckets.Opaque.push_back(&renderObject);
        }

        if (lightBuckets.Opaque.empty() && lightBuckets.Masked.empty())
            continue;

        SortCasterBucket(lightBuckets.Opaque, [&caster](const RenderObject& object){
            const glm::vec3 offset = object.WorldAABB.GetCenter() - caster.Position;
            return std::tuple{ glm::dot(offset, offset), object.Mesh.get() };
        });
        SortMaskedCasters(lightBuckets.Masked);

        const glm::mat4 lightProjection = glm::perspective(glm::radians(90.0f), 1.0f, caster.Near, caster.Far);

        for (uint32_t face = 0; face < PointShadowMap::FaceCount; ++face)
        {
            const glm::mat4 lightView = glm::lookAt(
                caster.Position,
                caster.Position + FaceDirections[face],
                FaceUps[face]);
            const glm::mat4 viewProjection = lightProjection * lightView;
            const Frustum faceFrustum =
                Frustum::CreateFromViewProjection(viewProjection);

            vk::RenderingAttachmentInfo depthAttachment{
                .imageView = *s_Data->PointShadowMap.FaceImageViews[
                    caster.Slot * PointShadowMap::FaceCount + face],
                .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
                .loadOp = vk::AttachmentLoadOp::eClear,
                .storeOp = vk::AttachmentStoreOp::eStore,
                .clearValue = vk::ClearDepthStencilValue{ .depth = 1.0f, .stencil = 0 } };

            const vk::RenderingInfo renderingInfo{
                .renderArea = renderArea,
                .layerCount = 1,
                .colorAttachmentCount = 0,
                .pColorAttachments = nullptr,
                .pDepthAttachment = &depthAttachment };

            const std::string omniShadowLabel = std::format("Omni Shadow Pass (slot: {}/face: {})", caster.Slot, face);
            BeginRenderPassDebugLabel(cmd, omniShadowLabel);
            KBR_TRACY_GPU_ZONE_TRANSIENT(Kerberos::GetTracyContext(), *cmd, omniShadowLabel.c_str());
            cmd.beginRendering(renderingInfo);
            cmd.setViewport(0, vk::Viewport{
                .x = 0.0f, .y = 0.0f,
                .width = static_cast<float>(PointShadowMap::Size),
                .height = static_cast<float>(PointShadowMap::Size),
                .minDepth = 0.0f, .maxDepth = 1.0f });
            cmd.setScissor(0, renderArea);
            cmd.pushConstants<glm::mat4>(
                *s_Data->PointShadowMap.PipelineLayout,
                vk::ShaderStageFlagBits::eVertex, 0, { viewProjection });

            const auto drawBucket = [&](const std::pmr::vector<const RenderObject*>& bucket)
            {
                for (const RenderObject* renderObject : bucket)
                {
                    if (!renderObject->WorldAABB.IsInsideFrustum(faceFrustum))
                        continue;

                    const uint32_t dynamicOffset = static_cast<uint32_t>(renderObject->UBOIndex * s_Data->DynamicAlignment);

                    cmd.bindDescriptorSets(
                        vk::PipelineBindPoint::eGraphics,
                        *s_Data->PointShadowMap.PipelineLayout,
                        0,
                        { s_Data->DescriptorSets[frameIndex].scene,
                          s_Data->TextureManager.GetGlobalDescriptorSet() },
                        { dynamicOffset });

                    RenderMesh(cmd, *renderObject);
                }
            };

            if (!lightBuckets.Opaque.empty())
            {
                s_Data->PointShadowMap.Pipeline->Bind(cmd);
                drawBucket(lightBuckets.Opaque);
            }

            if (!lightBuckets.Masked.empty())
            {
                s_Data->PointShadowMap.MaskedPipeline->Bind(cmd);
                drawBucket(lightBuckets.Masked);
            }

            cmd.endRendering();
            EndRenderPassDebugLabel(cmd);
        }
    }

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::OmniShadowEnd));
}

void Renderer::RenderParticles(const vk::raii::CommandBuffer& cmd,
                               const uint32_t frameIndex,
                               const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ParticlesDrawBegin));

    // Transition depth attachment to read-only optimal
    /*const vk::ImageMemoryBarrier2 depthBarrierIn = {
        .srcStageMask =
            vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                        vk::PipelineStageFlagBits2::eLateFragmentTests | vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eShaderSampledRead,
        .oldLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .newLayout = vk::ImageLayout::eDepthReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *s_Data->DepthImage.Image,
        .subresourceRange = { vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1 }
    };
    const vk::DependencyInfo dependencyInfoIn = { .dependencyFlags = {},
                                                  .imageMemoryBarrierCount = 1,
                                                  .pImageMemoryBarriers = &depthBarrierIn };

    cmd.pipelineBarrier2(dependencyInfoIn);*/

    vk::RenderingAttachmentInfo colorAttachmentInfo{
        .imageView = s_Data->ColorImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    vk::RenderingAttachmentInfo reactiveAttachmentInfo{
        .imageView = s_Data->ReactiveImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 1.0f } }
    };

    const std::array colorAttachments = { colorAttachmentInfo, reactiveAttachmentInfo };

    vk::RenderingAttachmentInfo depthAttachmentInfo{
        .imageView = s_Data->DepthImage.ImageView,
        .imageLayout = vk::ImageLayout::eDepthReadOnlyOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = static_cast<uint32_t>(packet.RenderSize.x),
                                                         .height = static_cast<uint32_t>(packet.RenderSize.y) } };

    const vk::Viewport viewport{ .x = 0.0f,
                                 .y = 0.0f,
                                 .width = packet.RenderSize.x,
                                 .height = packet.RenderSize.y,
                                 .minDepth = 0.0f,
                                 .maxDepth = 1.0f };

    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = &depthAttachmentInfo };

    //BeginRenderPassDebugLabel(cmd, "Particles Draw Pass");
    cmd.beginRendering(renderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    s_Data->ParticleSystem.RecordDraw(cmd, frameIndex);

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);

    /*const vk::ImageMemoryBarrier2 depthBarrierOut = {
        .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eLateFragmentTests,
        .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eShaderSampledRead |
                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask =
            vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
        .dstAccessMask =
            vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .oldLayout = vk::ImageLayout::eDepthReadOnlyOptimal,
        .newLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *s_Data->DepthImage.Image,
        .subresourceRange = { vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1 }
    };

    const vk::DependencyInfo dependencyInfoOut = { .dependencyFlags = {},
                                                   .imageMemoryBarrierCount = 1,
                                                   .pImageMemoryBarriers = &depthBarrierOut };

    cmd.pipelineBarrier2(dependencyInfoOut);*/

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::ParticlesDrawEnd));
}

void Renderer::RenderGrass(const vk::raii::CommandBuffer& cmd,
                           const uint32_t frameIndex,
                           const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::GrassBegin));

    s_Data->GrassSystem.SetDebugLODColoring(packet.Settings.DisplayGrassLODColoring);

    vk::RenderingAttachmentInfo colorAttachmentInfo{
        .imageView = s_Data->ColorImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    
    vk::RenderingAttachmentInfo motionAttachmentInfo{
        .imageView = s_Data->MotionImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    vk::RenderingAttachmentInfo depthAttachmentInfo{
        .imageView = s_Data->DepthImage.ImageView,
        .imageLayout = vk::ImageLayout::eDepthAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };

    const std::array colorAttachments = { colorAttachmentInfo, motionAttachmentInfo };

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = static_cast<uint32_t>(packet.RenderSize.x),
                                                         .height = static_cast<uint32_t>(packet.RenderSize.y) } };

    const vk::Viewport viewport{ .x = 0.0f,
                                 .y = 0.0f,
                                 .width = packet.RenderSize.x,
                                 .height = packet.RenderSize.y,
                                 .minDepth = 0.0f,
                                 .maxDepth = 1.0f };

    const vk::RenderingInfo renderingInfo{ .renderArea = renderArea,
                                           .layerCount = 1,
                                           .colorAttachmentCount = static_cast<uint32_t>(colorAttachments.size()),
                                           .pColorAttachments = colorAttachments.data(),
                                           .pDepthAttachment = &depthAttachmentInfo };

    //BeginRenderPassDebugLabel(cmd, "GPU Grass Pass");
    cmd.beginRendering(renderingInfo);
    cmd.setViewportWithCount({ viewport });
    cmd.setScissorWithCount({ renderArea });

    const Frustum grassFrustum = Frustum::CreateFromViewProjection(
        s_Data->SceneUniformData.projection * s_Data->SceneUniformData.view);

    GrassSystemFrameData grassFrameData{};
    grassFrameData.viewProjMatrix =
        s_Data->SceneUniformData.projection * s_Data->SceneUniformData.view;
    for (size_t i = 0; i < 6; ++i)
    {
        grassFrameData.frustumPlanes[i] =
            glm::vec4(grassFrustum.Planes[i].Normal, grassFrustum.Planes[i].Distance);
    }
    grassFrameData.cameraPos = glm::vec4(s_Data->SceneUniformData.camPos, 1.0f);

    GrassFrameResources grassResources{};
    grassResources.SceneUniformBuffer = s_Data->UniformBuffers[frameIndex].scene->GetBuffer();
    grassResources.SceneUniformBufferOffset = s_Data->UniformBuffers[frameIndex].scene->GetOffset();
    grassResources.SceneUniformBufferSize = sizeof(SceneUniformData);
    grassResources.LightingUniformBuffer = s_Data->UniformBuffers[frameIndex].globalLighting->GetBuffer();
    grassResources.LightingUniformBufferOffset = s_Data->UniformBuffers[frameIndex].globalLighting->GetOffset();
    grassResources.LightingUniformBufferSize = sizeof(GlobalLighting);
    grassResources.LightsStorageBuffer = s_Data->StorageBuffers[frameIndex].Lights->GetBuffer();
    grassResources.LightsStorageBufferOffset = s_Data->StorageBuffers[frameIndex].Lights->GetOffset();
    grassResources.LightsStorageBufferSize = sizeof(GPULight) * MaxLights;

    grassResources.ShadowMap = { .sampler = *s_Data->ShadowMapSampler,
                                 .imageView = *s_Data->ShadowMap.ReadImageView,
                                 .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    grassResources.IrradianceMap = s_Data->Skybox.IrradianceCubeTexture->GetDescriptorInfo();
    grassResources.PrefilteredEnvironment = s_Data->Skybox.PrefilteredCubeTexture->GetDescriptorInfo();
    grassResources.BrdfLut = s_Data->Skybox.LutBrdfTexture->GetDescriptorInfo();
    grassResources.AmbientOcclusion = { .sampler = *s_Data->LinearSampler,
                                        .imageView = *s_Data->GTAOImage.ImageView,
                                        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

    const vk::ImageView pointShadowView = s_Data->PointShadowMap.Enabled
        ? *s_Data->PointShadowMap.ReadImageView
        : *s_Data->ShadowMap.ReadImageView;
    grassResources.PointShadowMap = { .sampler = *s_Data->PointShadowSampler,
                                      .imageView = pointShadowView,
                                      .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

    s_Data->GrassSystem.RecordDraw(cmd,
                                   frameIndex,
                                   grassFrameData,
                                   s_Data->SceneUniformData.time,
                                   grassResources);

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::GrassEnd));
}

void Renderer::ApplyTonemapping(const vk::raii::CommandBuffer& cmd,
                                uint32_t frameIndex,
                                const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TonemappingPassBegin));

    const uint32_t outputWidth = static_cast<uint32_t>(packet.OutputSize.x);
    const uint32_t outputHeight = static_cast<uint32_t>(packet.OutputSize.y);
    if (outputWidth == 0 || outputHeight == 0) {
        WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TonemappingPassEnd));
        return;
    }

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = outputWidth, .height = outputHeight } };

    const vk::Viewport viewport{ .x = 0.0f,
                                 .y = 0.0f,
                                 .width = static_cast<float>(outputWidth),
                                 .height = static_cast<float>(outputHeight),
                                 .minDepth = 0.0f,
                                 .maxDepth = 1.0f };

    // Resolve -> Tonemapped
    //{
    //    const vk::ImageMemoryBarrier2 outputBarrier = { .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
    //                                                     .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
    //                                                     .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
    //                                                     .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
    //                                                     .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
    //                                                     .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
    //                                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    //                                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    //                                                     .image = s_Data->OutputImage.Image,
    //                                                     .subresourceRange = { .aspectMask =
    //                                                                               vk::ImageAspectFlagBits::eColor,
    //                                                                           .baseMipLevel = 0,
    //                                                                           .levelCount = 1,
    //                                                                           .baseArrayLayer = 0,
    //                                                                           .layerCount = 1 } };

    //    const vk::ImageMemoryBarrier2 finalImageBarrier = {
    //        .srcStageMask = s_Data->FinalImageLayout == vk::ImageLayout::eUndefined
    //                            ? vk::PipelineStageFlagBits2::eTopOfPipe
    //                            : vk::PipelineStageFlagBits2::eFragmentShader,
    //        .srcAccessMask = s_Data->FinalImageLayout == vk::ImageLayout::eUndefined
    //                             ? vk::AccessFlags2{}
    //                             : vk::AccessFlagBits2::eShaderRead,
    //        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
    //        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
    //        .oldLayout = s_Data->FinalImageLayout,
    //        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
    //        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    //        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    //        .image = s_Data->FinalImage.Image,
    //        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
    //                              .baseMipLevel = 0,
    //                              .levelCount = 1,
    //                              .baseArrayLayer = 0,
    //                              .layerCount = 1 }
    //    };

    //    const std::array barriers = { outputBarrier, finalImageBarrier };

    //    const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
    //                                                .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
    //                                                .pImageMemoryBarriers = barriers.data() };

    //    cmd.pipelineBarrier2(dependencyInfo);
    //}

    vk::RenderingAttachmentInfo tonemappedAttachmentInfo{ .imageView = s_Data->FinalImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                          .loadOp = vk::AttachmentLoadOp::eClear,
                                                          .storeOp = vk::AttachmentStoreOp::eStore,
                                                          .clearValue = vk::ClearColorValue{
                                                              std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    const vk::RenderingInfo tonemappedRenderingInfo{ .renderArea = renderArea,
                                                     .layerCount = 1,
                                                     .colorAttachmentCount = 1,
                                                     .pColorAttachments = &tonemappedAttachmentInfo,
                                                     .pDepthAttachment = nullptr };

    //BeginRenderPassDebugLabel(cmd, "Tonemapping Resolve Pass");
    cmd.beginRendering(tonemappedRenderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    s_Data->TonemappingResolvePipeline->Bind(cmd);

    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                           *s_Data->TonemappingResolvePipelineLayout,
                           0,
                           *s_Data->DescriptorSets[frameIndex].tonemappingResolve,
                           {});

    TonemappingResolvePushConstants tonemappingConstants;
    tonemappingConstants.inverseScreenSize = glm::vec2(1.0f) / packet.OutputSize;
    tonemappingConstants.bloomIntensity = packet.Settings.BloomIntensity;
    tonemappingConstants.tonemapOperator = static_cast<float>(packet.Settings.Tonemapping);

    cmd.pushConstants<TonemappingResolvePushConstants>(
        *s_Data->TonemappingResolvePipelineLayout, vk::ShaderStageFlagBits::eFragment, 0, { tonemappingConstants });

    cmd.draw(3, 1, 0, 0);

    cmd.endRendering();
    //EndRenderPassDebugLabel(cmd);

    /*const vk::ImageMemoryBarrier2 finalBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .image = s_Data->FinalImage.Image,
        .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 }
    };
    cmd.pipelineBarrier2({ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &finalBarrier });*/
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::TonemappingPassEnd));
}

void Renderer::ApplyAntiAliasing(const vk::raii::CommandBuffer& cmd,
                                 const uint32_t frameIndex,
                                 const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::AntialiasingPassBegin));

    /* {
        const vk::ImageMemoryBarrier2 resolveBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader |
                            vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eShaderRead |
                             vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->ResolveImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };

        const vk::ImageMemoryBarrier2 compositeImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->CompositeImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };

        const std::array barriers = { resolveBarrier, compositeImageBarrier };

        const vk::DependencyInfo dependencyInfo = { .dependencyFlags = {},
                                                    .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                                    .pImageMemoryBarriers = barriers.data() };

        cmd.pipelineBarrier2(dependencyInfo);
    }*/

    const uint32_t outputWidth = static_cast<uint32_t>(packet.RenderSize.x);
    const uint32_t outputHeight = static_cast<uint32_t>(packet.RenderSize.y);

    const vk::Rect2D renderArea{ .offset = vk::Offset2D{ .x = 0, .y = 0 },
                                 .extent = vk::Extent2D{ .width = outputWidth, .height = outputHeight } };

    const vk::Viewport viewport{ .x = 0.0f,
                                 .y = 0.0f,
                                 .width = static_cast<float>(outputWidth),
                                 .height = static_cast<float>(outputHeight),
                                 .minDepth = 0.0f,
                                 .maxDepth = 1.0f };

    //BeginRenderPassDebugLabel(cmd, "Antialiasing Pass");

    if (packet.Settings.AntiAliasing == AntiAliasingMode::None) {
        ApplyNoOpPostProcessing(cmd, frameIndex, renderArea, viewport, packet);
    }
    else if (packet.Settings.AntiAliasing == AntiAliasingMode::FXAA) {
        ApplyFXAA(cmd, frameIndex, renderArea, viewport, packet);
    }
    else if (packet.Settings.AntiAliasing == AntiAliasingMode::SMAA) {
        ApplySMAA(cmd, frameIndex, renderArea, viewport, packet);
    }
    else if (packet.Settings.AntiAliasing == AntiAliasingMode::TAA) {
        // TODO: TAA is not implemented yet
        ApplyNoOpPostProcessing(cmd, frameIndex, renderArea, viewport, packet);
    }
    else {
        ApplyNoOpPostProcessing(cmd, frameIndex, renderArea, viewport, packet);
    }

    //EndRenderPassDebugLabel(cmd);

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::AntialiasingPassEnd));
}

void Renderer::ApplyFXAA(const vk::raii::CommandBuffer& cmd,
                         const uint32_t frameIndex,
                         const vk::Rect2D& renderArea,
                         const vk::Viewport& viewport,
                         const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    vk::RenderingAttachmentInfo compositeAttachmentInfo{ .imageView = s_Data->CompositeImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                         .loadOp = vk::AttachmentLoadOp::eClear,
                                                         .storeOp = vk::AttachmentStoreOp::eStore,
                                                         .clearValue = vk::ClearColorValue{
                                                             std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    const vk::RenderingInfo compositeRenderingInfo{ .renderArea = renderArea,
                                                    .layerCount = 1,
                                                    .colorAttachmentCount = 1,
                                                    .pColorAttachments = &compositeAttachmentInfo,
                                                    .pDepthAttachment = nullptr };

    cmd.beginRendering(compositeRenderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    FXAAPushConstants fxaaConstants;
    fxaaConstants.inverseViewportSize = glm::vec2(1.0f) / packet.RenderSize;

    s_Data->FXAAPipeline->Bind(cmd);

    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics, *s_Data->FXAAPipelineLayout, 0, *s_Data->DescriptorSets[frameIndex].fxaa, {});

    cmd.pushConstants<FXAAPushConstants>(
        *s_Data->FXAAPipelineLayout, vk::ShaderStageFlagBits::eFragment, 0, { fxaaConstants });

    cmd.draw(3, 1, 0, 0);

    cmd.endRendering();
}

void Renderer::ApplyNoOpPostProcessing(const vk::raii::CommandBuffer& cmd,
                                       const uint32_t frameIndex,
                                       const vk::Rect2D& renderArea,
                                       const vk::Viewport& viewport,
                                       const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    vk::RenderingAttachmentInfo compositeAttachmentInfo{ .imageView = s_Data->CompositeImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                         .loadOp = vk::AttachmentLoadOp::eClear,
                                                         .storeOp = vk::AttachmentStoreOp::eStore,
                                                         .clearValue = vk::ClearColorValue{
                                                             std::array{ 0.0f, 0.0f, 0.0f, 1.0f } } };
    const vk::RenderingInfo compositeRenderingInfo{ .renderArea = renderArea,
                                                    .layerCount = 1,
                                                    .colorAttachmentCount = 1,
                                                    .pColorAttachments = &compositeAttachmentInfo,
                                                    .pDepthAttachment = nullptr };

    cmd.beginRendering(compositeRenderingInfo);
    cmd.setViewport(0, viewport);
    cmd.setScissor(0, renderArea);

    FXAAPushConstants fxaaConstants;
    fxaaConstants.inverseViewportSize = glm::vec2(1.0f) / packet.RenderSize;

    s_Data->NoopPostProcessPipeline->Bind(cmd);

    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics, *s_Data->FXAAPipelineLayout, 0, *s_Data->DescriptorSets[frameIndex].fxaa, {});

    cmd.pushConstants<FXAAPushConstants>(
        *s_Data->FXAAPipelineLayout, vk::ShaderStageFlagBits::eFragment, 0, { fxaaConstants });

    cmd.draw(3, 1, 0, 0);

    cmd.endRendering();
}

void Renderer::ApplySMAA(const vk::raii::CommandBuffer& cmd,
                         const uint32_t frameIndex,
                         const vk::Rect2D& renderArea,
                         const vk::Viewport& viewport,
                         const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    // Tonemapped image is already shader read-only optimal and composite image is already color attachment optimal

    SMAAData::PushConstants smaaPushConstants;
    smaaPushConstants.InverseViewportSize = glm::vec2(1.0f) / packet.RenderSize;
    smaaPushConstants.ViewportSize = packet.RenderSize;
    smaaPushConstants.ExposureScale = s_Data->GlobalLightingData.lightingParams.x;

    // Transfer edges image to color attachment optimal for the edge detection pass
    {
        const vk::ImageMemoryBarrier2 edgeImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->SMAAResources.EdgesImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const std::array barriers = { edgeImageBarrier };
        cmd.pipelineBarrier2({ .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                               .pImageMemoryBarriers = barriers.data() });
    }

    // Edge Detection Pass
    {
        vk::RenderingAttachmentInfo edgeDetectionAttachmentInfo{
            .imageView = s_Data->SMAAResources.EdgesImage.ImageView,
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 0.0f } }
        };
        const vk::RenderingInfo edgeDetectionRenderingInfo{ .renderArea = renderArea,
                                                            .layerCount = 1,
                                                            .colorAttachmentCount = 1,
                                                            .pColorAttachments = &edgeDetectionAttachmentInfo,
                                                            .pDepthAttachment = nullptr };

        BeginRenderPassDebugLabel(cmd, "SMAA Edge Detection Pass");
        KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "SMAA Edge Detection Pass");

        cmd.beginRendering(edgeDetectionRenderingInfo);
        cmd.setViewport(0, viewport);
        cmd.setScissor(0, renderArea);

        s_Data->SMAAResources.EdgeDetectionPipeline->Bind(cmd);

        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                               *s_Data->SMAAResources.EdgeDetectionPipelineLayout,
                               0,
                               *s_Data->SMAAResources.DescriptorSets[frameIndex].EdgeDetection,
                               {});

        cmd.pushConstants<SMAAData::PushConstants>(*s_Data->SMAAResources.EdgeDetectionPipelineLayout,
                                                   vk::ShaderStageFlagBits::eFragment |
                                                   vk::ShaderStageFlagBits::eVertex,
                                                   0,
                                                   { smaaPushConstants });

        cmd.draw(3, 1, 0, 0);

        cmd.endRendering();

        EndRenderPassDebugLabel(cmd);
    }

    // Transition EdgesImage to shader read-only optimal and BlendImage to color attachment optimal for the next pass
    {
        const vk::ImageMemoryBarrier2 edgeImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->SMAAResources.EdgesImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 blendImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->SMAAResources.BlendImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        const std::array barriers = { edgeImageBarrier, blendImageBarrier };

        cmd.pipelineBarrier2({ .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                               .pImageMemoryBarriers = barriers.data() });
    }

    // Blend Weights Calculation Pass
    {
        vk::RenderingAttachmentInfo blendWeightAttachmentInfo{ .imageView = s_Data->SMAAResources.BlendImage.ImageView,
                                                               .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
                                                               .loadOp = vk::AttachmentLoadOp::eClear,
                                                               .storeOp = vk::AttachmentStoreOp::eStore,
                                                               .clearValue = vk::ClearColorValue{
                                                                   std::array{ 0.0f, 0.0f, 0.0f, 0.0f } } };
        const vk::RenderingInfo blendWeightRenderingInfo{ .renderArea = renderArea,
                                                          .layerCount = 1,
                                                          .colorAttachmentCount = 1,
                                                          .pColorAttachments = &blendWeightAttachmentInfo,
                                                          .pDepthAttachment = nullptr };

        BeginRenderPassDebugLabel(cmd, "SMAA Blend Weights Pass");
        KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "SMAA Blend Weights Pass");

        cmd.beginRendering(blendWeightRenderingInfo);

        cmd.setViewport(0, viewport);
        cmd.setScissor(0, renderArea);

        s_Data->SMAAResources.BlendWeightPipeline->Bind(cmd);

        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                               *s_Data->SMAAResources.BlendWeightPipelineLayout,
                               0,
                               *s_Data->SMAAResources.DescriptorSets[frameIndex].BlendWeight,
                               {});

        cmd.pushConstants<SMAAData::PushConstants>(*s_Data->SMAAResources.BlendWeightPipelineLayout,
                                                   vk::ShaderStageFlagBits::eFragment |
                                                   vk::ShaderStageFlagBits::eVertex,
                                                   0,
                                                   { smaaPushConstants });

        cmd.draw(3, 1, 0, 0);

        cmd.endRendering();

        EndRenderPassDebugLabel(cmd);
    }

    // Transition BlendImage to shader read-only optimal for the next pass
    {
        const vk::ImageMemoryBarrier2 blendImageBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s_Data->SMAAResources.BlendImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .baseMipLevel = 0,
                                  .levelCount = 1,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 }
        };
        cmd.pipelineBarrier2({ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &blendImageBarrier });
    }

    // Neighborhood Blending Pass
    {
        vk::RenderingAttachmentInfo neighbourhoodBlendRenderingInfo{
            .imageView = s_Data->CompositeImage.ImageView,
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearColorValue{ std::array{ 0.0f, 0.0f, 0.0f, 0.0f } }
        };
        const vk::RenderingInfo blendWeightRenderingInfo{ .renderArea = renderArea,
                                                          .layerCount = 1,
                                                          .colorAttachmentCount = 1,
                                                          .pColorAttachments = &neighbourhoodBlendRenderingInfo,
                                                          .pDepthAttachment = nullptr };

        BeginRenderPassDebugLabel(cmd, "SMAA Neighbourhood Blend Pass");
        KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "SMAA Neighbourhood Blend Pass");

        cmd.beginRendering(blendWeightRenderingInfo);

        cmd.setViewport(0, viewport);
        cmd.setScissor(0, renderArea);

        s_Data->SMAAResources.NeighborhoodBlendingPipeline->Bind(cmd);

        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                               *s_Data->SMAAResources.NeighborhoodBlendingPipelineLayout,
                               0,
                               *s_Data->SMAAResources.DescriptorSets[frameIndex].NeighbourhoodBlend,
                               {});

        cmd.pushConstants<SMAAData::PushConstants>(*s_Data->SMAAResources.NeighborhoodBlendingPipelineLayout,
                                                   vk::ShaderStageFlagBits::eFragment |
                                                   vk::ShaderStageFlagBits::eVertex,
                                                   0,
                                                   { smaaPushConstants });

        cmd.draw(3, 1, 0, 0);

        cmd.endRendering();

        EndRenderPassDebugLabel(cmd);
    }
}

void Renderer::ApplyUpscaling(const vk::raii::CommandBuffer &cmd,
                              const uint32_t frameIndex,
                              const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::UpscalingPassBegin));
    const bool useFsrInput = packet.Settings.Upscaling == UpscalerType::FSR3;

    /*const vk::ImageMemoryBarrier2 compositeBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->CompositeImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const vk::ImageMemoryBarrier2 motionBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->MotionImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const vk::ImageMemoryBarrier2 outputBarrier{
        .srcStageMask = s_Data->OutputImageLayout == vk::ImageLayout::eUndefined
                            ? vk::PipelineStageFlagBits2::eTopOfPipe
                            : vk::PipelineStageFlagBits2::eFragmentShader,
        .srcAccessMask = s_Data->OutputImageLayout == vk::ImageLayout::eUndefined
                             ? vk::AccessFlags2{}
                             : vk::AccessFlagBits2::eShaderRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = s_Data->OutputImageLayout,
        .newLayout = vk::ImageLayout::eGeneral,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->OutputImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const vk::ImageMemoryBarrier2 depthInputBarrier{
        .srcStageMask = packet.Settings.UseGTAO ? vk::PipelineStageFlagBits2::eComputeShader
                                        : (vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                           vk::PipelineStageFlagBits2::eLateFragmentTests),
        .srcAccessMask = packet.Settings.UseGTAO ? vk::AccessFlagBits2::eShaderRead
                                         : vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = packet.Settings.UseGTAO ? vk::ImageLayout::eShaderReadOnlyOptimal
                                     : vk::ImageLayout::eDepthAttachmentOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->DepthImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eDepth,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const vk::ImageMemoryBarrier2 normalInputBarrier{
        .srcStageMask = packet.Settings.UseGTAO ? vk::PipelineStageFlagBits2::eFragmentShader
                                        : vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = packet.Settings.UseGTAO ? vk::AccessFlagBits2::eShaderRead
                                         : vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = packet.Settings.UseGTAO ? vk::ImageLayout::eShaderReadOnlyOptimal
                                     : vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->NormalImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    const std::array barriers = {
        compositeBarrier, motionBarrier, outputBarrier, depthInputBarrier, normalInputBarrier
    };
    cmd.pipelineBarrier2({ .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                           .pImageMemoryBarriers = barriers.data() });*/

    const float cameraFovAngleVertical = 2.0f * std::atan(1.0f / std::abs(s_Data->SceneUniformData.projection[1][1]));
    KBRAssert(cameraFovAngleVertical > 0.0f && cameraFovAngleVertical < glm::pi<float>(), "Invalid camera field of view, has to be between 0 and π");

    const UpscalerDispatchInfo dispatchInfo{
        .commandBuffer = cmd,
        .inputColor = {
            .image = useFsrInput ? s_Data->ResolveImage.Image : s_Data->CompositeImage.Image,
            .view = useFsrInput ? s_Data->ResolveImage.ImageView : s_Data->CompositeImage.ImageView,
            .format = useFsrInput ? s_Data->ResolveImage.Format : s_Data->CompositeImage.Format,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
            .width = static_cast<uint32_t>(packet.RenderSize.x),
            .height = static_cast<uint32_t>(packet.RenderSize.y),
            .currentLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        },
        .inputDepth = {
            .image = s_Data->DepthImage.Image,
            .view = s_Data->DepthImage.ImageView,
            .format = s_Data->DepthImage.Format,
            .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled,
            .width = static_cast<uint32_t>(packet.RenderSize.x),
            .height = static_cast<uint32_t>(packet.RenderSize.y),
            .currentLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        },
        .inputMotionVectors = {
            .image = s_Data->MotionImage.Image,
            .view = s_Data->MotionImage.ImageView,
            .format = s_Data->MotionImage.Format,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
            .width = static_cast<uint32_t>(packet.RenderSize.x),
            .height = static_cast<uint32_t>(packet.RenderSize.y),
            .currentLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        },
        .inputReactive = {
            .image = s_Data->ReactiveImage.Image,
            .view = s_Data->ReactiveImage.ImageView,
            .format = s_Data->ReactiveImage.Format,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
            .width = static_cast<uint32_t>(packet.RenderSize.x),
            .height = static_cast<uint32_t>(packet.RenderSize.y),
            .currentLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        },
        .outputColor = {
            .image = s_Data->OutputImage.Image,
            .view = s_Data->OutputImage.ImageView,
            .format = s_Data->OutputImage.Format,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferDst,
            .width = static_cast<uint32_t>(packet.OutputSize.x),
            .height = static_cast<uint32_t>(packet.OutputSize.y),
            .currentLayout = vk::ImageLayout::eGeneral
        },
        .cameraNear = packet.NearPlane,
        .cameraFar = packet.FarPlane,
        .cameraFovAngleVertical = cameraFovAngleVertical,
        .viewSpaceToMetersFactor = 1.0f,
        .preExposure = s_Data->GlobalLightingData.lightingParams.x
    };

    s_Data->Upscaler->Dispatch(dispatchInfo);

    /*const vk::ImageMemoryBarrier2 finalBarrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s_Data->OutputImage.Image,
        .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                              .baseMipLevel = 0,
                              .levelCount = 1,
                              .baseArrayLayer = 0,
                              .layerCount = 1 }
    };
    cmd.pipelineBarrier2({ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &finalBarrier });*/
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::UpscalingPassEnd));
}

void Renderer::ApplyBloom(const vk::raii::CommandBuffer& cmd,
                          const uint32_t frameIndex,
                          const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::BloomPassBegin));

    /*{
        const vk::ImageMemoryBarrier2 resolveBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *s_Data->ResolveImage.Image,
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 }
        };

        const vk::ImageMemoryBarrier2 bloomBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderStorageWrite,
            .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *s_Data->Bloom.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor, .baseMipLevel = 0, .levelCount = packet.Settings.BloomMipLevels, .baseArrayLayer = 0, .layerCount = 1 }
        };
        const vk::ImageMemoryBarrier2 bloomMaskBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *s_Data->BloomMaskImage.Image,
            .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1 }
        };

        const std::array initialBarriers = { resolveBarrier, bloomMaskBarrier, bloomBarrier };
        const vk::DependencyInfo initialDependencyInfo = { .dependencyFlags = {},
                                                           .imageMemoryBarrierCount =
                                                               static_cast<uint32_t>(initialBarriers.size()),
                                                           .pImageMemoryBarriers = initialBarriers.data() };
        cmd.pipelineBarrier2(initialDependencyInfo);
    }*/

    auto computeBarrier = [&]() {
        constexpr vk::MemoryBarrier2 memoryBarrier = { .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                                       .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
                                                       .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                                       .dstAccessMask = vk::AccessFlagBits2::eShaderRead |
                                                                        vk::AccessFlagBits2::eShaderStorageWrite };
        const vk::DependencyInfo depInfo = { .dependencyFlags = {},
                                             .memoryBarrierCount = 1,
                                             .pMemoryBarriers = &memoryBarrier };
        cmd.pipelineBarrier2(depInfo);
    };

    constexpr uint32_t groupSize = 8;
    const uint32_t mipCount = packet.Settings.BloomMipLevels;

    {
        BeginRenderPassDebugLabel(cmd, "Bloom Downsample Pass");
        KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "Bloom Downsample Pass");

        s_Data->Bloom.DownsamplePipeline->Bind(cmd);
        {
            // Main Image and Bloom Mip 0
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                   *s_Data->Bloom.DownsamplePipelineLayout,
                                   0,
                                   { s_Data->Bloom.ExtractSet },
                                   {});

            BloomData::DownsamplePushConstants pushConstants;
            pushConstants.srcTexelSize = 1.0f / packet.RenderSize;
            pushConstants.enablePrefilter = (packet.Settings.Bloom == BloomMode::BrightPassPrefilter) ? 1u : 0u;
            pushConstants.threshold = std::max(packet.Settings.BloomThreshold, 0.0f);
            pushConstants.knee = std::clamp(packet.Settings.BloomKnee, 0.0f, pushConstants.threshold + 1.0f);
            pushConstants.isExtract = 1;
            pushConstants.maxBrightness = packet.Settings.BloomMaxBrightness;
            pushConstants.exposureScale = s_Data->GlobalLightingData.lightingParams.x;
            cmd.pushConstants<BloomData::DownsamplePushConstants>(
                *s_Data->Bloom.DownsamplePipelineLayout, vk::ShaderStageFlagBits::eCompute, 0, { pushConstants });

            const uint32_t groupX = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[0].x) + groupSize - 1) / groupSize;
            const uint32_t groupY = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[0].y) + groupSize - 1) / groupSize;

            cmd.dispatch(groupX, groupY, 1);
        }

        for (uint32_t mip = 0; mip < mipCount - 1; ++mip) {
            computeBarrier();

            // BloomMipView[i]_SRV, BloomMipView[i+1]_UAV
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                   *s_Data->Bloom.DownsamplePipelineLayout,
                                   0,
                                   { s_Data->Bloom.DownsampleSets[mip] },
                                   {});

            BloomData::DownsamplePushConstants pushConstants;
            pushConstants.srcTexelSize = 1.0f / s_Data->Bloom.MipSizes[mip];
            pushConstants.enablePrefilter = 0u;
            pushConstants.threshold = 0.0f;
            pushConstants.knee = 0.0f;
            pushConstants.isExtract = 0;
            pushConstants.exposureScale = 1.0f;
            cmd.pushConstants<BloomData::DownsamplePushConstants>(
                *s_Data->Bloom.DownsamplePipelineLayout, vk::ShaderStageFlagBits::eCompute, 0, { pushConstants });

            const uint32_t groupX = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[mip + 1].x) + groupSize - 1) / groupSize;
            const uint32_t groupY = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[mip + 1].y) + groupSize - 1) / groupSize;
            cmd.dispatch(groupX, groupY, 1);
        }

        EndRenderPassDebugLabel(cmd);
    }

    {
        BeginRenderPassDebugLabel(cmd, "Bloom Upsample Pass");
        KBR_TRACY_GPU_ZONE(Kerberos::GetTracyContext(), *cmd, "Bloom Upsample Pass");

        s_Data->Bloom.UpsamplePipeline->Bind(cmd);

        BloomData::UpsamplePushConstants pushConstants;
        pushConstants.filterRadius = s_Data->Bloom.FilterRadius;

        for (uint32_t mip = mipCount - 1; mip > 0; --mip) {
            computeBarrier();

            // BloomMipView[i]_SRV, BloomMipView[i-1]_UAV
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                                   *s_Data->Bloom.UpsamplePipelineLayout,
                                   0,
                                   { s_Data->Bloom.UpsampleSets[mip - 1] },
                                   {});

            cmd.pushConstants<BloomData::UpsamplePushConstants>(
                *s_Data->Bloom.UpsamplePipelineLayout, vk::ShaderStageFlagBits::eCompute, 0, { pushConstants });

            const uint32_t groupX = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[mip - 1].x) + groupSize - 1) / groupSize;
            const uint32_t groupY = (static_cast<uint32_t>(s_Data->Bloom.MipSizes[mip - 1].y) + groupSize - 1) / groupSize;
            cmd.dispatch(groupX, groupY, 1);
        }

        EndRenderPassDebugLabel(cmd);
    }

    /*const vk::ImageMemoryBarrier2 bloomFinalBarrier = {
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *s_Data->Bloom.Image,
        .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, packet.Settings.BloomMipLevels, 0, 1 }
    };
    const vk::DependencyInfo finalDependencyInfo = { .dependencyFlags = {},
                                                     .imageMemoryBarrierCount = 1,
                                                     .pImageMemoryBarriers = &bloomFinalBarrier };
    cmd.pipelineBarrier2(finalDependencyInfo);*/

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::BloomPassEnd));
}

void Renderer::RenderGameUI(const vk::raii::CommandBuffer& cmd,
                            const uint32_t frameIndex,
                            const RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();

    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::GameUIPassBegin));

    if (packet.UI.Empty())
        return;

    const vk::RenderingAttachmentInfo attachmentInfo{
        .imageView = s_Data->FinalImage.ImageView,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore
    };

    const vk::RenderingInfo renderingInfo{
        .renderArea = { .offset = { .x = 0, .y = 0 },
                        .extent = { .width = static_cast<uint32_t>(packet.OutputSize.x),
                                    .height = static_cast<uint32_t>(packet.OutputSize.y) } },
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachmentInfo
    };

    cmd.beginRendering(renderingInfo);
    s_Data->UIRender.Render(cmd, frameIndex, packet.UI, packet.OutputSize);
    cmd.endRendering();
    
    WriteGPUTimestamp(cmd, frameIndex, static_cast<uint32_t>(GPUTimestampQuery::GameUIPassEnd));
}

glm::mat4 Renderer::CalculateLightSpaceMatrix()
{
    KBR_TRACY_FUNCTION();

    constexpr float nearPlane = 0.1f;
    constexpr float farPlane = 100.0f;
    constexpr float orthoSize = 20.0f;
    glm::mat4 lightProjection = glm::ortho(-orthoSize, orthoSize, -orthoSize, orthoSize, nearPlane, farPlane);
    lightProjection[1][1] *= -1.0f;

    constexpr glm::vec3 sceneCenter = glm::vec3(0.0f, 0.0f, 0.0f);
    constexpr float lightDistance = 80.0f;

    /*const glm::vec3 lightDirRaw = glm::vec3(m_UniformDataParams.lights[0]);
    const glm::vec3 lightDir = glm::length2(lightDirRaw) > std::numeric_limits<float>::epsilon()
        ? glm::normalize(lightDirRaw)
        : glm::vec3(0.0f, 1.0f, 0.0f);*/

    const glm::vec3 lightDir = NormalizeOr(
        glm::vec3(s_Data->GlobalLightingData.sunDirection), glm::vec3(0.0f, -1.0f, 0.0f));

    const glm::vec3 lightPos = sceneCenter + lightDir * lightDistance;
    s_Data->ShadowMap.LightPosForCalculation = lightPos;
    constexpr glm::vec3 lightTarget = sceneCenter; /// Look at origin

    glm::vec3 lightUp = glm::vec3(0.0f, 1.0f, 0.0f);
    if (glm::abs(glm::dot(lightDir, lightUp)) > 0.99f) {
        lightUp = glm::vec3(1.0f, 0.0f, 0.0f);
    }

    const glm::mat4 lightView = glm::lookAt(lightPos, lightTarget, lightUp);

    // Correction matrix for Vulkan Clip Space
    // Y: -1 (flip logic), Z: 0.5 scale + 0.5 offset ([-1,1] -> [0,1])
    // constexpr glm::mat4 correction = glm::mat4(
    //	1.0f, 0.0f, 0.0f, 0.0f,
    //	0.0f, -1.0f, 0.0f, 0.0f,
    //	0.0f, 0.0f, 0.5f, 0.0f,
    //	0.0f, 0.0f, 0.5f, 1.0f);

    return lightProjection * lightView;
}

void Renderer::HandleMousePickingReadback(const vk::raii::CommandBuffer& cmd)
{
    KBR_TRACY_FUNCTION();

    const auto& device = VulkanContext::Get().GetDevice();
    const uint64_t completedTimelineValue =
        s_Data->MousePickingReadback.TimelineSemaphore != nullptr
            ? static_cast<vk::Device>(device).getSemaphoreCounterValue(s_Data->MousePickingReadback.TimelineSemaphore)
            : 0;

    for (auto& readSlot : s_Data->MousePickingReadback.Slots) {
        if (readSlot.Pending && completedTimelineValue >= readSlot.TimelineValue) {
            const auto pickedEntity = *static_cast<const uint32_t*>(readSlot.MappedData);
            s_Data->MousePickingReadback.LatestEntityID = pickedEntity;
            readSlot.Pending = false;
        }
    }

    if (s_Data->MousePickingReadback.RequestPending) {
        auto& writeSlot = s_Data->MousePickingReadback.Slots[s_Data->MousePickingReadback.WriteIndex];

        const uint32_t outputWidth = static_cast<uint32_t>(s_Data->RenderSize.x);
        const uint32_t outputHeight = static_cast<uint32_t>(s_Data->RenderSize.y);

        if (outputWidth == 0 || outputHeight == 0 || s_Data->MousePickingReadback.RequestedPixel.x >= outputWidth ||
            s_Data->MousePickingReadback.RequestedPixel.y >= outputHeight) {
            s_Data->MousePickingReadback.RequestPending = false;
            s_Data->MousePickingReadback.LatestEntityID = std::numeric_limits<uint32_t>::max();
            return;
        }

        const vk::BufferImageCopy copyRegion{
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                  .mipLevel = 0,
                                  .baseArrayLayer = 0,
                                  .layerCount = 1 },
            .imageOffset = { .x = static_cast<int32_t>(s_Data->MousePickingReadback.RequestedPixel.x),
                             .y = static_cast<int32_t>(s_Data->MousePickingReadback.RequestedPixel.y),
                             .z = 0 },
            .imageExtent = { .width = 1, .height = 1, .depth = 1 }
        };

        cmd.copyImageToBuffer(
            s_Data->PickingImage.Image, vk::ImageLayout::eTransferSrcOptimal, writeSlot.Buffer, copyRegion);

        writeSlot.Pending = true;
        writeSlot.TimelineValue = ++s_Data->MousePickingReadback.TimelineValue;
        s_Data->MousePickingReadback.PendingTimelineSignalValue = writeSlot.TimelineValue;
        s_Data->MousePickingReadback.WriteIndex =
            (s_Data->MousePickingReadback.WriteIndex + 1) % Renderer::MousePickingReadbackFrameLag;
        s_Data->MousePickingReadback.RequestPending = false;
    }
}

void Renderer::RenderMesh(const vk::raii::CommandBuffer& cmd, const Kerberos::RenderObject& renderObject)
{
    KBR_TRACY_FUNCTION();
    
#ifdef KBR_DEBUG
    if (renderObject.Mesh)
    {
        const GPUBuffer& vb = renderObject.Mesh->GetVertexBuffer().GetSlice();
        const GPUBuffer& ib = renderObject.Mesh->GetIndexBuffer().GetSlice();
        InsertDebugLabel(cmd, std::format("{}  vb[#{:#x} +{}] ib[#{:#x} +{}]",
            renderObject.DebugName,
            vb.Range.Address, vb.Size,
            ib.Range.Address, ib.Size));
    }
    else if (renderObject.Skinned)
    {
        InsertDebugLabel(cmd, std::format("{}  svb[#{:#x} +{}] sib[#{:#x} +{}]",
            renderObject.DebugName,
            reinterpret_cast<uintptr_t>(static_cast<VkBuffer>(renderObject.Skinned->VertexBuffer)),
            renderObject.Skinned->VertexCount,
            reinterpret_cast<uintptr_t>(static_cast<VkBuffer>(renderObject.Skinned->IndexBuffer)),
            renderObject.Skinned->IndexCount));
    }
#endif
    
    if (const auto skinnedMeshDataOpt = renderObject.Skinned)
    {
        const SkinnedDraw skinnedDraw = skinnedMeshDataOpt.value();
        cmd.bindVertexBuffers(0, { skinnedDraw.VertexBuffer }, { skinnedDraw.VertexOffset });
        cmd.bindIndexBuffer(skinnedDraw.IndexBuffer, skinnedDraw.IndexOffset, vk::IndexType::eUint32);
        cmd.drawIndexed(skinnedDraw.IndexCount, 1, 0, 0, 0);
    }
    else
    {
        renderObject.Mesh->Draw(cmd);
    }
}

void Renderer::AssignOmniShadowCasters(RenderPacket& packet)
{
    KBR_TRACY_FUNCTION();
    
    packet.PointShadowCasters.clear();
    packet.Statistics.PointShadowCandidateCount = 0;
    packet.Statistics.PointShadowCasterCount = 0;

    for (GPULight& light : packet.Lights)
    {
        light.ShadowSlot = -1;
        light.ShadowNear = 0.05f;
        light.ShadowFar = 0.0f;
    }

    packet.OmniShadowsActive = s_Data->PointShadowMap.Enabled &&
                               packet.Settings.PointShadowsEnabled &&
                               !packet.Settings.UseRayQueryBasedShadows;
    if (!packet.OmniShadowsActive)
        return;
    
    struct Candidate
    {
        size_t Index;
        float Score;
    };
    
    const Frustum cameraFrustum = Frustum::CreateFromViewProjection(packet.CurrentProjection * packet.View);
    const uint32_t maxCasters =
        std::min(packet.Settings.PointShadowMaxCasters, PointShadowMap::MaxCasters);
    
    std::vector<Candidate> candidates;
    candidates.reserve(packet.Lights.size());
    
    for (size_t i = 0; i < packet.Lights.size(); ++i)
    {
        GPULight& light = packet.Lights[i];
        
        if (light.Type != static_cast<uint32_t>(LightType::Point) ||
            light.Intensity <= 0.0f ||
            light.Range <= 0.0f)
        {
            continue;
        }
        
        if (IsSphereOutsideFrustum(cameraFrustum, light.Position, light.Range))
            continue;
        
        const glm::vec3 delta = light.Position - packet.CameraPosition;
        const float distanceSquared = std::max(glm::dot(delta, delta), 1e-4f);
        const float score = light.Intensity * light.Range / distanceSquared;
        candidates.push_back({ .Index = i, .Score = score });
    }
    
    packet.Statistics.PointShadowCandidateCount = static_cast<uint32_t>(candidates.size());
    
    std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) {
       if (a.Score != b.Score)
           return a.Score > b.Score;
        return a.Index < b.Index;
    });
    
    const size_t casterCount = std::min<size_t>(candidates.size(), maxCasters);
    packet.PointShadowCasters.reserve(casterCount);
    
    for (size_t slot = 0; slot < casterCount; ++slot)
    {
        GPULight& light = packet.Lights[candidates[slot].Index];
        const float farValue = light.Range;
        const float nearValue = std::min(std::max(0.05f, farValue * 0.001f), farValue * 0.5f);

        light.ShadowSlot = static_cast<int32_t>(slot);
        light.ShadowNear = nearValue;
        light.ShadowFar = farValue;

        packet.PointShadowCasters.push_back(
            { .Position = light.Position,
              .Near = nearValue,
              .Far = farValue,
              .Slot = static_cast<uint32_t>(slot),
              .EntityID = light.ShadowCasterEntityID });
    }
    
    packet.Statistics.PointShadowCasterCount =
        static_cast<uint32_t>(packet.PointShadowCasters.size());
}

void Renderer::EnqueueDeferredAction(DeferredAction&& action)
{
    s_Data->DeferredActions.push_back(std::move(action));
}

void Renderer::ApplyDeferredActions()
{
    KBR_TRACY_FUNCTION();
    
    if (s_Data->DeferredActions.empty())
        return;

    VulkanContext::Get().WaitIdle();

    auto actions = std::exchange(s_Data->DeferredActions, {});
    for (auto& action : actions)
        action();
}

bool Renderer::IsUsingAccelerationStructures()
{
    if (!VulkanContext::Get().SupportsRayTracing())
        return false;

    return s_Data->UseRayQueryBasedShadows || s_Data->UseRayQueryBasedSoftShadows;
}

bool Renderer::IsRayTracingSupported()
{
    return VulkanContext::Get().SupportsRayTracing();
}

void Renderer::PrepareUniformBuffers()
{
    const auto& context = VulkanContext::Get();
    const auto properties = context.GetProperties().properties;

    s_Data->MinUniformBufferOffsetAlignment = properties.limits.minUniformBufferOffsetAlignment;

    s_Data->DynamicAlignment = sizeof(PerObjectData);
    if (s_Data->MinUniformBufferOffsetAlignment > 0) {
        s_Data->DynamicAlignment = (s_Data->DynamicAlignment + s_Data->MinUniformBufferOffsetAlignment - 1) &
                                   ~(s_Data->MinUniformBufferOffsetAlignment - 1);
    }

    for (auto& [scene, globalLighting, perObject, skybox, gtao] : s_Data->UniformBuffers) {
        scene = CreateRef<UniformBuffer>(sizeof(SceneUniformData));

        globalLighting = CreateRef<UniformBuffer>(sizeof(GlobalLighting));

        // TODO: Allocate a large enough buffer for a maximum number of objects, and allocate a bigger one if needed.
        constexpr size_t maxObjects = 1000;
        perObject = CreateRef<UniformBuffer>(s_Data->DynamicAlignment * maxObjects);

        skybox = CreateRef<UniformBuffer>(sizeof(SkyboxData));

        gtao = CreateRef<UniformBuffer>(sizeof(GTAOConstants));
    }
}

void Renderer::PrepareStorageBuffers()
{
    for (auto& buffers : s_Data->StorageBuffers)
    {
        constexpr uint32_t lightBufferSize = sizeof(GPULight) * MaxLights;
        buffers.Lights = CreateRef<StorageBuffer>(lightBufferSize);
    }
}

void Renderer::PrepareLightClusterBuffers()
{
    for (auto& buffers : s_Data->StorageBuffers)
    {
        buffers.ClusterGrid         = CreateRef<StorageBuffer>(sizeof(uint32_t) * 2 * LightClusters::MaxClusters,
                                                               vk::BufferUsageFlags{},
                                                               BufferMemoryUsage::DeviceLocal);
        buffers.ClusterLightIndices = CreateRef<StorageBuffer>(sizeof(uint32_t) * LightClusters::ClusterIndexCapacity,
                                                               vk::BufferUsageFlags{},
                                                               BufferMemoryUsage::DeviceLocal);
        buffers.ClusterCounters     = CreateRef<StorageBuffer>(sizeof(uint32_t),
                                                               vk::BufferUsageFlagBits::eTransferDst,
                                                               BufferMemoryUsage::DeviceLocal);
    }
}

void Renderer::SetupDescriptors()
{
    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    std::vector<vk::DescriptorPoolSize> poolSizes = {
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eUniformBuffer, .descriptorCount = 10 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eUniformBufferDynamic, .descriptorCount = 10 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 100 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eStorageBuffer, .descriptorCount = 20 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eStorageImage, .descriptorCount = 20 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eSampledImage, .descriptorCount = 20 },
        vk::DescriptorPoolSize{ .type = vk::DescriptorType::eSampler, .descriptorCount = 10 },
    };

    if (context.SupportsRayTracing()) {
        poolSizes.push_back(
            vk::DescriptorPoolSize{ .type = vk::DescriptorType::eAccelerationStructureKHR, .descriptorCount = 2 });
    }

    vk::DescriptorPoolCreateInfo poolInfo{ .flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
                                           .maxSets = 200,
                                           .poolSizeCount = static_cast<uint32_t>(poolSizes.size()),
                                           .pPoolSizes = poolSizes.data() };

    s_Data->DescriptorPool = vk::raii::DescriptorPool{ device, poolInfo };
    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkDescriptorPool>(*s_Data->DescriptorPool)),
                               vk::ObjectType::eDescriptorPool,
                               "PBR Descriptor Pool");

    std::vector<vk::DescriptorSetLayoutBinding> bindings = {
        vk::DescriptorSetLayoutBinding{ // Scene data
            .binding = 0,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags =
            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
            vk::ShaderStageFlagBits::eGeometry | vk::ShaderStageFlagBits::eCompute,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Light data and other params
            .binding = 1,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Per-object data
            .binding = 2,
            .descriptorType = vk::DescriptorType::eUniformBufferDynamic,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eVertex |
                          vk::ShaderStageFlagBits::eFragment |
                          vk::ShaderStageFlagBits::eGeometry,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Shadow map
            .binding = 3,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Irradiance map
            .binding = 4,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // BRDF LUT
            .binding = 5,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Prefiltered environment map
            .binding = 6,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Light storage buffer
            .binding = 8,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Global AO texture
            .binding = 9,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Omnishadow cube array
            .binding = 10,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Light cluster grid
            .binding = 11,
            .descriptorType = vk::DescriptorType::eStorageBuffer, 
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute },
        vk::DescriptorSetLayoutBinding{ // Light cluster indices
            .binding = 12,
            .descriptorType = vk::DescriptorType::eStorageBuffer, 
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute },
    };

    // The TLAS binding is only legal when the device enabled VK_KHR_acceleration_structure, so the ray query
    // pipeline variants (which are the only consumers of binding 7) are created under the same condition.
    if (context.SupportsRayTracing()) {
        bindings.push_back(vk::DescriptorSetLayoutBinding{ // TLAS
            .binding = 7,
            .descriptorType = vk::DescriptorType::eAccelerationStructureKHR,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr });
    }

    const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                        .pBindings = bindings.data() };

    s_Data->DescriptorSetLayouts.scene = vk::raii::DescriptorSetLayout{ device, layoutInfo };
    context.SetObjectDebugName(s_Data->DescriptorSetLayouts.scene, "PBR Descriptor Set Layout");

    const std::vector<vk::DescriptorSetLayout> sceneSetLayouts(s_Data->DescriptorSets.size(),
                                                               *s_Data->DescriptorSetLayouts.scene);

    vk::DescriptorSetAllocateInfo allocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                             .descriptorSetCount = static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                             .pSetLayouts = sceneSetLayouts.data() };

    std::vector<vk::raii::DescriptorSet> sceneDescriptorSets = device.allocateDescriptorSets(allocInfo);
    std::vector<vk::raii::DescriptorSet> skyboxDescriptorSets = device.allocateDescriptorSets(allocInfo);
    
    std::vector<vk::raii::DescriptorSet> lightCullingDescriptorSets;
    if (s_Data->DescriptorSetLayouts.cluster != nullptr)
    {
        const std::vector<vk::DescriptorSetLayout> clusterSetLayouts(s_Data->DescriptorSets.size(),
                                                                     *s_Data->DescriptorSetLayouts.cluster);
        const vk::DescriptorSetAllocateInfo clusterAllocInfo{
            .descriptorPool = *s_Data->DescriptorPool,
            .descriptorSetCount = static_cast<uint32_t>(s_Data->DescriptorSets.size()),
            .pSetLayouts = clusterSetLayouts.data() };
        lightCullingDescriptorSets = device.allocateDescriptorSets(clusterAllocInfo);
    }

    for (uint32_t i = 0; i < s_Data->UniformBuffers.size(); i++) {
        s_Data->DescriptorSets[i].scene = std::move(sceneDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].scene, "PBR Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorBufferInfo sceneBufferInfo{ .buffer = s_Data->UniformBuffers[i].scene->GetBuffer(),
                                                        .offset = s_Data->UniformBuffers[i].scene->GetOffset(),
                                                        .range = sizeof(SceneUniformData) };

        const vk::DescriptorBufferInfo paramsBufferInfo{ .buffer =
                                                         s_Data->UniformBuffers[i].globalLighting->GetBuffer(),
                                                         .offset = s_Data->UniformBuffers[i].globalLighting->GetOffset(),
                                                         .range = sizeof(GlobalLighting) };

        const vk::DescriptorBufferInfo perObjectBufferInfo{ .buffer = s_Data->UniformBuffers[i].perObject->GetBuffer(),
                                                            .offset = s_Data->UniformBuffers[i].perObject->GetOffset(),
                                                            .range = sizeof(PerObjectData) };

        const vk::DescriptorImageInfo shadowMapImageInfo{ .sampler = *s_Data->ShadowMapSampler,
                                                          .imageView = *s_Data->ShadowMap.ReadImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo skyboxImageInfo{ .sampler = *s_Data->Skybox.SkyboxTexture->GetSampler(),
                                                       .imageView = *s_Data->Skybox.SkyboxTexture->GetImageView(),
                                                       .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorBufferInfo skyboxBufferInfo{ .buffer = s_Data->UniformBuffers[i].skybox->GetBuffer(),
                                                         .offset = s_Data->UniformBuffers[i].skybox->GetOffset(),
                                                         .range = sizeof(SkyboxData) };

        const vk::DescriptorBufferInfo lightStorageBufferInfo{ .buffer = s_Data->StorageBuffers[i].Lights->GetBuffer(),
                                                               .offset = s_Data->StorageBuffers[i].Lights->GetOffset(),
                                                               .range = sizeof(GPULight) * MaxLights };

        const vk::DescriptorImageInfo globalAOImageInfo{ .sampler = *s_Data->LinearSampler,
                                                         .imageView = *s_Data->GTAOImage.ImageView,
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
        
        const vk::DescriptorBufferInfo lightClusterGridBufferInfo{ 
            .buffer = s_Data->StorageBuffers[i].ClusterGrid->GetBuffer(), 
            .offset = s_Data->StorageBuffers[i].ClusterGrid->GetOffset(),
            .range = s_Data->StorageBuffers[i].ClusterGrid->GetBufferSize() 
        };
        
        const vk::DescriptorBufferInfo lightClusterIndicesInfo{ 
            .buffer = s_Data->StorageBuffers[i].ClusterLightIndices->GetBuffer(),
            .offset = s_Data->StorageBuffers[i].ClusterLightIndices->GetOffset(),
            .range = s_Data->StorageBuffers[i].ClusterLightIndices->GetBufferSize()
        };
        
        const vk::DescriptorBufferInfo lightClusterCountersInfo{
            .buffer = s_Data->StorageBuffers[i].ClusterCounters->GetBuffer(),
            .offset = s_Data->StorageBuffers[i].ClusterCounters->GetOffset(),
            .range = s_Data->StorageBuffers[i].ClusterCounters->GetBufferSize()
        };
        
        // Keep the descriptor set valid even if cubeImageArrays are not supported
        const vk::ImageView omniShadowView = s_Data->PointShadowMap.Enabled
            ? *s_Data->PointShadowMap.ReadImageView
            : *s_Data->ShadowMap.ReadImageView;
        const vk::DescriptorImageInfo omniShadowImageInfo{  .sampler = *s_Data->PointShadowSampler,
                                                            .imageView = omniShadowView,
                                                            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &sceneBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &paramsBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBufferDynamic,
                                    .pBufferInfo = &perObjectBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &shadowMapImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 4,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &s_Data->Skybox.IrradianceCubeTexture->GetDescriptorInfo() },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 5,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &s_Data->Skybox.LutBrdfTexture->GetDescriptorInfo() },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 6,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &s_Data->Skybox.PrefilteredCubeTexture->GetDescriptorInfo() },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 8,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                                    .pBufferInfo = &lightStorageBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 9,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &globalAOImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 10,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &omniShadowImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 11,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                                    .pBufferInfo = &lightClusterGridBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].scene,
                                    .dstBinding = 12,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                                    .pBufferInfo = &lightClusterIndicesInfo },
                
            // The TLAS descriptor will be updated later when the TLAS is built for the first time, since it requires a
            // valid acceleration structure handle.
        };

        device.updateDescriptorSets(descriptorWrites, {});

        s_Data->DescriptorSets[i].skybox = std::move(skyboxDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].skybox,
                                   "Skybox Descriptor Set[" + std::to_string(i) + "]");

        const std::vector skyboxDescriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].skybox,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &skyboxBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].skybox,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &paramsBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].skybox,
                                    .dstBinding = 4,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &skyboxImageInfo }
        };

        device.updateDescriptorSets(skyboxDescriptorWrites, {});

        if (i < lightCullingDescriptorSets.size())
        {
            s_Data->DescriptorSets[i].lightCulling = std::move(lightCullingDescriptorSets[i]);
            context.SetObjectDebugName(s_Data->DescriptorSets[i].lightCulling,
                                       "Light Culling Descriptor Set[" + std::to_string(i) + "]");

            const std::vector lightCullingDescriptorWrites = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].lightCulling,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eUniformBuffer,
                                        .pBufferInfo = &sceneBufferInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].lightCulling,
                                        .dstBinding = 1,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eStorageBuffer,
                                        .pBufferInfo = &lightStorageBufferInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].lightCulling,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eStorageBuffer,
                                        .pBufferInfo = &lightClusterGridBufferInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].lightCulling,
                                        .dstBinding = 3,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eStorageBuffer,
                                        .pBufferInfo = &lightClusterIndicesInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].lightCulling,
                                        .dstBinding = 4,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eStorageBuffer,
                                        .pBufferInfo = &lightClusterCountersInfo },
            };

            device.updateDescriptorSets(lightCullingDescriptorWrites, {});
        }
    }
}

void Renderer::UpdateEnvironment(const Scene& scene)
{
    const EnvironmentComponent* environment = nullptr;
    const auto environmentView = scene.GetRegistry().view<EnvironmentComponent>();
    for (const auto entity : environmentView)
    {
        const EnvironmentComponent& candidate = environmentView.get<EnvironmentComponent>(entity);
        if (!environment || (!environment->SkyboxTexture.IsValid() && candidate.SkyboxTexture.IsValid()))
            environment = &candidate;
    }

    const AssetHandle desiredHandle =
        environment && environment->SkyboxTexture.IsValid() ? environment->SkyboxTexture : AssetHandle::Invalid();
    const float desiredIntensity =
        environment && environment->SkyboxTexture.IsValid()
            ? SanitizeNonNegative(environment->Intensity, "environment intensity")
            : DefaultEnvironmentIntensity;
    const bool showSkybox = environment ? environment->IsSkyboxEnabled : true;

    bool textureChanged = false;
    if (desiredHandle.IsValid())
    {
        if (desiredHandle != s_Data->Skybox.CurrentEnvironmentHandle)
        {
            try
            {
                if (!Project::GetActive())
                    throw std::runtime_error("no active project for asset loading");

                Ref<TextureCube> environmentTexture = AssetManager::AsAsset<TextureCube>(desiredHandle);
                if (environmentTexture)
                {
                    s_Data->Skybox.SkyboxTexture = environmentTexture;
                    textureChanged = true;
                }
                else
                {
                    Log::CoreWarn("Environment asset {} is not a valid TextureCube; using the default environment",
                                  static_cast<uint64_t>(desiredHandle));
                }
            }
            catch (const std::exception& exception)
            {
                Log::CoreWarn("Failed to load environment asset {}: {}; using the default environment",
                              static_cast<uint64_t>(desiredHandle), exception.what());
            }

            // Do not retry a failing asset every frame. If it becomes valid, the
            // scene can clear/reassign the component to force a retry.
            s_Data->Skybox.CurrentEnvironmentHandle = desiredHandle;
        }
    }
    else if (s_Data->Skybox.CurrentEnvironmentHandle.IsValid())
    {
        s_Data->Skybox.SkyboxTexture = s_Data->Skybox.DefaultSkyboxTexture;
        s_Data->Skybox.CurrentEnvironmentHandle = AssetHandle::Invalid();
        textureChanged = true;
    }

    if (!s_Data->Skybox.SkyboxTexture)
        s_Data->Skybox.SkyboxTexture = s_Data->Skybox.DefaultSkyboxTexture;

    if (textureChanged)
        s_Data->Skybox.IsSkyboxDirty = true;

    s_Data->Skybox.Intensity =
        s_Data->Skybox.SkyboxTexture == s_Data->Skybox.DefaultSkyboxTexture
            ? DefaultEnvironmentIntensity
            : desiredIntensity;

    // Let the renderer's debug "Display Skybox" toggle remain usable when the
    // scene does not author an EnvironmentComponent.
    if (environment)
        s_Data->Skybox.ShowSkybox = showSkybox;
}

void Renderer::UpdateEnvironmentDescriptors()
{
    if (!s_Data->Skybox.SkyboxTexture ||
        !s_Data->Skybox.IrradianceCubeTexture ||
        !s_Data->Skybox.PrefilteredCubeTexture ||
        static_cast<VkDescriptorSet>(*s_Data->DescriptorSets[0].scene) == VK_NULL_HANDLE ||
        static_cast<VkDescriptorSet>(*s_Data->DescriptorSets[0].skybox) == VK_NULL_HANDLE)
    {
        return;
    }

    auto& device = VulkanContext::Get().GetDevice();

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; ++i)
    {
        const vk::DescriptorImageInfo skyboxImageInfo{
            .sampler = *s_Data->Skybox.SkyboxTexture->GetSampler(),
            .imageView = *s_Data->Skybox.SkyboxTexture->GetImageView(),
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };

        const std::array descriptorWrites = {
            vk::WriteDescriptorSet{
                .dstSet = *s_Data->DescriptorSets[i].scene,
                .dstBinding = 4,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &s_Data->Skybox.IrradianceCubeTexture->GetDescriptorInfo()
            },
            vk::WriteDescriptorSet{
                .dstSet = *s_Data->DescriptorSets[i].scene,
                .dstBinding = 6,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &s_Data->Skybox.PrefilteredCubeTexture->GetDescriptorInfo()
            },
            vk::WriteDescriptorSet{
                .dstSet = *s_Data->DescriptorSets[i].skybox,
                .dstBinding = 4,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &skyboxImageInfo
            }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }
}

void Renderer::CreateSkyboxResources()
{
    KBRAssert(s_Data->Skybox.SkyboxTexture != nullptr,
              "Skybox texture has to be set before creating skybox resources");

    if (s_Data->Skybox.SkyboxMesh == nullptr) {
        // The project has not been initialized this far
        // s_Data->Skybox.SkyboxMesh = AssetManager::GetDefaultCubeMesh();
        s_Data->Skybox.SkyboxMesh = ModelLoader::LoadModel(EnginePaths::Assets() / "Models/cube.gltf", None);
    }
    if (s_Data->Skybox.LutBrdfTexture == nullptr) {
        s_Data->Skybox.LutBrdfTexture = CreateRef<Texture2D>();
        SkyboxUtils::GenerateBRDFLUT(*s_Data->Skybox.LutBrdfTexture);
    }

    if (!s_Data->Skybox.IrradianceCubeTexture ||
        !s_Data->Skybox.PrefilteredCubeTexture ||
        s_Data->Skybox.IsSkyboxDirty)
    {
        if (s_Data->Skybox.IsSkyboxDirty &&
            (s_Data->Skybox.IrradianceCubeTexture || s_Data->Skybox.PrefilteredCubeTexture))
        {
            // The previous IBL maps may still be referenced by an in-flight
            // frame. Wait before replacing them.
            VulkanContext::Get().WaitIdle();
            s_Data->Skybox.IrradianceCubeTexture = nullptr;
            s_Data->Skybox.PrefilteredCubeTexture = nullptr;
        }

        s_Data->Skybox.IrradianceCubeTexture = CreateRef<TextureCube>();
        s_Data->Skybox.PrefilteredCubeTexture = CreateRef<TextureCube>();

        SkyboxUtils::GenerateIrradianceCube(
            *s_Data->Skybox.IrradianceCubeTexture, s_Data->Skybox.SkyboxTexture->descriptor, *s_Data->Skybox.SkyboxMesh);
        SkyboxUtils::GeneratePrefilteredEnvMap(
            *s_Data->Skybox.PrefilteredCubeTexture, s_Data->Skybox.SkyboxTexture->descriptor, *s_Data->Skybox.SkyboxMesh);

        s_Data->Skybox.IsSkyboxDirty = false;
        UpdateEnvironmentDescriptors();
    }
}

void Renderer::CreateTransparencyResources(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->Transparency.AccumulationImage.Format != vk::Format::eUndefined,
              "Accumulation format has to be set before creating transparency resources");
    KBRAssert(s_Data->Transparency.RevealageImage.Format != vk::Format::eUndefined,
              "Revealage format has to be set before creating transparency resources");
    KBRAssert(s_Data->Transparency.DistortionImage.Format != vk::Format::eUndefined,
              "Distortion format has to be set before creating transparency resources");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    // Accumulation

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->Transparency.AccumulationImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->Transparency.AccumulationImage.Image,
                s_Data->Transparency.AccumulationImage.ImageMemory);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->Transparency.AccumulationImage.Image)),
        vk::ObjectType::eImage,
        "Accumulation Image");

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->Transparency.AccumulationImage.ImageMemory)),
        vk::ObjectType::eDeviceMemory,
        "Accumulation Image Memory");

    s_Data->Transparency.AccumulationImage.ImageView = CreateImageView(device,
                                                                       s_Data->Transparency.AccumulationImage.Image,
                                                                       s_Data->Transparency.AccumulationImage.Format,
                                                                       vk::ImageAspectFlagBits::eColor,
                                                                       mipLevels);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->Transparency.AccumulationImage.ImageView)),
        vk::ObjectType::eImageView,
        "Accumulation Image View");

    // Revealage

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->Transparency.RevealageImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->Transparency.RevealageImage.Image,
                s_Data->Transparency.RevealageImage.ImageMemory);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->Transparency.RevealageImage.Image)),
        vk::ObjectType::eImage,
        "Revealage Image");

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->Transparency.RevealageImage.ImageMemory)),
        vk::ObjectType::eDeviceMemory,
        "Revealage Image Memory");

    s_Data->Transparency.RevealageImage.ImageView = CreateImageView(device,
                                                                    s_Data->Transparency.RevealageImage.Image,
                                                                    s_Data->Transparency.RevealageImage.Format,
                                                                    vk::ImageAspectFlagBits::eColor,
                                                                    mipLevels);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->Transparency.RevealageImage.ImageView)),
        vk::ObjectType::eImageView,
        "Revealage Image View");

    // Distortion

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->Transparency.DistortionImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->Transparency.DistortionImage.Image,
                s_Data->Transparency.DistortionImage.ImageMemory);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->Transparency.DistortionImage.Image)),
        vk::ObjectType::eImage,
        "Distortion Image");

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->Transparency.DistortionImage.ImageMemory)),
        vk::ObjectType::eDeviceMemory,
        "Distortion Image Memory");

    s_Data->Transparency.DistortionImage.ImageView = CreateImageView(device,
                                                                     s_Data->Transparency.DistortionImage.Image,
                                                                     s_Data->Transparency.DistortionImage.Format,
                                                                     vk::ImageAspectFlagBits::eColor,
                                                                     mipLevels);

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->Transparency.DistortionImage.ImageView)),
        vk::ObjectType::eImageView,
        "Distortion Image View");
}

void Renderer::SetupTransparencyDescriptors()
{
    KBRAssert(s_Data->DescriptorPool != nullptr,
              "Descriptor pool has to be created before setting up transparency descriptors");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    std::vector<vk::DescriptorSetLayoutBinding> bindings = {
        vk::DescriptorSetLayoutBinding{ // Opaque color
            .binding = 0,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Opaque depth
            .binding = 1,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Accumulation
            .binding = 2,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Revealage
            .binding = 3,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Distortion
            .binding = 4,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Global lighting data
            .binding = 5,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
            .pImmutableSamplers = nullptr },
    };

    const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                        .pBindings = bindings.data() };

    s_Data->DescriptorSetLayouts.composite = vk::raii::DescriptorSetLayout{ device, layoutInfo };
    context.SetObjectDebugName(s_Data->DescriptorSetLayouts.composite, "Composite Descriptor Set Layout");

    const std::vector<vk::DescriptorSetLayout> compositeSetLayouts(s_Data->DescriptorSets.size(),
                                                                   *s_Data->DescriptorSetLayouts.composite);

    const vk::DescriptorSetAllocateInfo allocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                   .descriptorSetCount =
                                                   static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                                   .pSetLayouts = compositeSetLayouts.data() };

    std::vector<vk::raii::DescriptorSet> compositeDescriptorSets = device.allocateDescriptorSets(allocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].resolve = std::move(compositeDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].resolve,
                                   "Composite Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorImageInfo opaqueColorImageInfo{ .sampler = *s_Data->LinearSampler,
                                                            .imageView = *s_Data->ColorImage.ImageView,
                                                            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo opaqueDepthImageInfo{ .sampler = *s_Data->PointSampler,
                                                            .imageView = *s_Data->DepthImage.ImageView,
                                                            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo accumulationImageInfo{ .sampler = *s_Data->PointSampler,
                                                             .imageView =
                                                             *s_Data->Transparency.AccumulationImage.ImageView,
                                                             .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo revealageImageInfo{ .sampler = *s_Data->PointSampler,
                                                          .imageView = *s_Data->Transparency.RevealageImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo distortionImageInfo{ .sampler = *s_Data->LinearSampler,
                                                           .imageView = *s_Data->Transparency.DistortionImage.ImageView,
                                                           .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].resolve,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &opaqueColorImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].resolve,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &opaqueDepthImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].resolve,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &accumulationImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].resolve,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &revealageImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].resolve,
                                    .dstBinding = 4,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &distortionImageInfo },
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }
}

void Renderer::CreateGTAOImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->GTAOImage.Format != vk::Format::eUndefined,
              "GTAO image format has to be set before creating GTAO image!");
    KBRAssert(s_Data->GTAOScratchImage.Format != vk::Format::eUndefined,
              "GTAO scratch image format has to be set before creating GTAO image!");
    KBRAssert(s_Data->GTAOImage.Format == s_Data->GTAOScratchImage.Format,
              "GTAO image format must be the same as GTAO scratch image format!");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->GTAOImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->GTAOImage.Image,
                s_Data->GTAOImage.ImageMemory);

    context.SetObjectDebugName(s_Data->GTAOImage.Image, "GTAO Image");
    context.SetObjectDebugName(s_Data->GTAOImage.ImageMemory, "GTAO Image Memory");

    s_Data->GTAOImage.ImageView = CreateImageView(
        device, s_Data->GTAOImage.Image, s_Data->GTAOImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    context.SetObjectDebugName(s_Data->GTAOImage.ImageView, "GTAO Image View");
    s_Data->GTAOImage.CurrentLayout = vk::ImageLayout::eUndefined;
    s_Data->GTAOScratchImage.CurrentLayout = vk::ImageLayout::eUndefined;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->GTAOScratchImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->GTAOScratchImage.Image,
                s_Data->GTAOScratchImage.ImageMemory);

    context.SetObjectDebugName(s_Data->GTAOScratchImage.Image, "GTAO Scratch Image");
    context.SetObjectDebugName(s_Data->GTAOScratchImage.ImageMemory, "GTAO Scratch Image Memory");

    s_Data->GTAOScratchImage.ImageView = CreateImageView(device,
                                                         s_Data->GTAOScratchImage.Image,
                                                         s_Data->GTAOScratchImage.Format,
                                                         vk::ImageAspectFlagBits::eColor,
                                                         mipLevels);
    context.SetObjectDebugName(s_Data->GTAOScratchImage.ImageView, "GTAO Scratch Image View");
}

void Renderer::SetupGTAODescriptors()
{
    KBRAssert(s_Data->DescriptorPool != nullptr,
              "Descriptor pool has to be created before setting up GTAO descriptors");
    KBRAssert(s_Data->DescriptorSetLayouts.gtao != nullptr,
              "GTAO descriptor set layout has to be created before setting up GTAO descriptors");
    KBRAssert(s_Data->DescriptorSetLayouts.crossBilateralBlur != nullptr,
              "Cross-bilateral blur descriptor set layout has to be created before setting up GTAO descriptors");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const std::vector<vk::DescriptorSetLayout> gtaoSetLayouts(s_Data->DescriptorSets.size(),
                                                              *s_Data->DescriptorSetLayouts.gtao);

    const vk::DescriptorSetAllocateInfo allocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                   .descriptorSetCount =
                                                   static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                                   .pSetLayouts = gtaoSetLayouts.data() };

    const vk::DescriptorImageInfo opaqueDepthImageInfo{ .sampler = *s_Data->PointSampler,
                                                        .imageView = *s_Data->DepthImage.ImageView,
                                                        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

    const vk::DescriptorImageInfo normalTextureImageInfo{ .sampler = *s_Data->PointSampler,
                                                          .imageView = *s_Data->NormalImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

    std::vector<vk::raii::DescriptorSet> gtaoDescriptorSets = device.allocateDescriptorSets(allocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].gtao = std::move(gtaoDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].gtao, "GTAO Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorBufferInfo gtaoConstantsBufferInfo{ .buffer = s_Data->UniformBuffers[i].gtao->GetBuffer(),
                                                                .offset = s_Data->UniformBuffers[i].gtao->GetOffset(),
                                                                .range = sizeof(GTAOConstants) };

        const vk::DescriptorImageInfo gtaoStorageImageInfo{ .sampler = *s_Data->PointSampler,
                                                            .imageView = *s_Data->GTAOImage.ImageView,
                                                            .imageLayout = vk::ImageLayout::eGeneral };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].gtao,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &gtaoConstantsBufferInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].gtao,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &opaqueDepthImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].gtao,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalTextureImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].gtao,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &gtaoStorageImageInfo }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }

    const std::vector<vk::DescriptorSetLayout> blurSetLayouts(s_Data->DescriptorSets.size(),
                                                              *s_Data->DescriptorSetLayouts.crossBilateralBlur);

    const vk::DescriptorSetAllocateInfo blurAllocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                       .descriptorSetCount =
                                                       static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                                       .pSetLayouts = blurSetLayouts.data() };

    std::vector<vk::raii::DescriptorSet> horizontalBlurDescriptorSets = device.allocateDescriptorSets(blurAllocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].crossBilateralBlurHorizontal = std::move(horizontalBlurDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].crossBilateralBlurHorizontal,
                                   "Cross-Bilateral Blur Horizontal Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorImageInfo gtaoInputImageInfo{ .sampler = *s_Data->PointSampler,
                                                          .imageView = *s_Data->GTAOImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo gtaoWriteStorageImageInfo{ .sampler = *s_Data->PointSampler,
                                                                 .imageView = *s_Data->GTAOScratchImage.ImageView,
                                                                 .imageLayout = vk::ImageLayout::eGeneral };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurHorizontal,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &gtaoInputImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurHorizontal,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &opaqueDepthImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurHorizontal,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalTextureImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurHorizontal,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &gtaoWriteStorageImageInfo }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }

    std::vector<vk::raii::DescriptorSet> verticalBlurDescriptorSets = device.allocateDescriptorSets(blurAllocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].crossBilateralBlurVertical = std::move(verticalBlurDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].crossBilateralBlurVertical,
                                   "Cross-Bilateral Blur Vertical Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorImageInfo gtaoInputImageInfo{ .sampler = *s_Data->PointSampler,
                                                          .imageView = *s_Data->GTAOScratchImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo gtaoWriteStorageImageInfo{ .sampler = *s_Data->PointSampler,
                                                                 .imageView = *s_Data->GTAOImage.ImageView,
                                                                 .imageLayout = vk::ImageLayout::eGeneral };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurVertical,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &gtaoInputImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurVertical,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &opaqueDepthImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurVertical,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &normalTextureImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].crossBilateralBlurVertical,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eStorageImage,
                                    .pImageInfo = &gtaoWriteStorageImageInfo }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }
}

void Renderer::CreateFXAAImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->CompositeImage.Format != vk::Format::eUndefined,
              "Composite image format has to be set before creating composite image!");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->CompositeImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->CompositeImage.Image,
                s_Data->CompositeImage.ImageMemory);

    context.SetObjectDebugName(s_Data->CompositeImage.Image, "Composite Image");
    context.SetObjectDebugName(s_Data->CompositeImage.ImageMemory, "Composite Image Memory");

    s_Data->CompositeImage.ImageView = CreateImageView(device,
                                                       s_Data->CompositeImage.Image,
                                                       s_Data->CompositeImage.Format,
                                                       vk::ImageAspectFlagBits::eColor,
                                                       mipLevels);
    context.SetObjectDebugName(s_Data->CompositeImage.ImageView, "Composite Image View");
}

void Renderer::SetupFXAADescriptors()
{
    KBRAssert(s_Data->DescriptorPool != nullptr,
              "Descriptor pool has to be created before setting up FXAA descriptors");
    KBRAssert(s_Data->DescriptorSetLayouts.fxaa != nullptr,
              "FXAA descriptor set layout has to be created before setting up FXAA descriptors");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const std::vector<vk::DescriptorSetLayout> fxaaSetLayouts(s_Data->DescriptorSets.size(),
                                                              *s_Data->DescriptorSetLayouts.fxaa);

    const vk::DescriptorSetAllocateInfo allocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                   .descriptorSetCount =
                                                   static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                                   .pSetLayouts = fxaaSetLayouts.data() };

    std::vector<vk::raii::DescriptorSet> fxaaDescriptorSets = device.allocateDescriptorSets(allocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].fxaa = std::move(fxaaDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].fxaa, "FXAA Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorImageInfo resolveImageInfo{ .sampler = nullptr,
                                                           .imageView = *s_Data->ResolveImage.ImageView,
                                                           .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo linearSamplerInfo{ .sampler = *s_Data->LinearSampler,
                                                         .imageView = nullptr,
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo bloomTextureInfo{ .sampler = *s_Data->LinearSampler,
                                                        .imageView = *s_Data->Bloom.ImageViews[0],
                                                        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorBufferInfo globalLightingBufferInfo{
            .buffer = s_Data->UniformBuffers[i].globalLighting->GetBuffer(),
            .offset = s_Data->UniformBuffers[i].globalLighting->GetOffset(),
            .range = sizeof(GlobalLighting)
        };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].fxaa,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eSampledImage,
                                    .pImageInfo = &resolveImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].fxaa,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eSampler,
                                    .pImageInfo = &linearSamplerInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].fxaa,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &bloomTextureInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].fxaa,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &globalLightingBufferInfo }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }
}

void Renderer::CreateBloomImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->Bloom.Format != vk::Format::eUndefined,
              "Bloom image format has to be set before creating bloom resources!");

    const uint32_t bloomWidth = width / 2;
    const uint32_t bloomHeight = height / 2;
    const uint32_t mipLevels = s_Data->Bloom.MipLevels;

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    CreateImage(device,
                bloomWidth,
                bloomHeight,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->Bloom.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eStorage,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->Bloom.Image,
                s_Data->Bloom.ImageMemory);

    context.SetObjectDebugName(s_Data->Bloom.Image, "Bloom Image");
    context.SetObjectDebugName(s_Data->Bloom.ImageMemory, "Bloom Image Memory");

    s_Data->Bloom.CurrentLayout = vk::ImageLayout::eUndefined;

    s_Data->Bloom.MipSizes.clear();
    s_Data->Bloom.MipSizes.reserve(mipLevels);

    s_Data->Bloom.ImageViews.clear();
    s_Data->Bloom.ImageViews.reserve(mipLevels);

    for (uint32_t i = 0; i < mipLevels; i++) {
        const uint32_t mipWidth = bloomWidth >> i;
        const uint32_t mipHeight = bloomHeight >> i;

        s_Data->Bloom.MipSizes.emplace_back(mipWidth, mipHeight);

        const vk::ImageViewCreateInfo viewInfo{ .flags = {},
                                                .image = *s_Data->Bloom.Image,
                                                .viewType = vk::ImageViewType::e2D,
                                                .format = s_Data->Bloom.Format,
                                                .subresourceRange = { .aspectMask = vk::ImageAspectFlagBits::eColor,
                                                                      .baseMipLevel = i,
                                                                      .levelCount = 1,
                                                                      .baseArrayLayer = 0,
                                                                      .layerCount = 1 } };
        s_Data->Bloom.ImageViews.push_back(device.createImageView(viewInfo));
        context.SetObjectDebugName(s_Data->Bloom.ImageViews.back(), "Bloom Image View[" + std::to_string(i) + "]");
    }
}

void Renderer::SetupBloomDescriptors()
{
    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();
    const uint32_t mipCount = s_Data->Bloom.MipLevels;

    if (s_Data->Bloom.ExtractSet == nullptr) {
        const vk::DescriptorSetAllocateInfo extractAllocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                              .descriptorSetCount = 1,
                                                              .pSetLayouts = &*s_Data->DescriptorSetLayouts.bloom };

        s_Data->Bloom.ExtractSet = std::move(device.allocateDescriptorSets(extractAllocInfo).front());

        std::vector<vk::DescriptorSetLayout> mipLayouts(mipCount - 1, *s_Data->DescriptorSetLayouts.bloom);
        const vk::DescriptorSetAllocateInfo mipAllocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                          .descriptorSetCount = mipCount - 1,
                                                          .pSetLayouts = mipLayouts.data() };

        s_Data->Bloom.DownsampleSets = device.allocateDescriptorSets(mipAllocInfo);
        s_Data->Bloom.UpsampleSets = device.allocateDescriptorSets(mipAllocInfo);
    }

    std::vector<vk::WriteDescriptorSet> writes;

    std::vector<vk::DescriptorImageInfo> imageInfos;
    imageInfos.reserve(3 + (mipCount - 1) * 5);

    // Write Extract Set (Resolve Image -> Bloom Mip 0)
    imageInfos.push_back(
        { *s_Data->LinearSampler, *s_Data->ResolveImage.ImageView, vk::ImageLayout::eShaderReadOnlyOptimal });
    imageInfos.push_back({ *s_Data->LinearSampler, *s_Data->Bloom.ImageViews[0], vk::ImageLayout::eGeneral });
    imageInfos.push_back(
        { *s_Data->LinearSampler, *s_Data->BloomMaskImage.ImageView, vk::ImageLayout::eShaderReadOnlyOptimal });

    writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.ExtractSet,
                                             .dstBinding = 0,
                                             .dstArrayElement = 0,
                                             .descriptorCount = 1,
                                             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                             .pImageInfo = &imageInfos[0] });
    writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.ExtractSet,
                                             .dstBinding = 1,
                                             .dstArrayElement = 0,
                                             .descriptorCount = 1,
                                             .descriptorType = vk::DescriptorType::eStorageImage,
                                             .pImageInfo = &imageInfos[1] });
    writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.ExtractSet,
                                             .dstBinding = 2,
                                             .dstArrayElement = 0,
                                             .descriptorCount = 1,
                                             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                             .pImageInfo = &imageInfos[2] });

    // Write Downsample and Upsample Sets
    for (uint32_t i = 0; i < mipCount - 1; i++) {
        const uint32_t baseIdx = static_cast<uint32_t>(imageInfos.size());

        // Downsample: Reads Mip i, Writes Mip i+1
        imageInfos.push_back({ .sampler = *s_Data->LinearSampler, .imageView = *s_Data->Bloom.ImageViews[i], .imageLayout = vk::ImageLayout::eGeneral });
        imageInfos.push_back({ .sampler = *s_Data->LinearSampler, .imageView = *s_Data->Bloom.ImageViews[i + 1], .imageLayout = vk::ImageLayout::eGeneral });
        writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.DownsampleSets[i],
                                                 .dstBinding = 0,
                                                 .dstArrayElement = 0,
                                                 .descriptorCount = 1,
                                                 .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                                 .pImageInfo = &imageInfos[baseIdx] });
        writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.DownsampleSets[i],
                                                 .dstBinding = 1,
                                                 .dstArrayElement = 0,
                                                 .descriptorCount = 1,
                                                 .descriptorType = vk::DescriptorType::eStorageImage,
                                                 .pImageInfo = &imageInfos[baseIdx + 1] });
        writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.DownsampleSets[i],
                                                 .dstBinding = 2,
                                                 .dstArrayElement = 0,
                                                 .descriptorCount = 1,
                                                 .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                                 .pImageInfo = &imageInfos[baseIdx] });

        // Upsample: Reads Mip i+1, Writes Mip i
        imageInfos.push_back({ *s_Data->LinearSampler, *s_Data->Bloom.ImageViews[i + 1], vk::ImageLayout::eGeneral });
        imageInfos.push_back({ *s_Data->LinearSampler, *s_Data->Bloom.ImageViews[i], vk::ImageLayout::eGeneral });
        writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.UpsampleSets[i],
                                                 .dstBinding = 0,
                                                 .dstArrayElement = 0,
                                                 .descriptorCount = 1,
                                                 .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                                 .pImageInfo = &imageInfos[baseIdx + 2] });
        writes.push_back(vk::WriteDescriptorSet{ .dstSet = *s_Data->Bloom.UpsampleSets[i],
                                                 .dstBinding = 1,
                                                 .dstArrayElement = 0,
                                                 .descriptorCount = 1,
                                                 .descriptorType = vk::DescriptorType::eStorageImage,
                                                 .pImageInfo = &imageInfos[baseIdx + 3] });
    }

    device.updateDescriptorSets(writes, {});
}

void Renderer::CreateBloomResources(const uint32_t width, const uint32_t height)
{
    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    s_Data->Bloom.Format = context.FindSupportedFormat({ vk::Format::eR16G16B16A16Sfloat },
                                                       vk::ImageTiling::eOptimal,
                                                       vk::FormatFeatureFlagBits::eStorageImage |
                                                       vk::FormatFeatureFlagBits::eSampledImage);

    CreateBloomImage(width, height);

    std::vector<vk::DescriptorSetLayoutBinding> bindings = {
        vk::DescriptorSetLayoutBinding{ // Source
            .binding = 0,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Destination
            .binding = 1,
            .descriptorType = vk::DescriptorType::eStorageImage,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
            .pImmutableSamplers = nullptr },
        vk::DescriptorSetLayoutBinding{ // Bloom mask
            .binding = 2,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
            .pImmutableSamplers = nullptr },
    };

    const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                        .pBindings = bindings.data() };

    s_Data->DescriptorSetLayouts.bloom = vk::raii::DescriptorSetLayout{ device, layoutInfo };
    context.SetObjectDebugName(s_Data->DescriptorSetLayouts.bloom, "Bloom Descriptor Set Layout");

    const std::array setLayouts = { *s_Data->DescriptorSetLayouts.bloom };

    constexpr vk::PushConstantRange downsamplePushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                                                 .offset = 0,
                                                                 .size = sizeof(BloomData::DownsamplePushConstants) };

    const vk::PipelineLayoutCreateInfo bloomDowsamplePipelineLayoutInfo{ .setLayoutCount =
                                                                         static_cast<uint32_t>(setLayouts.size()),
                                                                         .pSetLayouts = setLayouts.data(),
                                                                         .pushConstantRangeCount = 1,
                                                                         .pPushConstantRanges =
                                                                         &downsamplePushConstantRange };

    s_Data->Bloom.DownsamplePipelineLayout = vk::raii::PipelineLayout{ device, bloomDowsamplePipelineLayoutInfo };
    context.SetObjectDebugName(s_Data->Bloom.DownsamplePipelineLayout, "Bloom Downsample Pipeline Layout");

    ComputePipelineSpecification bloomDownsamplePipelineSpec{};
    bloomDownsamplePipelineSpec.Name = "Bloom Downsample Pipeline";
    bloomDownsamplePipelineSpec.Shader = CreateRef<Shader>("bloom_downsample", "Bloom Downsample");
    bloomDownsamplePipelineSpec.PipelineLayout = *s_Data->Bloom.DownsamplePipelineLayout;

    s_Data->Bloom.DownsamplePipeline = CreateRef<ComputePipeline>(bloomDownsamplePipelineSpec);

    constexpr vk::PushConstantRange upsamplePushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                                               .offset = 0,
                                                               .size = sizeof(BloomData::UpsamplePushConstants) };

    const vk::PipelineLayoutCreateInfo bloomUpsamplePipelineLayoutInfo{ .setLayoutCount =
                                                                        static_cast<uint32_t>(setLayouts.size()),
                                                                        .pSetLayouts = setLayouts.data(),
                                                                        .pushConstantRangeCount = 1,
                                                                        .pPushConstantRanges =
                                                                        &upsamplePushConstantRange };

    s_Data->Bloom.UpsamplePipelineLayout = vk::raii::PipelineLayout{ device, bloomUpsamplePipelineLayoutInfo };
    context.SetObjectDebugName(s_Data->Bloom.UpsamplePipelineLayout, "Bloom Upsample Pipeline Layout");

    ComputePipelineSpecification bloomUpsamplePipelineSpec{};
    bloomUpsamplePipelineSpec.Name = "Bloom Upsample Pipeline";
    bloomUpsamplePipelineSpec.Shader = CreateRef<Shader>("bloom_upsample", "Bloom Upsample");
    bloomUpsamplePipelineSpec.PipelineLayout = *s_Data->Bloom.UpsamplePipelineLayout;

    s_Data->Bloom.UpsamplePipeline = CreateRef<ComputePipeline>(bloomUpsamplePipelineSpec);
}

void Renderer::SetupTonemappingResolveDescriptors()
{
    KBRAssert(s_Data->DescriptorPool != nullptr,
              "Descriptor pool has to be created before setting up tonemapping descriptors");
    KBRAssert(
        s_Data->DescriptorSetLayouts.tonemappingResolve != nullptr,
        "Tonemapping resolve descriptor set layout has to be created before setting up tonemapping descriptors");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const std::vector<vk::DescriptorSetLayout> tonemappingSetLayouts(s_Data->DescriptorSets.size(),
                                                                     *s_Data->DescriptorSetLayouts.tonemappingResolve);

    const vk::DescriptorSetAllocateInfo allocInfo{ .descriptorPool = *s_Data->DescriptorPool,
                                                   .descriptorSetCount =
                                                   static_cast<uint32_t>(s_Data->DescriptorSets.size()),
                                                   .pSetLayouts = tonemappingSetLayouts.data() };

    std::vector<vk::raii::DescriptorSet> tonemappingDescriptorSets = device.allocateDescriptorSets(allocInfo);

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        s_Data->DescriptorSets[i].tonemappingResolve = std::move(tonemappingDescriptorSets[i]);
        context.SetObjectDebugName(s_Data->DescriptorSets[i].tonemappingResolve,
                                   "Tonemapping Resolve Descriptor Set[" + std::to_string(i) + "]");

        const vk::DescriptorImageInfo sceneColorImageInfo{ .sampler = nullptr,
                                                           .imageView = *s_Data->OutputImage.ImageView,
                                                           .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo linearSamplerInfo{ .sampler = *s_Data->LinearSampler,
                                                         .imageView = nullptr,
                                                         .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorImageInfo bloomTextureInfo{ .sampler = *s_Data->LinearSampler,
                                                        .imageView = *s_Data->Bloom.ImageViews[0],
                                                        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

        const vk::DescriptorBufferInfo globalLightingBufferInfo{
            .buffer = s_Data->UniformBuffers[i].globalLighting->GetBuffer(),
            .offset = s_Data->UniformBuffers[i].globalLighting->GetOffset(),
            .range = sizeof(GlobalLighting)
        };

        const std::vector descriptorWrites = {
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].tonemappingResolve,
                                    .dstBinding = 0,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eSampledImage,
                                    .pImageInfo = &sceneColorImageInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].tonemappingResolve,
                                    .dstBinding = 1,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eSampler,
                                    .pImageInfo = &linearSamplerInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].tonemappingResolve,
                                    .dstBinding = 2,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                    .pImageInfo = &bloomTextureInfo },
            vk::WriteDescriptorSet{ .dstSet = *s_Data->DescriptorSets[i].tonemappingResolve,
                                    .dstBinding = 3,
                                    .dstArrayElement = 0,
                                    .descriptorCount = 1,
                                    .descriptorType = vk::DescriptorType::eUniformBuffer,
                                    .pBufferInfo = &globalLightingBufferInfo }
        };

        device.updateDescriptorSets(descriptorWrites, {});
    }
}

void Renderer::CreateOutputImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->OutputImage.Format != vk::Format::eUndefined,
              "Output image format has to be set before creating output image!");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();
    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->OutputImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->OutputImage.Image,
                s_Data->OutputImage.ImageMemory);

    context.SetObjectDebugName(s_Data->OutputImage.Image, "Upscaler Output Image");
    context.SetObjectDebugName(s_Data->OutputImage.ImageMemory, "Upscaler Output Image Memory");
    s_Data->OutputImage.ImageView = CreateImageView(device,
                                                    s_Data->OutputImage.Image,
                                                    s_Data->OutputImage.Format,
                                                    vk::ImageAspectFlagBits::eColor,
                                                    mipLevels);
    context.SetObjectDebugName(s_Data->OutputImage.ImageView, "Upscaler Output Image View");
    s_Data->OutputImage.CurrentLayout = vk::ImageLayout::eUndefined;
    s_Data->FinalImage.CurrentLayout = vk::ImageLayout::eUndefined;
}

void Renderer::CreateFinalImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->CompositeImage.Format != vk::Format::eUndefined,
              "Final image format has to be set before creating the final image!");

    s_Data->FinalImage.Format = s_Data->CompositeImage.Format;

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();
    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->CompositeImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
                    vk::ImageUsageFlagBits::eTransferSrc,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->FinalImage.Image,
                s_Data->FinalImage.ImageMemory);

    context.SetObjectDebugName(s_Data->FinalImage.Image, "Final Tonemapped Image");
    context.SetObjectDebugName(s_Data->FinalImage.ImageMemory, "Final Tonemapped Image Memory");
    s_Data->FinalImage.ImageView = CreateImageView(device,
                                                   s_Data->FinalImage.Image,
                                                   s_Data->CompositeImage.Format,
                                                   vk::ImageAspectFlagBits::eColor,
                                                   mipLevels);
    context.SetObjectDebugName(s_Data->FinalImage.ImageView, "Final Tonemapped Image View");
}

void Renderer::CreateSMAATextures()
{
    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint64_t areaWidth = 160, areaHeight = 560;
    constexpr vk::DeviceSize areaSize = areaWidth * areaHeight * 2; // 2 bytes per pixel
    constexpr vk::Format areaFormat = vk::Format::eR8G8Unorm;

    constexpr uint64_t searchWidth = 66, searchHeight = 33;
    constexpr vk::DeviceSize searchSize = searchWidth * searchHeight * 1; // 1 byte per pixel
    constexpr vk::Format searchFormat = vk::Format::eR8Unorm;

    auto uploadLUT = [&](ImageData& outImage,
                         const unsigned char* byteData,
                         uint32_t width,
                         uint32_t height,
                         vk::Format format,
                         vk::DeviceSize size,
                         const std::string& debugName) {
        vk::raii::Buffer stagingBuffer = nullptr;
        vk::raii::DeviceMemory stagingMemory = nullptr;
        ::CreateBuffer(device,
                     size,
                     vk::BufferUsageFlagBits::eTransferSrc,
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
                     stagingBuffer,
                     stagingMemory);

        void* mappedData = stagingMemory.mapMemory(0, size);
        std::memcpy(mappedData, byteData, size);
        stagingMemory.unmapMemory();

        CreateImage(device,
                    width,
                    height,
                    1,
                    vk::SampleCountFlagBits::e1,
                    format,
                    vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal,
                    outImage.Image,
                    outImage.ImageMemory);

        context.SetObjectDebugName(outImage.Image, debugName);
        outImage.Format = format;

        outImage.ImageView = CreateImageView(device, outImage.Image, format, vk::ImageAspectFlagBits::eColor, 1);
        context.SetObjectDebugName(outImage.ImageView, debugName + " View");

        auto cmd = context.BeginSingleTimeCommands();

        const vk::ImageMemoryBarrier2 toTransferBarrier = { .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
                                                            .srcAccessMask = {},
                                                            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                                            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                                            .oldLayout = vk::ImageLayout::eUndefined,
                                                            .newLayout = vk::ImageLayout::eTransferDstOptimal,
                                                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                            .image = *outImage.Image,
                                                            .subresourceRange = {
                                                                vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 } };
        cmd.pipelineBarrier2({ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toTransferBarrier });

        const vk::BufferImageCopy copyRegion{ .bufferOffset = 0,
                                              .bufferRowLength = 0,
                                              .bufferImageHeight = 0,
                                              .imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 },
                                              .imageOffset = { 0, 0, 0 },
                                              .imageExtent = { width, height, 1 } };
        cmd.copyBufferToImage(*stagingBuffer, *outImage.Image, vk::ImageLayout::eTransferDstOptimal, copyRegion);

        const vk::ImageMemoryBarrier2 toShaderReadBarrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *outImage.Image,
            .subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 }
        };
        cmd.pipelineBarrier2({ .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &toShaderReadBarrier });

        context.EndSingleTimeCommands(cmd);
    };

    uploadLUT(s_Data->SMAAResources.AreaTexture,
              areaTexBytes,
              areaWidth,
              areaHeight,
              areaFormat,
              areaSize,
              "SMAA Area Texture");
    uploadLUT(s_Data->SMAAResources.SearchTexture,
              searchTexBytes,
              searchWidth,
              searchHeight,
              searchFormat,
              searchSize,
              "SMAA Search Texture");
}

void Renderer::CreateSMAADescriptorSetAndPipelineLayouts()
{

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr vk::PushConstantRange pushConstantRange{ .stageFlags = vk::ShaderStageFlagBits::eVertex |
                                                                     vk::ShaderStageFlagBits::eFragment,
                                                       .offset = 0,
                                                       .size = sizeof(SMAAData::PushConstants) };

    // Edge detection
    {
        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Tonemapped image
                .binding = 0,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Linear sampler
                .binding = 1,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Point sampler
                .binding = 2,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->SMAAResources.DescriptorSetLayouts.EdgeDetection = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSetLayouts.EdgeDetection,
                                   "SMAA Edge Detection Set Layout");

        const std::array setLayouts = { *s_Data->SMAAResources.DescriptorSetLayouts.EdgeDetection };

        const vk::PipelineLayoutCreateInfo pipelineLayoutInfo{ .setLayoutCount =
                                                               static_cast<uint32_t>(setLayouts.size()),
                                                               .pSetLayouts = setLayouts.data(),
                                                               .pushConstantRangeCount = 1,
                                                               .pPushConstantRanges = &pushConstantRange };

        s_Data->SMAAResources.EdgeDetectionPipelineLayout = vk::raii::PipelineLayout{ device, pipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.EdgeDetectionPipelineLayout,
                                   "SMAA Edge Detection Pipeline Layout");
    }

    // Blend Weight Calculation
    {
        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Edges texture
                .binding = 0,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Area texture
                .binding = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Search texture
                .binding = 2,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Linear sampler
                .binding = 3,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Point sampler
                .binding = 4,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->SMAAResources.DescriptorSetLayouts.BlendWeight = vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSetLayouts.BlendWeight,
                                   "SMAA Blend Weights Set Layout");

        const std::array setLayouts = { *s_Data->SMAAResources.DescriptorSetLayouts.BlendWeight };

        const vk::PipelineLayoutCreateInfo pipelineLayoutInfo{ .setLayoutCount =
                                                               static_cast<uint32_t>(setLayouts.size()),
                                                               .pSetLayouts = setLayouts.data(),
                                                               .pushConstantRangeCount = 1,
                                                               .pPushConstantRanges = &pushConstantRange };

        s_Data->SMAAResources.BlendWeightPipelineLayout = vk::raii::PipelineLayout{ device, pipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.BlendWeightPipelineLayout,
                                   "SMAA Blend Weights Pipeline Layout");
    }

    // Neighbourhood Blend
    {
        std::vector<vk::DescriptorSetLayoutBinding> bindings = {
            vk::DescriptorSetLayoutBinding{ // Tonemapped image
                .binding = 0,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Blend weights texture
                .binding = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Linear sampler
                .binding = 2,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
            vk::DescriptorSetLayoutBinding{ // Point sampler
                .binding = 3,
                .descriptorType = vk::DescriptorType::eSampler,
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eFragment,
                .pImmutableSamplers = nullptr },
        };

        const vk::DescriptorSetLayoutCreateInfo layoutInfo{ .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                            .pBindings = bindings.data() };

        s_Data->SMAAResources.DescriptorSetLayouts.NeighbourhoodBlend =
            vk::raii::DescriptorSetLayout{ device, layoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSetLayouts.NeighbourhoodBlend,
                                   "SMAA Neighbourhood Blend Set Layout");

        const std::array setLayouts = { *s_Data->SMAAResources.DescriptorSetLayouts.NeighbourhoodBlend };

        const vk::PipelineLayoutCreateInfo pipelineLayoutInfo{ .setLayoutCount =
                                                               static_cast<uint32_t>(setLayouts.size()),
                                                               .pSetLayouts = setLayouts.data(),
                                                               .pushConstantRangeCount = 1,
                                                               .pPushConstantRanges = &pushConstantRange };

        s_Data->SMAAResources.NeighborhoodBlendingPipelineLayout =
            vk::raii::PipelineLayout{ device, pipelineLayoutInfo };
        context.SetObjectDebugName(s_Data->SMAAResources.NeighborhoodBlendingPipelineLayout,
                                   "SMAA Neighbourhood Blend Pipeline Layout");
    }
}

void Renderer::CreateSMAAImages(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->SMAAResources.EdgesImage.Format != vk::Format::eUndefined,
              "SMAA edge detection image format has to be set before creating SMAA images!");
    KBRAssert(s_Data->SMAAResources.BlendImage.Format != vk::Format::eUndefined,
              "SMAA blend image format has to be set before creating SMAA images!");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->SMAAResources.EdgesImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->SMAAResources.EdgesImage.Image,
                s_Data->SMAAResources.EdgesImage.ImageMemory);

    context.SetObjectDebugName(s_Data->SMAAResources.EdgesImage.Image, "SMAA Edges Image");
    context.SetObjectDebugName(s_Data->SMAAResources.EdgesImage.ImageMemory, "SMAA Edges Image Memory");

    s_Data->SMAAResources.EdgesImage.ImageView = CreateImageView(device,
                                                                 s_Data->SMAAResources.EdgesImage.Image,
                                                                 s_Data->SMAAResources.EdgesImage.Format,
                                                                 vk::ImageAspectFlagBits::eColor,
                                                                 mipLevels);
    context.SetObjectDebugName(s_Data->SMAAResources.EdgesImage.ImageView, "SMAA Edges Image View");

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->SMAAResources.BlendImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->SMAAResources.BlendImage.Image,
                s_Data->SMAAResources.BlendImage.ImageMemory);

    context.SetObjectDebugName(s_Data->SMAAResources.BlendImage.Image, "SMAA Blend Image");
    context.SetObjectDebugName(s_Data->SMAAResources.BlendImage.ImageMemory, "SMAA Blend Image Memory");

    s_Data->SMAAResources.BlendImage.ImageView = CreateImageView(device,
                                                                 s_Data->SMAAResources.BlendImage.Image,
                                                                 s_Data->SMAAResources.BlendImage.Format,
                                                                 vk::ImageAspectFlagBits::eColor,
                                                                 mipLevels);
    context.SetObjectDebugName(s_Data->SMAAResources.BlendImage.ImageView, "SMAA Blend Image View");
}

void Renderer::SetupSMAADescriptors()
{
    KBRAssert(s_Data->DescriptorPool != nullptr,
              "Descriptor pool has to be created before setting up transparency descriptors");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    const vk::DescriptorImageInfo linearSamplerInfo{
        .sampler = *s_Data->LinearSampler,
        .imageView = nullptr,
    };
    const vk::DescriptorImageInfo pointSamplerInfo{
        .sampler = *s_Data->PointSampler,
        .imageView = nullptr,
    };
    const vk::DescriptorImageInfo resolveImageInfo{ .sampler = *s_Data->LinearSampler,
                                                       .imageView = *s_Data->ResolveImage.ImageView,
                                                       .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

    for (uint32_t i = 0; i < VulkanContext::MaxFramesInFlight; i++) {
        // Edge Detection Set
        {
            const vk::DescriptorSetAllocateInfo allocInfo{
                .descriptorPool = *s_Data->DescriptorPool,
                .descriptorSetCount = 1,
                .pSetLayouts = &*s_Data->SMAAResources.DescriptorSetLayouts.EdgeDetection
            };
            s_Data->SMAAResources.DescriptorSets[i].EdgeDetection =
                std::move(device.allocateDescriptorSets(allocInfo).front());
            context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSets[i].EdgeDetection,
                                       "SMAA Edge Detection Descriptor Set[" + std::to_string(i) + "]");

            const std::array write = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].EdgeDetection,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &resolveImageInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].EdgeDetection,
                                        .dstBinding = 1,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &linearSamplerInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].EdgeDetection,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &pointSamplerInfo }
            };
            device.updateDescriptorSets(write, {});
        }

        // Blend Weight Calculation Set
        {
            const vk::DescriptorSetAllocateInfo allocInfo{
                .descriptorPool = *s_Data->DescriptorPool,
                .descriptorSetCount = 1,
                .pSetLayouts = &*s_Data->SMAAResources.DescriptorSetLayouts.BlendWeight
            };
            s_Data->SMAAResources.DescriptorSets[i].BlendWeight =
                std::move(device.allocateDescriptorSets(allocInfo).front());
            context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                       "SMAA Blend Weights Descriptor Set[" + std::to_string(i) + "]");

            const vk::DescriptorImageInfo edgesImageInfo{ .sampler = *s_Data->LinearSampler,
                                                          .imageView = *s_Data->SMAAResources.EdgesImage.ImageView,
                                                          .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
            const vk::DescriptorImageInfo areaTextureInfo{ .sampler = *s_Data->LinearSampler,
                                                           .imageView = *s_Data->SMAAResources.AreaTexture.ImageView,
                                                           .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
            const vk::DescriptorImageInfo searchTextureInfo{ .sampler = *s_Data->LinearSampler,
                                                             .imageView =
                                                             *s_Data->SMAAResources.SearchTexture.ImageView,
                                                             .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };

            const std::array write = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &edgesImageInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                        .dstBinding = 1,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &areaTextureInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &searchTextureInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                        .dstBinding = 3,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &linearSamplerInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].BlendWeight,
                                        .dstBinding = 4,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &pointSamplerInfo }
            };
            device.updateDescriptorSets(write, {});
        }

        // Neighbourhood Blend Set
        {
            const vk::DescriptorSetAllocateInfo allocInfo{
                .descriptorPool = *s_Data->DescriptorPool,
                .descriptorSetCount = 1,
                .pSetLayouts = &*s_Data->SMAAResources.DescriptorSetLayouts.NeighbourhoodBlend
            };
            s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend =
                std::move(device.allocateDescriptorSets(allocInfo).front());
            context.SetObjectDebugName(s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend,
                                       "SMAA Neighbourhood Blend Descriptor Set[" + std::to_string(i) + "]");

            const vk::DescriptorImageInfo blendWeightsImageInfo{ .sampler = *s_Data->LinearSampler,
                                                                 .imageView =
                                                                 *s_Data->SMAAResources.BlendImage.ImageView,
                                                                 .imageLayout =
                                                                 vk::ImageLayout::eShaderReadOnlyOptimal };

            const std::array write = {
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &resolveImageInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend,
                                        .dstBinding = 1,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                        .pImageInfo = &blendWeightsImageInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &linearSamplerInfo },
                vk::WriteDescriptorSet{ .dstSet = *s_Data->SMAAResources.DescriptorSets[i].NeighbourhoodBlend,
                                        .dstBinding = 3,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = vk::DescriptorType::eSampler,
                                        .pImageInfo = &pointSamplerInfo }
            };
            device.updateDescriptorSets(write, {});
        }
    }
}

void Renderer::CreateReactiveImage(const uint32_t width, const uint32_t height)
{
    KBRAssert(s_Data->ReactiveImage.Format != vk::Format::eUndefined,
              "Reactive image format has to be set before creating reactive images!");

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    constexpr uint32_t mipLevels = 1;

    CreateImage(device,
                width,
                height,
                mipLevels,
                vk::SampleCountFlagBits::e1,
                s_Data->ReactiveImage.Format,
                vk::ImageTiling::eOptimal,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                s_Data->ReactiveImage.Image,
                s_Data->ReactiveImage.ImageMemory);

    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImage>(*s_Data->ReactiveImage.Image)),
                               vk::ObjectType::eImage,
                               "Reactive Image");

    context.SetObjectDebugName(
        reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(*s_Data->ReactiveImage.ImageMemory)),
        vk::ObjectType::eDeviceMemory,
        "Reactive Image Memory");

    s_Data->ReactiveImage.ImageView = CreateImageView(
        device, s_Data->ReactiveImage.Image, s_Data->ReactiveImage.Format, vk::ImageAspectFlagBits::eColor, mipLevels);
    context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkImageView>(*s_Data->ReactiveImage.ImageView)),
                               vk::ObjectType::eImageView,
                               "Reactive Image View");
}

} // namespace Kerberos
