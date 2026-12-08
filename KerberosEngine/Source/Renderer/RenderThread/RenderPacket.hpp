#pragma once

#include "Renderer/Renderer.hpp"
#include "Renderer/Lights.hpp"
#include "Renderer/Vertex.hpp"
#include "Renderer/RendererMetricsTypes.hpp"
#include "Renderer/ParticleSystem.hpp"
#include "RenderSettingsSnapshot.hpp"
#include "UI/UITypes.hpp"

#include <glm/glm.hpp>

#include <set>
#include <vector>

namespace Kerberos {

/// One point light selected for a slot in the fixed point-shadow cube array.
struct PointShadowCaster
{
    glm::vec3 Position{ 0.0f };
    float Near = 0.05f;
    float Far = 0.0f;
    uint32_t Slot = 0;
    uint32_t EntityID = 0;
};

/// Immutable value description of one scene frame.
///
/// `Renderer::BuildRenderPacket` fills this on the main thread from the scene,
/// the camera, and a `RenderSettingsSnapshot`. `Renderer::RecordRenderPacket`
/// and every pass helper it calls consume only this packet plus renderer-owned
/// resources (pipelines, images, descriptor sets, frame UBOs). Nothing on the
/// recording path may walk the ECS or read `s_Data`'s settings globals.
struct RenderPacket
{
    bool IsValid = false;

    /// Temporary escape hatch for the ray-tracing acceleration-structure build,
    /// which still walks the scene at record time. New code must use the fields
    /// below instead.
    Ref<Scene> Scene = nullptr;

    uint32_t FrameSlot = 0;
    uint32_t FrameNumber = 0;
    uint32_t TemporalIndex = 1;
    glm::vec2 RenderSize{ 1280.0f, 720.0f };
    glm::vec2 OutputSize{ 1280.0f, 720.0f };

    glm::mat4 View{ 1.0f };
    /// Unjittered camera projection. Motion vectors and the game UI use this.
    glm::mat4 Projection{ 1.0f };
    /// Camera projection with the upscaler's sub-pixel jitter applied.
    glm::mat4 CurrentProjection{ 1.0f };
    glm::mat4 PreviousView{ 1.0f };
    glm::mat4 PreviousProjection{ 1.0f };
    glm::vec3 CameraPosition{ 0.0f };
    glm::vec3 CameraUp{ 0.0f, 1.0f, 0.0f };
    glm::vec3 CameraRight{ 1.0f, 0.0f, 0.0f };
    float DeltaTime = 0.0f;
    float Time = 0.0f;
    float NearPlane = 0.0f;
    float FarPlane = 0.0f;
    bool HasTemporalHistory = false;

    DirectionalLight Sunlight{};
    std::vector<GPULight> Lights;
    std::vector<PointShadowCaster> PointShadowCasters;
    std::vector<glm::mat4> LightSpaceMatrices;
    glm::vec4 CascadeSplits{ 0.0f };
    uint32_t LightCount = 0;

    RenderObjectContainer AllObjects;
    RenderObjectContainer VisibleObjects;
    std::vector<LineVertex> DebugLines;
    std::set<Ref<Material>> UniqueMaterials;
    ParticleUpdateSnapshot Particles;

    RenderStatistics Statistics{};

    /// Mutually exclusive AO sources, resolved once while building the packet.
    bool GTAOEnabledThisFrame = false;
    bool ClusteredLightingActiveThisFrame = false;
    bool OmniShadowsActive = false;

    GTAOConstants GTAO{};

    RenderSettingsSnapshot Settings;

    UIDrawData UI;

    void Reset();
};

}
