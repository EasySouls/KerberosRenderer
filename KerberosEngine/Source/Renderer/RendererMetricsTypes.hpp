#pragma once

#include <cstdint>
#include <string>

namespace Kerberos {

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

struct DescriptorAllocatorStats
{
    std::string Name;
    bool UsesDescriptorBuffers = false;
    uint64_t CapacityBytes = 0;
    uint64_t UsedBytes = 0;
    uint64_t PeakBytes = 0;
};

struct PipelineStatistics
{
    bool IsValid = false;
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

}
