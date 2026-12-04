#include "Automation/EditorAutomation.hpp"

#include "Application.hpp"
#include "Automation/BenchmarkController.hpp"
#include "Automation/Json.hpp"
#include "Automation/RemoteControlServer.hpp"
#include "Assets/EditorAssetManager.hpp"
#include "EditorLayer.hpp"
#include "Project/Project.hpp"
#include "Renderer/Renderer.hpp"
#include "Scene/Camera/FirstPersonCamera.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/AIComponents.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "Scene/Components/ParticleComponents.hpp"
#include "Scene/Components/TerrainComponents.hpp"
#include "Scene/Components/UIComponents.hpp"
#include "VulkanContext.hpp"

#include <algorithm>
#include <cctype>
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

std::filesystem::path ResolveAssetPath(const std::string& asset)
{
    const std::filesystem::path requested(asset);
    if (requested.is_absolute())
        return requested;

    if (Project::GetActive() != nullptr)
        return Project::GetAssetDirectory() / requested;

    return requested;
}

std::string ToLower(std::string value)
{
    std::ranges::transform(value, value.begin(), [](const unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

Json TransformToJson(const TransformComponent& transform)
{
    return Json{
        { "translation", Vector3ToJson(transform.Translation) },
        { "rotation", Vector3ToJson(transform.Rotation) },
        { "scale", Vector3ToJson(transform.Scale) },
    };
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

Scene& EditorAutomation::RequireActiveScene() const
{
    if (m_Owner.m_ActiveScene == nullptr)
        throw std::runtime_error("No active scene");
    return *m_Owner.m_ActiveScene;
}

Entity EditorAutomation::FindEntity(const Json& args) const
{
    Scene& scene = RequireActiveScene();

    if (args.contains("uuid"))
    {
        uint64_t value = 0;
        if (args["uuid"].is_string())
            value = std::stoull(args["uuid"].get<std::string>());
        else if (args["uuid"].is_number_unsigned() || args["uuid"].is_number_integer())
            value = args["uuid"].get<uint64_t>();
        else
            throw std::runtime_error("'uuid' must be a string or an unsigned integer");

        Entity entity = scene.TryGetEntityByUUID(UUID(value));
        if (!entity)
            throw std::runtime_error(std::format("No entity with UUID {}", value));
        return entity;
    }

    if (args.contains("name") && args["name"].is_string())
    {
        Entity entity = scene.FindEntityByName(args["name"].get<std::string>());
        if (!entity)
            throw std::runtime_error(std::format("No entity named '{}'", args["name"].get<std::string>()));
        return entity;
    }

    throw std::runtime_error("Provide 'name' or 'uuid'");
}

namespace {

Json EntityToJson(const Entity& entity)
{
    Json result{
        { "uuid", std::format("{}", static_cast<uint64_t>(entity.GetUUID())) },
        { "name", std::string(entity.GetName()) },
    };

    if (entity.HasComponent<TransformComponent>())
        result["transform"] = TransformToJson(entity.GetComponent<TransformComponent>());

    if (entity.HasComponent<HierarchyComponent>())
    {
        const auto& hierarchy = entity.GetComponent<HierarchyComponent>();
        result["parent"] = hierarchy.Parent.IsValid() ? std::format("{}", hierarchy.Parent) : std::string{};
        result["child_count"] = hierarchy.Children.size();
    }

    Json components = Json::array();
    const auto add = [&components](const bool present, const char* name)
    {
        if (present)
            components.push_back(name);
    };
    add(entity.HasComponent<StaticMeshComponent>(), "StaticMesh");
    add(entity.HasComponent<SkinnedMeshComponent>(), "SkinnedMesh");
    add(entity.HasComponent<CameraComponent>(), "Camera");
    add(entity.HasComponent<DirectionalLightComponent>(), "DirectionalLight");
    add(entity.HasComponent<PointLightComponent>(), "PointLight");
    add(entity.HasComponent<GrassFieldComponent>(), "GrassField");
    add(entity.HasComponent<GrassInteractorComponent>(), "GrassInteractor");
    add(entity.HasComponent<ParticleEmitterComponent>(), "ParticleEmitter");
    add(entity.HasComponent<AIStateMachineComponent>(), "AIStateMachine");
    add(entity.HasComponent<AIBlackboardComponent>(), "AIBlackboard");
    add(entity.HasComponent<AIControllerComponent>(), "AIController");
    add(entity.HasComponent<AIPerceptionComponent>(), "AIPerception");
    add(entity.HasComponent<AnimatorComponent>(), "Animator");
    add(entity.HasComponent<UICanvasComponent>(), "UICanvas");
    add(entity.HasComponent<UIElementComponent>(), "UIElement");
    result["components"] = std::move(components);

    return result;
}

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

    server.RegisterCommand("scene.entities", "Lists entities with their UUID, name, transform and component tags.",
                           [this](const Json& args)
                           {
                               Scene& scene = RequireActiveScene();
                               const std::string filter = ToLower(args.value("filter", std::string{}));
                               Json entities = Json::array();

                               for (const entt::entity handle : scene.GetRegistry().view<TagComponent>())
                               {
                                   Entity entity(handle, &scene);
                                   const std::string name(entity.GetName());
                                   if (!filter.empty() && ToLower(name).find(filter) == std::string::npos)
                                       continue;
                                   entities.push_back(EntityToJson(entity));
                               }

                               std::sort(entities.begin(), entities.end(), [](const Json& left, const Json& right)
                               {
                                   return left.value("name", std::string{}) < right.value("name", std::string{});
                               });
                               return Json{ { "ok", true }, { "result", entities } };
                           });

    server.RegisterCommand("entity.select", "Selects an entity by name or UUID and shows it in the inspector.",
                           [this](const Json& args)
                           {
                               const Entity entity = FindEntity(args);
                               m_Owner.m_HierarchyPanel.SetSelectedEntity(entity);
                               return Json{ { "ok", true }, { "result", EntityToJson(entity) } };
                           });

    server.RegisterCommand("entity.transform",
                           "Sets an entity's local translation/rotation/scale and recalculates its transforms.",
                           [this](const Json& args)
                           {
                               const Entity entity = FindEntity(args);
                               if (!entity.HasComponent<TransformComponent>())
                                   throw std::runtime_error("The entity has no TransformComponent");

                               TransformComponent& transform = entity.GetComponent<TransformComponent>();
                               if (args.contains("translation"))
                               {
                                   const Json& value = args["translation"];
                                   if (!value.is_array() || value.size() != 3)
                                       throw std::runtime_error("'translation' must be an array of three numbers");
                                   transform.Translation = glm::vec3(value[0].get<float>(),
                                                                     value[1].get<float>(),
                                                                     value[2].get<float>());
                               }
                               if (args.contains("rotation"))
                               {
                                   const Json& value = args["rotation"];
                                   if (!value.is_array() || value.size() != 3)
                                       throw std::runtime_error("'rotation' must be an array of three numbers");
                                   transform.Rotation = glm::vec3(value[0].get<float>(),
                                                                  value[1].get<float>(),
                                                                  value[2].get<float>());
                               }
                               if (args.contains("scale"))
                               {
                                   const Json& value = args["scale"];
                                   if (!value.is_array() || value.size() != 3)
                                       throw std::runtime_error("'scale' must be an array of three numbers");
                                   transform.Scale = glm::vec3(value[0].get<float>(),
                                                               value[1].get<float>(),
                                                               value[2].get<float>());
                               }

                               Scene& scene = RequireActiveScene();
                               scene.MarkTransformDirty(entity);
                               scene.CalculateEntityTransform(entity);
                               return Json{ { "ok", true }, { "result", EntityToJson(entity) } };
                           });

    server.RegisterCommand("ui.panel", "Shows or hides an editor panel ('Debug' or 'Console').",
                           [this](const Json& args)
                           {
                               const std::string name = RequireString(args, "name");
                               const bool visible = args.value("visible", true);
                               if (name == "Debug")
                                   m_Owner.m_ShowDebugWindow = visible;
                               else if (name == "Console")
                                   m_Owner.m_ShowConsolePanel = visible;
                               else
                                   throw std::runtime_error("Panel must be 'Debug' or 'Console'");
                               return Json{ { "ok", true }, { "result", Json{ { "name", name }, { "visible", visible } } } };
                           });

    server.RegisterCommand("ui.layout", "Rebuilds the dock layout ('default' or 'screenshot').",
                           [this](const Json& args)
                           {
                               const std::string preset = RequireString(args, "preset");
                               if (preset == "default")
                                   m_Owner.m_PendingDockLayout = EditorLayer::DockLayoutPreset::Default;
                               else if (preset == "screenshot")
                                   m_Owner.m_PendingDockLayout = EditorLayer::DockLayoutPreset::Screenshot;
                               else
                                   throw std::runtime_error("Layout preset must be 'default' or 'screenshot'");
                               return Json{ { "ok", true }, { "result", Json{ { "preset", preset } } } };
                           });

    server.RegisterCommand("ui.window_rect", "Places and sizes a floating editor window by title.",
                           [this](const Json& args)
                           {
                               EditorLayer::PendingWindowRect rect;
                               rect.Title = RequireString(args, "title");
                               rect.Position = glm::vec2(args.value("x", 0.0f), args.value("y", 0.0f));
                               rect.Size = glm::vec2(args.value("width", 0.0f), args.value("height", 0.0f));
                               if (rect.Size.x <= 0.0f || rect.Size.y <= 0.0f)
                                   throw std::runtime_error("'width' and 'height' must be positive");
                               m_Owner.m_PendingWindowRects.push_back(rect);
                               return Json{ { "ok", true }, { "result", Json{ { "title", rect.Title } } } };
                           });

    server.RegisterCommand("ui.open_material_editor", "Opens the material editor for a .kbrmat source asset.",
                           [this](const Json& args)
                           {
                               const std::string path = RequireString(args, "path");
                               const std::filesystem::path resolved = ResolveAssetPath(path);
                               m_Owner.m_AssetsPanel->OpenMaterialEditor(resolved);
                               return Json{ { "ok", true }, { "result", Json{ { "path", resolved.generic_string() } } } };
                           });

    server.RegisterCommand("ui.material_editor_rect",
                           "Opens the material editor for a .kbrmat source and places its window.",
                           [this](const Json& args)
                           {
                               const std::string path = RequireString(args, "path");
                               const std::filesystem::path resolved = ResolveAssetPath(path);
                               m_Owner.m_AssetsPanel->OpenMaterialEditor(resolved);

                               const glm::vec2 position(args.value("x", 0.0f), args.value("y", 0.0f));
                               const glm::vec2 size(args.value("width", 640.0f), args.value("height", 900.0f));
                               if (!m_Owner.m_AssetsPanel->SetMaterialEditorWindowRect(resolved, position, size))
                                   throw std::runtime_error("Could not place the material editor");
                               return Json{ { "ok", true }, { "result", Json{
                                   { "path", resolved.generic_string() },
                                   { "position", Json::array({ position.x, position.y }) },
                                   { "size", Json::array({ size.x, size.y }) } } } };
                           });

    server.RegisterCommand("ui.close_material_editors", "Closes every floating material editor.",
                           [this](const Json&)
                           {
                               m_Owner.m_AssetsPanel->CloseMaterialEditors();
                               return Json{ { "ok", true }, { "result", Json{ { "closed", true } } } };
                           });

    server.RegisterCommand("ui.material_editor_alpha",
                           "Sets the material editor working copy's alpha mode for a screenshot.",
                           [this](const Json& args)
                           {
                               const std::string path = RequireString(args, "path");
                               const std::string mode = args.value("mode", std::string("mask"));
                               AlphaMode alphaMode = AlphaMode::Mask;
                               if (mode == "opaque")
                                   alphaMode = AlphaMode::Opaque;
                               else if (mode == "mask")
                                   alphaMode = AlphaMode::Mask;
                               else if (mode == "blend")
                                   alphaMode = AlphaMode::Blend;
                               else
                                   throw std::runtime_error("Alpha mode must be opaque, mask or blend");

                               const float cutoff = args.value("cutoff", 0.5f);
                               const std::filesystem::path resolved = ResolveAssetPath(path);
                               if (!m_Owner.m_AssetsPanel->SetMaterialEditorAlphaMode(resolved, alphaMode, cutoff))
                                   throw std::runtime_error("The material editor is not open for that material");
                               return Json{ { "ok", true }, { "result", Json{ { "mode", mode }, { "cutoff", cutoff } } } };
                           });

    server.RegisterCommand("ui.open_ai_editor", "Opens the AI state-tree editor, optionally on a .kbrai asset.",
                           [this](const Json& args)
                           {
                               m_Owner.m_AIEditorPanel.SetOpen(true);
                               Json result{ { "open", true } };
                               if (args.contains("path") && args["path"].is_string())
                               {
                                   const std::filesystem::path resolved = ResolveAssetPath(args["path"].get<std::string>());
                                   const Ref<EditorAssetManager> assetManager =
                                       Project::GetActive()->GetEditorAssetManager();
                                   if (!assetManager)
                                       throw std::runtime_error("No editor asset manager");
                                   const AssetHandle handle = assetManager->ImportAsset(resolved);
                                   if (!handle.IsValid() || !m_Owner.m_AIEditorPanel.OpenAsset(handle))
                                       throw std::runtime_error("Could not open the AI state tree");
                                   result["path"] = resolved.generic_string();
                                   result["asset"] = std::format("{}", static_cast<uint64_t>(handle));
                               }
                               return Json{ { "ok", true }, { "result", result } };
                           });

    server.RegisterCommand("ui.asset_browser", "Sets the directory shown by the asset browser.",
                           [this](const Json& args)
                           {
                               const std::string path = RequireString(args, "path");
                               const std::filesystem::path resolved = ResolveAssetPath(path);
                               m_Owner.m_AssetsPanel->SetCurrentDir(resolved);
                               m_Owner.m_AssetsPanel->RequestRefresh();
                               return Json{ { "ok", true }, { "result", Json{ { "path", resolved.generic_string() } } } };
                           });

    server.RegisterCommand("window.set_size", "Resizes the editor window (client area).",
                           [this](const Json& args)
                           {
                               const int width = args.value("width", 0);
                               const int height = args.value("height", 0);
                               if (width < 320 || height < 240)
                                   throw std::runtime_error("Window size must be at least 320x240");
                               Application::Get().SetWindowSize(width, height);
                               const vk::Extent2D extent = VulkanContext::Get().GetSwapchainExtent();
                               return Json{ { "ok", true }, { "result", Json{
                                   { "requested", Json::array({ width, height }) },
                                   { "swapchain_extent", Json::array({ extent.width, extent.height }) } } } };
                           });

    server.RegisterCommand("window.set_capture_size",
                           "Makes the window borderless at the top-left corner and resizes its client area.",
                           [this](const Json& args)
                           {
                               const int width = args.value("width", 0);
                               const int height = args.value("height", 0);
                               if (width < 320 || height < 240)
                                   throw std::runtime_error("Window size must be at least 320x240");
                               Application::Get().SetCaptureWindowSize(width, height);
                               const vk::Extent2D extent = VulkanContext::Get().GetSwapchainExtent();
                               return Json{ { "ok", true }, { "result", Json{
                                   { "requested", Json::array({ width, height }) },
                                   { "swapchain_extent", Json::array({ extent.width, extent.height }) } } } };
                           });

    server.RegisterCommand("screenshot.capture",
                           "Captures the viewport (render image) or the whole window (with the editor UI) to a PNG.",
                           [this](const Json& args)
                           {
                               const std::string path = RequireString(args, "path");
                               const std::string source = args.value("source", std::string("viewport"));
                               const std::filesystem::path resolved = std::filesystem::absolute(path);

                               if (source == "window")
                               {
                                   VulkanContext::Get().RequestWindowCapture(resolved);
                                   return Json{ { "ok", true }, { "result", Json{
                                       { "queued", true },
                                       { "source", source },
                                       { "path", resolved.generic_string() } } } };
                               }
                               if (source != "viewport")
                                   throw std::runtime_error("'source' must be 'viewport' or 'window'");

                               std::string error;
                               if (!Renderer::CaptureOutputImage(resolved, error))
                                   throw std::runtime_error(error);

                               const glm::vec2 outputSize = Renderer::GetOutputImageSize();
                               return Json{ { "ok", true }, { "result", Json{
                                   { "queued", false },
                                   { "source", source },
                                   { "path", resolved.generic_string() },
                                   { "width", outputSize.x },
                                   { "height", outputSize.y } } } };
                           });

    server.RegisterCommand("screenshot.status", "Returns the state of the last window capture.",
                           [this](const Json&)
                           {
                               const auto status = VulkanContext::Get().GetWindowCaptureStatus();
                               const glm::vec2 viewportSize = Renderer::GetOutputImageSize();
                               return Json{ { "ok", true }, { "result", Json{
                                   { "pending", status.Pending },
                                   { "path", status.Path },
                                   { "error", status.Error },
                                   { "width", status.Width },
                                   { "height", status.Height },
                                   { "serial", status.Serial },
                                   { "viewport_size", Json::array({ viewportSize.x, viewportSize.y }) } } } };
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
