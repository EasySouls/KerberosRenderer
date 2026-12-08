#include "RenderPacket.hpp"

namespace Kerberos {

void RenderPacket::Reset()
{
    IsValid = false;
    Scene = nullptr;

    FrameSlot = 0;
    FrameNumber = 0;
    TemporalIndex = 1;
    RenderSize = { 1280.0f, 720.0f };
    OutputSize = { 1280.0f, 720.0f };
    View = glm::mat4{ 1.0f };
    Projection = glm::mat4{ 1.0f };
    CurrentProjection = glm::mat4{ 1.0f };
    PreviousView = glm::mat4{ 1.0f };
    PreviousProjection = glm::mat4{ 1.0f };
    CameraPosition = glm::vec3{ 0.0f };
    CameraUp = glm::vec3{ 0.0f, 1.0f, 0.0f };
    CameraRight = glm::vec3{ 1.0f, 0.0f, 0.0f };
    DeltaTime = 0.0f;
    Time = 0.0f;
    NearPlane = 0.0f;
    FarPlane = 0.0f;
    HasTemporalHistory = false;

    Sunlight = {};
    CascadeSplits = glm::vec4{ 0.0f };
    LightCount = 0;

    Lights.clear();
    LightSpaceMatrices.clear();
    PointShadowCasters.clear();
    AllObjects.clear();
    VisibleObjects.clear();
    DebugLines.clear();
    UniqueMaterials.clear();
    Particles.Requests.clear();
    Particles.Texture = nullptr;
    UI.Clear();

    GTAOEnabledThisFrame = false;
    ClusteredLightingActiveThisFrame = false;
    OmniShadowsActive = false;

    Settings = {};
    GTAO = {};
    Statistics = {};
}

}