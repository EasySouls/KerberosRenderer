#include "Automation/EditorAutomation.hpp"

#include "Automation/BenchmarkController.hpp"
#include "Automation/Json.hpp"
#include "Automation/RemoteControlServer.hpp"
#include "EditorLayer.hpp"
#include "Project/Project.hpp"
#include "Renderer/Renderer.hpp"
#include "Scene/Camera/FirstPersonCamera.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "Scene/Components/ParticleComponents.hpp"
#include "Scene/Components/TerrainComponents.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

import Kerberos;

namespace Kerberos::Automation {

namespace {

Json Vector3ToJson(const glm::vec3& value)
{
    return Json::array({ value.x, value.y, value.z });
}

std::filesystem::path ResolveScenePath(const std::string& scene)
{
    const std::filesystem::path requested(scene);
    if (requested.is_absolute())
        return requested;

    if (Project::GetActive() != nullptr)
    {
        const std::filesystem::path assetPath = Project::GetAssetDirectory() / requested;
        if (std::filesystem::exists(assetPath))
            return assetPath;

        const std::filesystem::path projectPath = Project::GetProjectDirectory() / requested;
        if (std::filesystem::exists(projectPath))
            return projectPath;
    }

    return requested;
}

Json BoundsToJson(const AABB& bounds)
{
    return Json{
        { "min", Vector3ToJson(bounds.Min) },
        { "max", Vector3ToJson(bounds.Max) },
        { "center", Vector3ToJson(bounds.GetCenter()) },
        { "size", Vector3ToJson(bounds.GetSize()) },
    };
}

std::string RequireString(const Json& args, const std::string_view key)
{
    if (!args.is_object() || !args.contains(std::string(key)) || !args[std::string(key)].is_string())
        throw std::runtime_error(std::format("Missing string argument '{}'", key));
    return args[std::string(key)].get<std::string>();
}

}

std::string EditorAutomation::ModeName() const
{
    switch (m_Owner.m_SceneState)
    {
    case EditorLayer::SceneState::Edit: return "edit";
    case EditorLayer::SceneState::Play: return "play";
    case EditorLayer::SceneState::Simulate: return "simulate";
    }
    return "edit";
}

Json EditorAutomation::BuildSceneInfo() const
{
    if (m_Owner.m_ActiveScene == nullptr)
        throw std::runtime_error("No active scene");

    const auto& registry = m_Owner.m_ActiveScene->GetRegistry();
    Json result{
        { "path", m_Owner.m_ActiveScenePath.generic_string() },
        { "file", m_Owner.m_ActiveScenePath.filename().generic_string() },
        { "mode", ModeName() },
        { "paused", m_Owner.m_IsEditorPaused },
        { "entity_count", registry.view<TagComponent>().size() },
        { "static_mesh_count", registry.view<StaticMeshComponent>().size() },
        { "skinned_mesh_count", registry.view<SkinnedMeshComponent>().size() },
        { "camera_count", registry.view<CameraComponent>().size() },
        { "directional_light_count", registry.view<DirectionalLightComponent>().size() },
        { "point_light_count", registry.view<PointLightComponent>().size() },
        { "spot_light_count", registry.view<SpotLightComponent>().size() },
        { "grass_field_count", registry.view<GrassFieldComponent>().size() },
        { "particle_emitter_count", registry.view<ParticleEmitterComponent>().size() },
        { "has_primary_camera", static_cast<bool>(m_Owner.m_ActiveScene->GetPrimaryCameraEntity()) },
        { "viewport_size", Json::array({ m_Owner.m_ViewportSize.x, m_Owner.m_ViewportSize.y }) },
        { "render_size_override", m_Owner.m_RenderSizeOverride
            ? Json::array({ m_Owner.m_RenderSizeOverride->x, m_Owner.m_RenderSizeOverride->y })
            : Json(nullptr) },
    };

    const glm::vec2 outputSize = Renderer::GetOutputImageSize();
    const glm::vec2 renderSize = Renderer::GetRenderImageSize();
    result["output_size"] = Json::array({ outputSize.x, outputSize.y });
    result["render_size"] = Json::array({ renderSize.x, renderSize.y });
    return result;
}

Json EditorAutomation::CameraToJson() const
{
    if (m_Owner.m_EditorCamera == nullptr)
        throw std::runtime_error("Editor camera is not initialized");

    return Json{
        { "position", Vector3ToJson(m_Owner.m_EditorCamera->GetPosition()) },
        { "yaw", m_Owner.m_EditorCamera->GetYaw() },
        { "pitch", m_Owner.m_EditorCamera->GetPitch() },
        { "fov", m_Owner.m_EditorCamera->GetFov() },
        { "near", m_Owner.m_EditorCamera->GetNearClip() },
        { "far", m_Owner.m_EditorCamera->GetFarClip() },
    };
}

void EditorAutomation::RequireEditCamera() const
{
    if (m_Owner.m_EditorCamera == nullptr)
        throw std::runtime_error("Editor camera is not initialized");
    if (m_Owner.m_SceneState == EditorLayer::SceneState::Play)
        throw std::runtime_error("Camera automation is only supported in Edit or Simulate mode");
}

void EditorAutomation::ApplySceneMode(const std::string& mode) const
{
    if (mode != "edit" && mode != "simulate" && mode != "play")
        throw std::runtime_error("Mode must be edit, simulate or play");

    if (mode == "edit")
    {
        if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
            m_Owner.OnSceneStop();
        return;
    }

    if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
        m_Owner.OnSceneStop();

    if (mode == "simulate")
    {
        m_Owner.OnSceneSimulate();
        return;
    }

    if (!m_Owner.m_ActiveScene->GetPrimaryCameraEntity())
        throw std::runtime_error("Cannot enter Play mode: the scene has no primary camera");
    m_Owner.m_CameraEntity = m_Owner.m_ActiveScene->GetPrimaryCameraEntity();
    m_Owner.OnScenePlay();
}

EditorAutomation::EditorAutomation(EditorLayer& owner, BenchmarkController& benchmark)
    : m_Owner(owner)
    , m_Benchmark(benchmark)
{
}

void EditorAutomation::RegisterCommands(RemoteControlServer& server) const
{
    server.RegisterCommand("scene.list", "Lists .kerberos scenes under the active project's asset directory.",
                           [](const Json&)
                           {
                               Json scenes = Json::array();
                               if (Project::GetActive() != nullptr)
                               {
                                   const std::filesystem::path assetDirectory = Project::GetAssetDirectory();
                                   std::error_code errorCode;
                                   for (const auto& entry : std::filesystem::recursive_directory_iterator(
                                            assetDirectory, std::filesystem::directory_options::skip_permission_denied,
                                            errorCode))
                                   {
                                       if (errorCode)
                                           break;
                                       if (!entry.is_regular_file() || entry.path().extension() != ".kerberos")
                                           continue;
                                       scenes.push_back(Json{
                                           { "name", entry.path().stem().generic_string() },
                                           { "path", entry.path().lexically_relative(assetDirectory).generic_string() },
                                       });
                                   }
                               }
                               std::sort(scenes.begin(), scenes.end(), [](const Json& left, const Json& right)
                               {
                                   return left.value("path", std::string{}) < right.value("path", std::string{});
                               });
                               return Json{ { "ok", true }, { "result", scenes } };
                           });

    server.RegisterCommand("scene.open", "Opens a scene by path (relative to the project asset directory).",
                           [this](const Json& args)
                           {
                               const std::string scene = RequireString(args, "path");
                               const std::filesystem::path scenePath = ResolveScenePath(scene);
                               if (!std::filesystem::exists(scenePath))
                                   throw std::runtime_error(std::format("Scene '{}' does not exist", scenePath.string()));

                               m_Owner.OpenScene(scenePath);
                               std::error_code errorCode;
                               if (m_Owner.m_ActiveScenePath.empty() ||
                                   !std::filesystem::equivalent(m_Owner.m_ActiveScenePath, scenePath, errorCode))
                                   throw std::runtime_error(std::format("Failed to open scene '{}'", scenePath.string()));

                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("scene.info", "Returns information about the active scene.",
                           [this](const Json&)
                           {
                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("scene.bounds", "Returns the world-space bounds of the active scene's meshes.",
                           [this](const Json&)
                           {
                               AABB bounds;
                               if (!m_Owner.ComputeSceneBounds(bounds))
                                   throw std::runtime_error("The active scene has no mesh bounds");
                               return Json{ { "ok", true }, { "result", BoundsToJson(bounds) } };
                           });

    server.RegisterCommand("scene.mode", "Switches between edit, simulate and play modes.",
                           [this](const Json& args)
                           {
                               const std::string mode = RequireString(args, "mode");
                               ApplySceneMode(mode);
                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("scene.pause", "Pauses or resumes the active scene with the editor pause (separate from gameplay pause).",
                           [this](const Json& args)
                           {
                               if (!args.is_object() || !args.contains("paused") || !args["paused"].is_boolean())
                                   throw std::runtime_error("Missing boolean argument 'paused'");
                               m_Owner.m_IsEditorPaused = args["paused"].get<bool>();
                               if (m_Owner.m_ActiveScene != nullptr)
                                   m_Owner.m_ActiveScene->SetEditorPaused(m_Owner.m_IsEditorPaused);
                               return Json{ { "ok", true }, { "result", Json{ { "paused", m_Owner.m_IsEditorPaused } } } };
                           });

    server.RegisterCommand("scene.stop", "Returns to Edit mode and discards the runtime scene copy.",
                           [this](const Json&)
                           {
                               if (m_Owner.m_SceneState != EditorLayer::SceneState::Edit)
                                   m_Owner.OnSceneStop();
                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("camera.get", "Returns the editor camera pose.",
                           [this](const Json&)
                           {
                               return Json{ { "ok", true }, { "result", CameraToJson() } };
                           });

    server.RegisterCommand("camera.set", "Sets the editor camera position, yaw/pitch and field of view.",
                           [this](const Json& args)
                           {
                               RequireEditCamera();
                               const Json& camera = args.contains("camera") ? args["camera"] : args;
                               if (!camera.is_object())
                                   throw std::runtime_error("camera.set arguments must be an object");

                               glm::vec3 position = m_Owner.m_EditorCamera->GetPosition();
                               if (camera.contains("position"))
                               {
                                   if (!camera["position"].is_array() || camera["position"].size() != 3)
                                       throw std::runtime_error("'position' must be an array of three numbers");
                                   position = glm::vec3(camera["position"][0].get<float>(),
                                                        camera["position"][1].get<float>(),
                                                        camera["position"][2].get<float>());
                               }

                               const float pitch = camera.value("pitch", m_Owner.m_EditorCamera->GetPitch());
                               const float yaw = camera.value("yaw", m_Owner.m_EditorCamera->GetYaw());
                               m_Owner.m_EditorCamera->SetPosition(position);
                               m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));

                               if (camera.contains("fov"))
                                   m_Owner.m_EditorCamera->SetFov(camera["fov"].get<float>());

                               return Json{ { "ok", true }, { "result", CameraToJson() } };
                           });

    server.RegisterCommand("camera.look_at", "Places the editor camera at a position looking at a target.",
                           [this](const Json& args)
                           {
                               RequireEditCamera();
                               if (!args.contains("position") || !args["position"].is_array() || args["position"].size() != 3)
                                   throw std::runtime_error("'position' must be an array of three numbers");
                               if (!args.contains("target") || !args["target"].is_array() || args["target"].size() != 3)
                                   throw std::runtime_error("'target' must be an array of three numbers");

                               const glm::vec3 position(args["position"][0].get<float>(),
                                                        args["position"][1].get<float>(),
                                                        args["position"][2].get<float>());
                               const glm::vec3 target(args["target"][0].get<float>(),
                                                      args["target"][1].get<float>(),
                                                      args["target"][2].get<float>());
                               glm::vec3 direction = target - position;
                               if (glm::length(direction) < 1.0e-5f)
                                   throw std::runtime_error("position and target must differ");
                               direction = glm::normalize(direction);

                               const float pitch = glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
                               const float yaw = glm::degrees(std::atan2(direction.z, direction.x));
                               m_Owner.m_EditorCamera->SetPosition(position);
                               m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));
                               if (args.contains("fov"))
                                   m_Owner.m_EditorCamera->SetFov(args["fov"].get<float>());

                               return Json{ { "ok", true }, { "result", CameraToJson() } };
                           });

    server.RegisterCommand("camera.frame", "Frames the active scene bounds with the editor camera.",
                           [this](const Json& args)
                           {
                               RequireEditCamera();
                               AABB bounds;
                               if (!m_Owner.ComputeSceneBounds(bounds))
                                   throw std::runtime_error("The active scene has no mesh bounds");

                               const float padding = args.value("padding", 1.2f);
                               const float fov = m_Owner.m_EditorCamera->GetFov();
                               const float radius = std::max(glm::length(bounds.GetSize()) * 0.5f, 0.5f);
                               const float halfFov = glm::radians(fov) * 0.5f;
                               const float distance = radius / std::max(std::sin(halfFov), 0.1f) * padding;

                               glm::vec3 forward = m_Owner.m_EditorCamera->GetForward();
                               if (args.contains("direction") && args["direction"].is_array() &&
                                   args["direction"].size() == 3)
                               {
                                   forward = glm::normalize(glm::vec3(args["direction"][0].get<float>(),
                                                                       args["direction"][1].get<float>(),
                                                                       args["direction"][2].get<float>()));
                                   const float pitch = glm::degrees(std::asin(std::clamp(forward.y, -1.0f, 1.0f)));
                                   const float yaw = glm::degrees(std::atan2(forward.z, forward.x));
                                   m_Owner.m_EditorCamera->SetRotation(glm::vec3(pitch, yaw, 0.0f));
                               }

                               const glm::vec3 center = bounds.GetCenter();
                               m_Owner.m_EditorCamera->SetPosition(center - forward * distance);
                               return Json{ { "ok", true }, { "result", CameraToJson() } };
                           });

    server.RegisterCommand("viewport.set", "Pins the scene render resolution independently of the window size.",
                           [this](const Json& args)
                           {
                               if (!args.contains("resolution") || !args["resolution"].is_array() ||
                                   args["resolution"].size() != 2)
                                   throw std::runtime_error("'resolution' must be an array of two integers");

                               const int width = args["resolution"][0].get<int>();
                               const int height = args["resolution"][1].get<int>();
                               if (width < 64 || height < 64 || width > 16384 || height > 16384)
                                   throw std::runtime_error("Resolution must be between 64x64 and 16384x16384");

                               m_Owner.m_RenderSizeOverride = glm::ivec2(width, height);
                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("viewport.reset", "Restores the render resolution to the ImGui viewport size.",
                           [this](const Json&)
                           {
                               m_Owner.m_RenderSizeOverride.reset();
                               return Json{ { "ok", true }, { "result", BuildSceneInfo() } };
                           });

    server.RegisterCommand("benchmark.start", "Starts a CPU/GPU benchmark with warmup and sampling.",
                           [this](const Json& args)
                           {
                               m_Benchmark.Start(args);
                               return m_Benchmark.GetStatus();
                           });

    server.RegisterCommand("benchmark.status", "Returns the current benchmark state and progress.",
                           [this](const Json&)
                           {
                               return m_Benchmark.GetStatus();
                           });

    server.RegisterCommand("benchmark.result", "Returns the last completed benchmark result.",
                           [this](const Json&)
                           {
                               return m_Benchmark.GetResult();
                           });

    server.RegisterCommand("benchmark.cancel", "Cancels the running benchmark and restores settings.",
                           [this](const Json& args)
                           {
                               const std::string reason = args.value("reason", std::string("cancelled"));
                               m_Benchmark.Cancel(reason);
                               return m_Benchmark.GetStatus();
                           });
}

}
