#include "EditorLayer.hpp"

#include "VulkanContext.hpp"
#include "IO.hpp"
#include "Renderer/Renderer.hpp"
#include "Application.hpp"
#include "AssetConstants.hpp"
#include "Assets/AssetManager.hpp"
#include "Assets/Prefab.hpp"
#include "Assets/EditorAssetManager.hpp"
#include "Profiling/Profilers.hpp"
#include "Profiling/FrameMetrics.hpp"
#include "Input/InputSystem.hpp"
#include "Utils/SystemOperations.hpp"
#include "Scene/Camera/FirstPersonCamera.hpp"
#include "Scene/Components/PhysicsComponents.hpp"
#include "Scene/Components/AnimationComponents.hpp"
#include "Serialization/SceneSerializer.hpp"
#include "Serialization/PrefabSerializer.hpp"
#include "Input/KeyCodes.hpp"
#include "Renderer/Upscaling/UpscalerTypes.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Undo/InstantiatePrefabCommand.hpp"
#include "Undo/RevertPrefabCommand.hpp"
#include "Undo/SetComponentValueCommand.hpp"
#include "Widgets/EditorIcons.hpp"
#include "Automation/BenchmarkController.hpp"
#include "Automation/EditorAutomation.hpp"
#include "Automation/RemoteControlServer.hpp"

#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <ImGuizmo/src/ImGuizmo.h>

#include <cctype>
#include <limits>
#include <ranges>
#include <fstream>
#include <string_view>
#include <utility>

import Kerberos;

namespace Kerberos
{
	namespace
	{
		std::string ReplaceAll(std::string input, const std::string& from, const std::string& to)
		{
			size_t pos = 0;
			while ((pos = input.find(from, pos)) != std::string::npos)
			{
				input.replace(pos, from.size(), to);
				pos += to.size();
			}
			return input;
		}

		bool HasExtension(const std::filesystem::path& path, const std::string_view extension)
		{
			std::string found = path.extension().string();
			std::ranges::transform(found, found.begin(), [](const unsigned char value)
			{
				return static_cast<char>(std::tolower(value));
			});
			return found == extension;
		}

		/// Creates the user's C# scripting project (<name>.csproj + starter script)
		/// under <project>/Assets/Scripts. The generated project references the
		/// engine's KerberosScriptCoreLib through the KerberosEnginePath property
		/// and imports Kerberos.Generated.props, which the script engine rewrites
		/// on project open so IDEs can resolve the assembly as well.
		void WriteUserScriptProject(const std::filesystem::path& projectDirectory, const std::string& pascalName)
		{
			const std::filesystem::path scriptsDirectory = projectDirectory / "Assets" / "Scripts";
			std::error_code ec;
			std::filesystem::create_directories(scriptsDirectory, ec);

			constexpr std::string_view csprojTemplate = R"KBR(<Project Sdk="Microsoft.NET.Sdk">

  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <AssemblyName>PROJECT_NAME</AssemblyName>
    <RootNamespace>PROJECT_NAME</RootNamespace>
    <ImplicitUsings>enable</ImplicitUsings>
    <Nullable>enable</Nullable>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
  </PropertyGroup>

  <Import Project="$(MSBuildProjectDirectory)\Kerberos.Generated.props"
          Condition="Exists('$(MSBuildProjectDirectory)\Kerberos.Generated.props')" />

  <ItemGroup>
    <Reference Include="KerberosScriptCoreLib">
      <HintPath>$(KerberosEnginePath)/Resources/Scripts/KerberosScriptCoreLib.dll</HintPath>
      <Private>false</Private>
    </Reference>
  </ItemGroup>

</Project>
)KBR";

			constexpr std::string_view scriptTemplate = R"(using Kerberos.Scene;

namespace PROJECT_NAME
{
    public class PROJECT_NAMEScript : Entity
    {
        protected override void OnCreate()
        {
        }

        protected override void OnUpdate(float deltaTime)
        {
        }
    }
}
)";

			const std::string csproj = ReplaceAll(std::string(csprojTemplate), "PROJECT_NAME", pascalName);
			const std::string script = ReplaceAll(ReplaceAll(std::string(scriptTemplate), "PROJECT_NAMEScript", pascalName + "Script"),
				"PROJECT_NAME", pascalName);

			{
				std::ofstream file(scriptsDirectory / (pascalName + ".csproj"));
				file << csproj;
			}
			{
				std::ofstream file(scriptsDirectory / (pascalName + "Script.cs"));
				file << script;
			}
		}

		/// Writes the default .gitignore for a newly created project. Build
		/// output, machine-local script properties, and IDE state should not be
		/// committed. Project creation requires an empty folder, so this never
		/// overwrites an existing file.
		void WriteProjectGitignore(const std::filesystem::path& projectDirectory)
		{
			constexpr std::string_view gitignoreTemplate = R"(# Kerberos project
/Assets/Cache/
/Assets/Scripts/bin/
/Assets/Scripts/obj/
/Assets/Scripts/Kerberos.Generated.props
/Library/

# IDE and editor state
.vs/
.idea/
.vscode/
*.user

# Operating system files
Thumbs.db
.DS_Store
)";

			std::ofstream file(projectDirectory / ".gitignore");
			file << gitignoreTemplate;
		}

		/// Builds the editor's default dock layout. This runs when the saved
		/// layout does not contain the editor's panels (first launch, or an
		/// imgui.ini written by an older editor layout), so panel placement does
		/// not rely on ini contents.
		void BuildEditorDockLayout(const ImGuiID dockspaceId, const bool screenshotLayout)
		{
			const ImGuiViewport* viewport = ImGui::GetMainViewport();

			ImGui::DockBuilderRemoveNode(dockspaceId);
			ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
			ImGui::DockBuilderSetNodeSize(dockspaceId, viewport->WorkSize);

			/// The toolbar is a dedicated strip above the viewport. Its height is
			/// derived from the same 5% control size it draws for the transport
			/// buttons, plus the tab bar, so the buttons never get clipped.
			const float buttonSize = ImClamp(viewport->WorkSize.y * 0.05f, 24.0f, 72.0f);
			const float toolbarHeight = buttonSize + ImGui::GetFrameHeight() + 10.0f;
			const float toolbarRatio = toolbarHeight / viewport->WorkSize.y;

			/// The screenshot layout keeps the inspector on the right and gives
			/// the viewport more width, matching how figures are usually framed.
			const float leftRatio = screenshotLayout ? 0.21f : 0.26f;
			const float rightRatio = screenshotLayout ? 0.23f : 0.20f;
			const float bottomRatio = screenshotLayout ? 0.28f : 0.25f;

			ImGuiID center = dockspaceId;
			ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, leftRatio, nullptr, &center);
			ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, rightRatio, nullptr, &center);
			const ImGuiID toolbar = ImGui::DockBuilderSplitNode(center, ImGuiDir_Up, toolbarRatio, nullptr, &center);
			const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, bottomRatio, nullptr, &center);
			const ImGuiID leftBottom = screenshotLayout
				? 0
				: ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.30f, nullptr, &left);
			/// The screenshot layout keeps the inspector on the right with the
			/// console underneath it, and gives the asset browser the bottom
			/// strip of the viewport column. The interactive default keeps
			/// Assets and Console as tabs under the viewport.
			const ImGuiID rightBottom = screenshotLayout
				? ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.34f, nullptr, &right)
				: bottom;

			ImGui::DockBuilderDockWindow("Toolbar", toolbar);
			ImGui::DockBuilderDockWindow("Hierarchy", left);
			ImGui::DockBuilderDockWindow("Properties", screenshotLayout ? right : leftBottom);
			ImGui::DockBuilderDockWindow("Assets", bottom);
			ImGui::DockBuilderDockWindow("Console", rightBottom);
			ImGui::DockBuilderDockWindow("Debug", right);
			ImGui::DockBuilderDockWindow("Viewport", center);
			ImGui::DockBuilderFinish(dockspaceId);
		}

		void BuildDefaultDockLayout(const ImGuiID dockspaceId)
		{
			BuildEditorDockLayout(dockspaceId, false);
		}

		void BuildScreenshotDockLayout(const ImGuiID dockspaceId)
		{
			BuildEditorDockLayout(dockspaceId, true);
		}

		/// Returns true when every editor panel is docked under the given
		/// dockspace. Layouts saved by an older editor (for example the removed
		/// viewport-wide dockspace) fail this test and are rebuilt.
		bool HasEditorDockLayout(const ImGuiID dockspaceId)
		{
			static constexpr const char* panels[] = {
				"Toolbar", "Hierarchy", "Properties", "Assets", "Console", "Debug", "Viewport"
			};

			for (const char* panel : panels)
			{
				const ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(ImHashStr(panel));
				if (settings == nullptr || settings->DockId == 0)
					return false;

				const ImGuiDockNode* node = ImGui::DockBuilderGetNode(settings->DockId);
				if (node == nullptr)
					return false;

				while (node->ParentNode)
					node = node->ParentNode;
				if (node->ID != dockspaceId)
					return false;
			}

			return true;
		}
	}

	EditorLayer::EditorLayer()
			: Layer("EditorLayer")
	{
		m_HierarchyPanel.SetUndoRedoManager(&m_UndoRedo);

		m_HierarchyPanel.SetOnEntityDeleted([this](const Entity entity)
		{
			if (m_HoveredEntity == entity)
			{
                ResetHoveredEntity();
			} 
		});

		// Selecting an entity in the hierarchy takes over the inspector from any
		// asset import-options selection, which would otherwise keep precedence.
		m_HierarchyPanel.SetOnOpenAIStateTree([this](const AssetHandle handle)
		{
			if (!handle.IsValid())
				return;

			m_AIEditorPanel.SetOpen(true);
			m_AIEditorPanel.OpenAsset(handle);
		});

		m_HierarchyPanel.SetOnEntitySelected([this](const Entity entity)
		{
			if (entity && m_AssetsPanel)
				m_AssetsPanel->ClearSelection();
		});

		m_HierarchyPanel.SetOnSaveEntityAsPrefab([this](const Entity entity)
		{
			SaveEntityAsPrefab(entity);
		});

		m_HierarchyPanel.SetOnApplyEntityToPrefab([this](const Entity entity)
		{
			ApplyEntityToPrefab(entity);
		});

		m_HierarchyPanel.SetOnRevertPrefabInstance([this](const Entity entity)
		{
			RevertPrefabInstance(entity);
		});
	}

	EditorLayer::~EditorLayer()
	{
	}

	void EditorLayer::OnAttach()
	{
        KBR_TRACY_FUNCTION();

		Log::EditorInfo("EditorLayer attached!");

		constexpr bool isTesting = false;
		if (isTesting)
		{
			OpenProject("TestProject.kbrproj");
		}
		else
		{
			const ApplicationSpecification& specification = Application::Get().GetSpecification();
			const bool automationRequested = specification.AutomationPort != 0;

			std::filesystem::path startupProject = specification.StartupProjectPath;
			if (startupProject.empty())
			{
				const auto& [count, args] = specification.CommandLineArgs;
				if (count > 1 && args[1] != nullptr && args[1][0] != '-')
					startupProject = args[1];
			}

			if (!startupProject.empty())
			{
				if (std::filesystem::exists(startupProject))
				{
					OpenProject(startupProject);
				}
				else if (automationRequested)
				{
					Log::EditorError("Automation startup project does not exist: {0}", startupProject.string());
					Application::Get().Close();
				}
				else
				{
					NewProject();
				}
			}
			else if (automationRequested)
			{
				Log::EditorError("Automation mode requires an explicit --project <file.kbrproj> argument.");
				Application::Get().Close();
			}
			else
			{
				/// If there is no command line argument, the user is prompted to open a project
				if (!OpenProject())
				{
					Application::Get().Close();
				}
			}
		}

		if (Application::Get().GetSpecification().AutomationPort != 0 && m_ActiveScene == nullptr)
		{
			Log::EditorError("Automation mode could not open a scene; closing the editor.");
			Application::Get().Close();
		}

		m_BasicFont = AssetManager::GetDefaultFont();


		constexpr float nearClip = 0.1f;
        constexpr float farClip = 10000.0f;
        constexpr float cameraMoveSpeed = 50.0f;
		m_EditorCamera = std::make_unique<FirstPersonCamera>(45.0f, 16.0f / 9.0f, nearClip, farClip);
		// m_EditorCamera = std::make_unique<EditorCamera>(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
		m_EditorCamera->SetFlipY(true);
		m_EditorCamera->SetPosition(glm::vec3(0.0f, 15.0f, -45.0f));
		m_EditorCamera->SetRotation(glm::vec3(0.0f, 90.0f, 0.0f));
		m_EditorCamera->SetMoveSpeed(cameraMoveSpeed);

		m_ViewportSize = {1280.0f, 720.0f};

		EditorIcons::Initialize();

		m_AssetsPanel = CreateOwner<AssetsPanel>(m_NotificationManager);
		WireAssetsPanel();
		m_AIEditorPanel.SetOnAssetSaved([this]()
		{
			if (m_AssetsPanel)
				m_AssetsPanel->RequestRefresh();
		});

		m_BenchmarkController = CreateOwner<Automation::BenchmarkController>(*this);
		m_EditorAutomation = CreateOwner<Automation::EditorAutomation>(*this, *m_BenchmarkController);
		if (Automation::RemoteControlServer* server = Application::Get().GetAutomationServer())
			m_EditorAutomation->RegisterCommands(*server);
	}

	void EditorLayer::WireAssetsPanel()
	{
		if (!m_AssetsPanel)
			return;

		m_AssetsPanel->SetOnAIStateTreeActivated([this](const AssetHandle handle, const std::filesystem::path&)
		{
			m_AIEditorPanel.SetOpen(true);
			m_AIEditorPanel.OpenAsset(handle);
		});

		m_AssetsPanel->SetOnCreateAIStateTree([this](const std::filesystem::path& path)
		{
			if (m_AIEditorPanel.CreateAssetAtPath(path))
			{
				m_AIEditorPanel.SetOpen(true);
			}
			else
			{
				m_NotificationManager.AddNotification(
					"Failed to create AI state tree asset: " + path.filename().string(),
					Notification::Type::Error);
			}
		});
	}

	void EditorLayer::OnDetach()
	{
		EditorIcons::Shutdown();
        Log::EditorInfo("EditorLayer detached!");
	}

	void EditorLayer::OnUpdate(const float deltaTime)
	{
		KBR_TRACY_FUNCTION();

		m_Fps = 1.0f / deltaTime;
		m_Time += deltaTime;

		/// The editor camera locks the cursor while the right mouse button is
		/// held to look around. If the release is swallowed (focus loss, blocked
		/// input), reclaim the editor cursor, otherwise a locked cursor would also
		/// suppress ImGui mouse input for the whole editor.
		if (m_SceneState != SceneState::Play && Input::IsCursorLocked() &&
			!Input::IsMouseButtonDown(Mouse::ButtonRight))
		{
			Input::SetCursorLocked(false);
		}

		if (m_BenchmarkController)
			m_BenchmarkController->Tick();
		m_AutomationInputLocked = m_BenchmarkController && m_BenchmarkController->IsRunning();

		// Resize the output images and the camera to the logical render size.
		// Automated benchmarks can pin this independently of the ImGui viewport
		// area, so the window layout cannot change the measured resolution.
		const glm::vec2 targetRenderSize = m_RenderSizeOverride
			? glm::vec2(static_cast<float>(m_RenderSizeOverride->x), static_cast<float>(m_RenderSizeOverride->y))
			: m_ViewportSize;
		const glm::vec2 outputSize = Renderer::GetOutputImageSize();
		if (targetRenderSize.x > 0.0f && targetRenderSize.y > 0.0f &&
				(static_cast<int>(outputSize.x) != static_cast<int>(targetRenderSize.x) || static_cast<int>(outputSize.y) != static_cast<int>(targetRenderSize.y)))
		{
			m_EditorCamera->SetViewportSize(targetRenderSize.x, targetRenderSize.y);
			m_ActiveScene->OnViewportResize(static_cast<uint32_t>(targetRenderSize.x), static_cast<uint32_t>(targetRenderSize.y));
		}

		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::EditorCamera);
			KBR_TRACY_SCOPE("EditorCamera::OnUpdate");

			m_EditorCamera->SetIsInputBlocked(m_DoesImGuiWantInput || m_AutomationInputLocked);

			/// The editor camera is only used while editing or simulating.
			/// Play mode renders through the scene's primary CameraComponent.
			if (m_SceneState != SceneState::Play)
			{
				m_EditorCamera->OnUpdate(deltaTime);
			}
		}

		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::SceneUpdate);
			KBR_TRACY_SCOPE("Scene::OnUpdate");

			FeedUIInput();

			switch (m_SceneState)
			{
			case SceneState::Edit:
				m_ActiveScene->OnUpdateEditor(deltaTime, *m_EditorCamera);
				break;
			case SceneState::Simulate:
				m_ActiveScene->OnUpdateSimulation(deltaTime, *m_EditorCamera);
				break;
			case SceneState::Play:
				m_ActiveScene->OnUpdateRuntime(deltaTime);
				m_IsEditorPaused = m_ActiveScene->IsEditorPaused();
				break;
			}
		}

		if (!m_AutomationInputLocked)
		{
			KBR_TRACY_SCOPE("HandleMousePicking");

			HandleMousePicking();
		}

		m_CameraEntity = m_ActiveScene->GetPrimaryCameraEntity();
	}

	void EditorLayer::OnEvent(Event &event)
	{
        KBR_TRACY_FUNCTION();

		if (m_SceneState != SceneState::Play)
		{
			m_EditorCamera->OnEvent(event);
		}

		m_HierarchyPanel.OnEvent(event);
		m_AssetsPanel->OnEvent(event);
		m_ConsolePanel.OnEvent(event);

		EventDispatcher dispatcher(event);
		dispatcher.Dispatch<KeyPressedEvent>(KBR_BIND_FN(EditorLayer::OnKeyPressed));
		dispatcher.Dispatch<KeyTypedEvent>(KBR_BIND_FN(EditorLayer::OnKeyTyped));
		dispatcher.Dispatch<MouseButtonPressedEvent>(KBR_BIND_FN(EditorLayer::OnMouseButtonPressed));
		dispatcher.Dispatch<MouseButtonReleasedEvent>(KBR_BIND_FN(EditorLayer::OnMouseButtonReleased));
		dispatcher.Dispatch<WindowDropEvent>(KBR_BIND_FN(EditorLayer::OnWindowDrop));
	}

	void EditorLayer::OnImGuiRender()
	{
        KBR_TRACY_FUNCTION();

		static bool dockspaceOpen = true;
		static ImGuiDockNodeFlags dockspaceFlags = ImGuiDockNodeFlags_None;
		static bool layoutBuilt = false;

		ImGuiWindowFlags windowFlags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking;

		if (m_IsFullScreenPersistent)
		{
			const ImGuiViewport *viewport = ImGui::GetMainViewport();
			ImGui::SetNextWindowPos(viewport->Pos);
			ImGui::SetNextWindowSize(viewport->Size);
			ImGui::SetNextWindowViewport(viewport->ID);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
			windowFlags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
			windowFlags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
		}

		if (dockspaceFlags & ImGuiDockNodeFlags_PassthruCentralNode)
			windowFlags |= ImGuiWindowFlags_NoBackground;

		// Keep window name constant to preserve dockspace layout across scene state changes
		const char *dockspaceWindowName = "EditorDockSpace";

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin(dockspaceWindowName, &dockspaceOpen, windowFlags);
		ImGui::PopStyleVar();

		if (m_IsFullScreenPersistent)
			ImGui::PopStyleVar(2);

		const ImGuiIO &io = ImGui::GetIO();
		if (io.ConfigFlags & ImGuiConfigFlags_DockingEnable)
		{
			const ImGuiID dockspaceId = ImGui::GetID("MyDockspace");
			ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), dockspaceFlags);

			/// The menu bar is part of this dockspace window, so the panels must
			/// live in this dockspace rather than a second viewport-wide one.
			/// Build a default layout when the saved one is missing or stale.
			if (!layoutBuilt)
			{
				layoutBuilt = true;
				if (!HasEditorDockLayout(dockspaceId))
					BuildDefaultDockLayout(dockspaceId);
			}

			if (m_PendingDockLayout.has_value())
			{
				if (*m_PendingDockLayout == DockLayoutPreset::Screenshot)
					BuildScreenshotDockLayout(dockspaceId);
				else
					BuildDefaultDockLayout(dockspaceId);
				m_PendingDockLayout.reset();
			}
		}

		DrawMenuBar();

		m_HierarchyPanel.OnImGuiRender();
		m_AssetsPanel->OnImGuiRender();
		if (m_ShowConsolePanel)
			m_ConsolePanel.OnImGuiRender();

		m_InspectorPanel.SetContext(&m_HierarchyPanel, m_AssetsPanel.get());
		m_InspectorPanel.OnImGuiRender();

		const Entity selectedEntity = m_HierarchyPanel.GetSelectedEntity();
		const UUID selectedEntityUUID = selectedEntity ? selectedEntity.GetUUID() : UUID::Invalid();
		m_AnimationEditorPanel.SetContext(m_ActiveScene, selectedEntityUUID,
		                                  m_SceneState == SceneState::Edit);
		m_AnimationEditorPanel.OnImGuiRender();

		m_AIEditorPanel.SetContext(m_ActiveScene,
		                           m_SceneState == SceneState::Play,
		                           m_SceneState == SceneState::Simulate,
		                           m_ActiveScene != nullptr && m_ActiveScene->IsPaused());
		m_AIEditorPanel.OnImGuiRender();

		DrawViewport();

		if (m_ShowDebugWindow)
			DrawDebugWindow();

		DrawToolbar();

		m_NotificationManager.RenderNotifications();

		ApplyPendingWindowRects();

		ImGui::End();

		/// Drawn last so the borderless viewport sits above the dockspace, the
		/// floating toolbar, and notifications.
		if (m_ViewportFullscreen)
			DrawFullscreenViewport();

		m_DoesImGuiWantInput = DoesImGuiWantInput();

		if (Input::IsKeyDown(Key::RightControl))
		{
			ImGui::DebugStartItemPicker();
		}
	}

	void EditorLayer::OnScenePlay()
	{
		if (!m_CameraEntity)
		{
			m_NotificationManager.AddNotification("Cannot enter Play mode: No primary camera found in the scene!", Notification::Type::Error);
			return;
		}

		m_SceneState = SceneState::Play;
		m_IsEditorPaused = false;
		if (m_EditorScene)
			m_EditorScene->SetEditorPaused(false);
		m_FocusViewportRequested = true;
		Input::SetCursorLocked(false);

		ResetHoveredEntity();

		/// Runtime edits target the scene copy, so the editor history must not record them.
		m_HierarchyPanel.SetUndoRedoManager(nullptr);

		m_RuntimeScene = Scene::Copy(m_EditorScene);

		m_RuntimeScene->OnRuntimeStart();

		m_ActiveScene = m_RuntimeScene;

		const Entity selectedEntity = m_HierarchyPanel.GetSelectedEntity();
		m_HierarchyPanel.SetContext(m_ActiveScene);
		m_HierarchyPanel.SetSelectedEntity(selectedEntity);
	}

	void EditorLayer::OnSceneSimulate()
	{
		m_SceneState = SceneState::Simulate;
		m_IsEditorPaused = false;
		if (m_EditorScene)
			m_EditorScene->SetEditorPaused(false);

		ResetHoveredEntity();

		m_HierarchyPanel.SetUndoRedoManager(nullptr);

		m_RuntimeScene = Scene::Copy(m_EditorScene);

		m_RuntimeScene->OnSimulationStart();

		m_ActiveScene = m_RuntimeScene;

		const Entity selectedEntity = m_HierarchyPanel.GetSelectedEntity();
		m_HierarchyPanel.SetContext(m_ActiveScene);
		m_HierarchyPanel.SetSelectedEntity(selectedEntity);
	}

	void EditorLayer::OnSceneStop()
	{
		if (m_SceneState == SceneState::Play)
			m_ActiveScene->OnRuntimeStop();
		else if (m_SceneState == SceneState::Simulate)
			m_ActiveScene->OnSimulationStop();

		m_SceneState = SceneState::Edit;
		m_IsEditorPaused = false;
		m_FocusViewportRequested = false;
		Input::SetCursorLocked(false);

		/// The runtime scene is released below, so the hover cannot keep a pointer into it.
        ResetHoveredEntity();

		m_RuntimeScene = nullptr;

		m_ActiveScene = m_EditorScene;
		m_ActiveScene->SetEditorPaused(false);
		m_HierarchyPanel.SetContext(m_ActiveScene);
		m_HierarchyPanel.SetUndoRedoManager(&m_UndoRedo);
	}

	void EditorLayer::HandleDragAndDrop()
	{
        KBR_TRACY_FUNCTION();

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(assetBrowserItem))
			{
				const auto &path = static_cast<const char *>(payload->Data);
				Log::EditorInfo("Drag and drop payload: {0}", path);

				const std::string message = "Drag and drop payload: " + std::string(path);
				m_NotificationManager.AddNotification(message, Notification::Type::Info);

				const AssetHandle assetHandle = *static_cast<AssetHandle*>(payload->Data);
				const AssetType assetType = AssetManager::GetAssetType(assetHandle);
				if (assetType == AssetType::Scene)
				{
					const Ref<Scene> scene = AssetManager::GetAsset<Scene>(assetHandle);
					OpenScene(scene);
				}
			}

			if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload(assetBrowserMesh))
			{
				const AssetHandle handle = ReadAssetDragPayload(payload->Data, payload->DataSize).Handle;
				const AssetType assetType = AssetManager::GetAssetType(handle);

				if (assetType != AssetType::Mesh) {
                    const std::filesystem::path assetPath =  Project::GetActive()->GetEditorAssetManager()->GetMetadata(handle).Filepath;
                    Log::EditorError("Asset is not a mesh: {0}", assetPath.string());
                    m_NotificationManager.AddNotification("Asset is not a mesh: " + assetPath.string(),
                                                          Notification::Type::Error);
                    return;
                }

				Entity meshEntity = m_ActiveScene->CreateEntity("Mesh");
				auto &smc = meshEntity.AddComponent<StaticMeshComponent>();
				smc.StaticMesh = AssetManager::AsAsset<Mesh>(handle);
				m_HierarchyPanel.SetSelectedEntity(meshEntity);
			}

			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(assetBrowserPrefab)) 
			{
                const AssetHandle handle = ReadAssetDragPayload(payload->Data, payload->DataSize).Handle;
                const AssetType assetType = AssetManager::GetAssetType(handle);

				if (assetType != AssetType::Prefab)
				{
                    const std::filesystem::path assetPath = Project::GetActive()->GetEditorAssetManager()->GetMetadata(handle).Filepath;
                    Log::EditorError("Asset is not a prefab: {0}", assetPath.string());
                    m_NotificationManager.AddNotification("Asset is not a prefab: " + assetPath.string(),
                                                          Notification::Type::Error);
                    return;
                }

				if (m_SceneState == SceneState::Edit)
				{
					auto command = std::make_unique<InstantiatePrefabCommand>(m_ActiveScene, handle);
					command->Execute();

					// First checking if succeeded. only then adding it to the undo stack
					if (command->GetEntityID().IsValid())
					{
						if (const Entity prefabEntity = m_ActiveScene->TryGetEntityByUUID(command->GetEntityID()))
							m_HierarchyPanel.SetSelectedEntity(prefabEntity);
						m_UndoRedo.Record(std::move(command));
					}
				}
				else if (const Entity prefabEntity = m_ActiveScene->InstantiatePrefab(handle))
				{
					m_HierarchyPanel.SetSelectedEntity(prefabEntity);
				}
            }

			ImGui::EndDragDropTarget();
		}
	}

	void EditorLayer::HandleMousePicking()
	{
		KBR_TRACY_FUNCTION();

		if (m_HoveredEntityDeletedLastFrame)
		{
			m_HoveredEntityDeletedLastFrame = false;
			return;
		}

		auto [mx, my] = ImGui::GetMousePos();
		mx -= m_ViewportBounds[0].x;
		my -= m_ViewportBounds[0].y;
		const glm::vec2 viewportSize = m_ViewportBounds[1] - m_ViewportBounds[0];

		const int mouseX = static_cast<int>(mx);
		const int mouseY = static_cast<int>(my);

		if (mouseX >= 0 && mouseY >= 0 && mouseX <= static_cast<int>(viewportSize.x) && mouseY <= static_cast<int>(viewportSize.y))
		{
			Renderer::RequestMousePickingPixel(static_cast<uint32_t>(mouseX), static_cast<uint32_t>(mouseY));

			if (const auto pickedEntityID = Renderer::GetMousePickingEntityID())
			{
				constexpr uint32_t invalidEntityID = std::numeric_limits<uint32_t>::max();
				if (*pickedEntityID == invalidEntityID)
				{
					m_HoveredEntity = {};
				}
				else
				{
					const Entity pickedEntity{static_cast<entt::entity>(*pickedEntityID), m_ActiveScene.get()};
					m_HoveredEntity = m_ActiveScene->IsEntityValid(pickedEntity) ? pickedEntity : Entity{};
				}
			}
		}
		else
		{
			m_HoveredEntity = {};
		}
	}

	void EditorLayer::NewProject()
	{
        KBR_TRACY_FUNCTION();

		if (m_SceneState != SceneState::Edit)
			OnSceneStop();

		/// Ask the user where the new project should live. The selected folder
		/// becomes the project directory and its name becomes the project name.
		const std::string selectedFolder = FileDialog::SelectFolder(
			"Select an empty folder for the new project (the folder name becomes the project name)");
		if (selectedFolder.empty())
			return;

		std::error_code ec;
		const std::filesystem::path projectDirectory =
			std::filesystem::weakly_canonical(std::filesystem::path(selectedFolder), ec);
		if (ec || !std::filesystem::is_directory(projectDirectory))
		{
			m_NotificationManager.AddNotification(
				"The selected project location is not a valid directory.", Notification::Type::Error);
			return;
		}

		const std::string projectName = projectDirectory.filename().string();
		if (projectName.empty())
		{
			m_NotificationManager.AddNotification(
				"The selected folder cannot be used as a project name. Choose or create a named folder.",
				Notification::Type::Error);
			return;
		}

		/// Never create a project in a non-empty folder: the generated project
		/// file, asset registry, and scenes could otherwise overwrite user files.
		const std::filesystem::directory_iterator directoryIterator(projectDirectory, ec);
		if (ec)
		{
			m_NotificationManager.AddNotification(
				"Could not inspect the selected project folder: " + ec.message(), Notification::Type::Error);
			return;
		}
		if (directoryIterator != std::filesystem::directory_iterator())
		{
			m_NotificationManager.AddNotification(
				"The selected folder is not empty. Choose an empty folder or create a new one.",
				Notification::Type::Error);
			return;
		}

		/// Switch projects on the main-thread queue so the old project's GPU
		/// resources are not destroyed while the current frame is still in
		/// flight.
		Application::Get().SubmitToMainThreadQueue([this, projectDirectory, projectName]() {
			CreateProject(projectDirectory, projectName);
		});
	}

	void EditorLayer::CreateProject(const std::filesystem::path& projectDirectory, const std::string& projectName)
	{
        KBR_TRACY_FUNCTION();

		/// The previous project's meshes/textures may still be referenced by an
		/// in-flight frame. Wait for the device before releasing them.
		VulkanContext::Get().WaitIdle();

		std::error_code ec;
		const std::filesystem::path assetsDirectory = projectDirectory / "Assets";
		const std::filesystem::path scenesDirectory = assetsDirectory / "Scenes";
		std::filesystem::create_directories(scenesDirectory, ec);
		if (ec)
		{
			m_NotificationManager.AddNotification(
				"Failed to create the project directories: " + ec.message(), Notification::Type::Error);
			return;
		}

		const std::string assemblyName = Project::ToPascalCaseName(projectName);
		WriteUserScriptProject(projectDirectory, assemblyName);
		WriteProjectGitignore(projectDirectory);

		const std::filesystem::path scenePath =
			LookForNameForNewScene(scenesDirectory, "Untitled Scene.kerberos");

		/// Build and persist the default scene before activating the project so
		/// a failure leaves the currently open project untouched.
		const Ref<Scene> defaultScene = CreateRef<Scene>();
		defaultScene->OnViewportResize(static_cast<uint32_t>(m_ViewportSize.x),
			static_cast<uint32_t>(m_ViewportSize.y));

		const SceneSerializer serializer(defaultScene);
		serializer.Serialize(scenePath);

		if (!std::filesystem::exists(scenePath, ec) || ec)
		{
			m_NotificationManager.AddNotification("Failed to create the default project scene.",
				Notification::Type::Error);
			return;
		}

		const auto newProject = Project::New(projectDirectory);

		ProjectInfo projInfo;
		projInfo.Name = projectName;
		projInfo.AssetDirectory = "Assets";
		projInfo.StartScenePath = std::filesystem::path("Scenes") / scenePath.filename();
		newProject->SetInfo(projInfo);

		/// Register the start scene immediately so the asset browser and the
		/// persisted registry know about it before the watcher fires. Bundled
		/// engine meshes are registered first so this first persisted registry
		/// already references them.
		if (const Ref<EditorAssetManager> editorAssetManager = newProject->GetEditorAssetManager())
		{
			editorAssetManager->EnsureBuiltinAssets();
			editorAssetManager->ImportAsset(scenePath);
		}

		m_ActiveScene = defaultScene;
		m_EditorScene = m_ActiveScene;
		m_ActiveScenePath = scenePath;
		m_HierarchyPanel.SetContext(m_ActiveScene);

		m_AIEditorPanel.CloseAllTabs();
		m_AssetsPanel = CreateOwner<AssetsPanel>(m_NotificationManager);
		WireAssetsPanel();

		ResetHoveredEntity();
		m_UndoRedo.Clear();

		if (!Project::SaveActive())
		{
			m_NotificationManager.AddNotification(
				"The project was created, but saving the project file failed.", Notification::Type::Error);
			return;
		}

		ScriptEngine::OnProjectOpened(projectDirectory, assemblyName);

		m_NotificationManager.AddNotification(
			"Created project '" + projectName + "' at " + projectDirectory.string(), Notification::Type::Info);
	}

	void EditorLayer::OpenProject(const std::filesystem::path& filepath)
	{
        KBR_TRACY_FUNCTION();

		/// The previous project's GPU resources may still be in use by an in-flight frame.
		VulkanContext::Get().WaitIdle();

		if (const auto project = Project::Load(filepath))
		{
			ScriptEngine::OnProjectOpened(Project::GetProjectDirectory(), Project::ToPascalCaseName(project->GetInfo().Name));

			const auto startScenePath = Project::GetAssetDirectory() / project->GetInfo().StartScenePath;
			OpenScene(startScenePath);

			m_AIEditorPanel.CloseAllTabs();
			m_AssetsPanel = CreateOwner<AssetsPanel>(m_NotificationManager);
			WireAssetsPanel();
		}
		else
		{
			Log::EditorError("Failed to open project: {0}", filepath.string());
			m_NotificationManager.AddNotification("Failed to open project.", Notification::Type::Warning);
		}
	}

	void EditorLayer::RequestOpenProject()
	{
        KBR_TRACY_FUNCTION();

		const std::string filepathString = FileDialog::OpenFile("Kerberos Project (*.kbrproj)\0*.kbrproj\0");
		if (filepathString.empty())
			return;

		const std::filesystem::path filepath = filepathString;

		/// Defer the project switch to the start of the next frame so the old
		/// project's GPU resources are released after the device is idle.
		Application::Get().SubmitToMainThreadQueue([this, filepath]() {
			OpenProject(filepath);
		});
	}

	bool EditorLayer::OpenProject()
	{
        KBR_TRACY_FUNCTION();

		const std::string filepathString = FileDialog::OpenFile("Kerberos Project (*.kbrproj)\0*.kbrproj\0");

		if (filepathString.empty())
			return false;

		OpenProject(filepathString);
		return true;
	}

	bool EditorLayer::CanSaveScene()
	{
		if (!m_ActiveScene)
		{
			m_NotificationManager.AddNotification("No active scene to save!", Notification::Type::Error);
			return false;
		}

		if (m_SceneState == SceneState::Play)
		{
			m_NotificationManager.AddNotification("Cannot save scene while in Play mode!", Notification::Type::Error);
			return false;
		}
		if (m_SceneState == SceneState::Simulate)
		{
			m_NotificationManager.AddNotification("Cannot save scene while in Simulate mode!", Notification::Type::Error);
			return false;
		}
		return true;
	}

	void EditorLayer::SaveScene()
	{
        KBR_TRACY_FUNCTION();

		const bool canSave = CanSaveScene();
		if (!canSave)
			return;

		const SceneSerializer serializer(m_ActiveScene);
		serializer.Serialize(m_ActiveScenePath.string());

		m_NotificationManager.AddNotification("Scene saved to " + m_ActiveScenePath.string(), Notification::Type::Info);

		Project::SaveActive();
	}

	void EditorLayer::SaveSceneAs()
	{
		KBR_TRACY_FUNCTION();

		const bool canSave = CanSaveScene();
		if (!canSave)
			return;

		const std::string filepath = FileDialog::SaveFile("Kerberos Scene (*.kerberos)\0*.kerberos\0");
		if (filepath.empty())
			return;

		const SceneSerializer serializer(m_ActiveScene);
		serializer.Serialize(filepath);

		// When saving a scene as a new file, we update the active scene path to the new file path
		m_ActiveScenePath = filepath;

		m_NotificationManager.AddNotification("Scene saved to " + filepath, Notification::Type::Info);

		Project::SaveActive();
	}

	void EditorLayer::SaveEntityAsPrefab(Entity entity)
	{
		if (!entity || !m_ActiveScene)
			return;

		if (m_SceneState != SceneState::Edit)
		{
			m_NotificationManager.AddNotification(
				"Prefabs can only be saved in Edit mode.", Notification::Type::Warning);
			return;
		}

		const std::string filepathString = FileDialog::SaveFile(
			"Kerberos Prefab (*.kbrprefab)\0*.kbrprefab\0", "kbrprefab");
		if (filepathString.empty())
			return;

		std::filesystem::path filepath(filepathString);
		if (!HasExtension(filepath, ".kbrprefab"))
			filepath.replace_extension(".kbrprefab");

		const Ref<EditorAssetManager> manager = Project::GetActive()->GetEditorAssetManager();
		if (!manager)
			return;

		std::error_code ec;
		const std::filesystem::path relative =
			std::filesystem::relative(filepath, manager->GetAssetsRoot(), ec);
		if (ec || relative.empty() || relative.is_absolute() || *relative.begin() == "..")
		{
			m_NotificationManager.AddNotification(
				"Prefabs must be saved inside the project's Assets directory: " + filepath.string(),
				Notification::Type::Error);
			return;
		}

		const std::filesystem::path relativeToCache =
			std::filesystem::relative(filepath, manager->GetCacheRoot(), ec);
		if (!ec && !relativeToCache.empty() && !relativeToCache.is_absolute() &&
			*relativeToCache.begin() != "..")
		{
			m_NotificationManager.AddNotification(
				"Prefabs cannot be saved inside the asset cache directory: " + filepath.string(),
				Notification::Type::Error);
			return;
		}

		AssetHandle basePrefab = AssetHandle::Invalid();
		if (entity.HasComponent<PrefabInstanceComponent>())
			basePrefab = entity.GetComponent<PrefabInstanceComponent>().PrefabAsset;

		/// Saving over the instance's own source should not record that source as
		/// its base prefab.
		if (basePrefab.IsValid() && AssetManager::IsAssetHandleValid(basePrefab))
		{
			const AssetMetadata& baseMetadata = manager->GetMetadata(basePrefab);
			if (baseMetadata.SourceRoot == AssetSourceRoot::Project &&
				baseMetadata.Filepath.lexically_normal() == relative.lexically_normal())
			{
				basePrefab = AssetHandle::Invalid();
			}
		}

		if (!PrefabSerializer::SerializePrefabFromEntity(m_ActiveScene, entity, filepath,
				filepath.stem().string(), basePrefab))
		{
			m_NotificationManager.AddNotification(
				"Failed to write prefab: " + filepath.string(), Notification::Type::Error);
			return;
		}

		/// The source was just written, so always force a rebuild. ImportAsset
		/// can take its fast path when the path is already registered.
		const AssetHandle handle = manager->ReimportAsset(filepath);
		if (!handle.IsValid())
		{
			m_NotificationManager.AddNotification(
				"Failed to import prefab: " + filepath.string(), Notification::Type::Error);
			return;
		}

		if (entity.HasComponent<PrefabInstanceComponent>())
			entity.GetComponent<PrefabInstanceComponent>().PrefabAsset = handle;
		else
			entity.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent{ handle });

		if (m_AssetsPanel)
			m_AssetsPanel->RequestRefresh();

		m_NotificationManager.AddNotification(
			"Prefab saved to " + filepath.string(), Notification::Type::Info);
	}

	void EditorLayer::ApplyEntityToPrefab(Entity entity)
	{
		if (!entity || !m_ActiveScene)
			return;

		if (m_SceneState != SceneState::Edit)
		{
			m_NotificationManager.AddNotification(
				"Prefabs can only be updated in Edit mode.", Notification::Type::Warning);
			return;
		}

		if (!entity.HasComponent<PrefabInstanceComponent>())
		{
			m_NotificationManager.AddNotification(
				"Select a prefab instance to apply changes.", Notification::Type::Warning);
			return;
		}

		const AssetHandle handle = entity.GetComponent<PrefabInstanceComponent>().PrefabAsset;
		if (!handle.IsValid() || !AssetManager::IsAssetHandleValid(handle) ||
			AssetManager::GetAssetType(handle) != AssetType::Prefab)
		{
			m_NotificationManager.AddNotification(
				"Selected entity has no valid prefab source.", Notification::Type::Error);
			return;
		}

		const Ref<EditorAssetManager> manager = Project::GetActive()->GetEditorAssetManager();
		if (!manager)
			return;

		const AssetMetadata& metadata = manager->GetMetadata(handle);
		if (metadata.SourceRoot != AssetSourceRoot::Project ||
			!HasExtension(metadata.Filepath, ".kbrprefab"))
		{
			m_NotificationManager.AddNotification(
				"Only authored prefabs can be updated. Imported model prefabs are read-only.",
				Notification::Type::Warning);
			return;
		}

		const std::filesystem::path sourcePath = manager->GetAssetsRoot() / metadata.Filepath;
		if (!std::filesystem::exists(sourcePath))
		{
			m_NotificationManager.AddNotification(
				"Prefab source does not exist: " + sourcePath.string(), Notification::Type::Error);
			return;
		}

		AssetHandle basePrefab = AssetHandle::Invalid();
		if (const Ref<Prefab> prefab = AssetManager::GetAsset<Prefab>(handle))
			basePrefab = prefab->BasePrefab;

		if (!PrefabSerializer::SerializePrefabFromEntity(m_ActiveScene, entity, sourcePath,
				metadata.Filepath.stem().string(), basePrefab))
		{
			m_NotificationManager.AddNotification(
				"Failed to update prefab: " + sourcePath.string(), Notification::Type::Error);
			return;
		}

		const AssetHandle updatedHandle = manager->ReimportAsset(sourcePath);
		if (!updatedHandle.IsValid())
		{
			m_NotificationManager.AddNotification(
				"Failed to reimport updated prefab: " + sourcePath.string(), Notification::Type::Error);
			return;
		}

		if (updatedHandle != handle && entity.HasComponent<PrefabInstanceComponent>())
			entity.GetComponent<PrefabInstanceComponent>().PrefabAsset = updatedHandle;

		if (m_AssetsPanel)
			m_AssetsPanel->RequestRefresh();

		m_NotificationManager.AddNotification(
			"Prefab updated: " + sourcePath.string(), Notification::Type::Info);
	}

	void EditorLayer::RevertPrefabInstance(Entity entity)
	{
		if (!entity || !m_ActiveScene)
			return;

		if (m_SceneState != SceneState::Edit)
		{
			m_NotificationManager.AddNotification(
				"Prefabs can only be reverted in Edit mode.", Notification::Type::Warning);
			return;
		}

		if (!entity.HasComponent<PrefabInstanceComponent>())
			return;

		const AssetHandle handle = entity.GetComponent<PrefabInstanceComponent>().PrefabAsset;
		if (!handle.IsValid() || !AssetManager::IsAssetHandleValid(handle) ||
			AssetManager::GetAssetType(handle) != AssetType::Prefab)
		{
			m_NotificationManager.AddNotification(
				"Selected entity has no valid prefab source.", Notification::Type::Error);
			return;
		}

		m_UndoRedo.Execute(std::make_unique<RevertPrefabCommand>(m_ActiveScene, handle, entity));
		RefreshSelectionAfterHistoryChange();

		if (m_HoveredEntity)
			ResetHoveredEntity();

		m_NotificationManager.AddNotification(
			"Reverted prefab instance to its source asset.", Notification::Type::Info);
	}

	void EditorLayer::LoadScene()
	{
		KBR_TRACY_FUNCTION();

		const std::string filepathString = FileDialog::OpenFile("Kerberos Scene (*.kerberos)\0*.kerberos\0");

		if (filepathString.empty())
			return;

		OpenScene(filepathString);
	}

	void EditorLayer::OpenScene(const std::filesystem::path& filepath)
	{
		KBR_TRACY_FUNCTION();

		if (m_SceneState != SceneState::Edit)
		{
			OnSceneStop();
		}

		ResetHoveredEntity();

		/// TODO: Prompt to save the current scene if there are unsaved changes

		const Ref<Scene> newScene = CreateRef<Scene>();
		const SceneSerializer serializer(newScene);

		if (!serializer.Deserialize(filepath))
		{
            Log::EditorInfo("Failed to load scene from {0}", filepath.string());
			return;
		}

		m_ActiveScenePath = filepath;

		const glm::vec2 targetRenderSize = m_RenderSizeOverride
			? glm::vec2(static_cast<float>(m_RenderSizeOverride->x), static_cast<float>(m_RenderSizeOverride->y))
			: m_ViewportSize;
		m_EditorScene = newScene;
		m_EditorScene->OnViewportResize(static_cast<uint32_t>(targetRenderSize.x), static_cast<uint32_t>(targetRenderSize.y));
		m_HierarchyPanel.SetContext(m_EditorScene);

		m_UndoRedo.Clear();

		m_ActiveScene = m_EditorScene;
	}

	void EditorLayer::OpenScene(const Ref<Scene> &scene)
	{
		KBR_TRACY_FUNCTION();

        const auto& metadata = Project::GetActive()->GetEditorAssetManager()->GetMetadata(scene->GetHandle());

		OpenScene(Project::GetAssetFileSystemPath(metadata.Filepath));
	}

	void EditorLayer::NewScene()
	{
		KBR_TRACY_FUNCTION();

	    Application::Get().SubmitToMainThreadQueue([this]() {
	        m_ActiveScene = CreateRef<Scene>();
            const glm::vec2 targetRenderSize = m_RenderSizeOverride
                ? glm::vec2(static_cast<float>(m_RenderSizeOverride->x), static_cast<float>(m_RenderSizeOverride->y))
                : m_ViewportSize;
            m_ActiveScene->OnViewportResize(static_cast<uint32_t>(targetRenderSize.x), static_cast<uint32_t>(targetRenderSize.y));
            m_EditorScene = m_ActiveScene;
            m_ActiveScenePath.clear();
            
            ResetHoveredEntity();
            
            m_HierarchyPanel.SetContext(m_ActiveScene);
            m_UndoRedo.Clear();
        });
	}

	void EditorLayer::DrawViewport()
	{
		KBR_TRACY_FUNCTION();

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("Viewport");
		ImGui::PopStyleVar();

		if (m_FocusViewportRequested && !m_ViewportFullscreen)
		{
			ImGui::SetWindowFocus();
			m_FocusViewportRequested = false;
		}

		/// Keep the docked window submitted while fullscreen. ImGui prunes
		/// the dock node of a docked window that stops being submitted, which
		/// would lose the saved layout position when fullscreen ends.
		if (!m_ViewportFullscreen)
			DrawViewportContent();

		ImGui::End();
	}

	void EditorLayer::DrawFullscreenViewport()
	{
		KBR_TRACY_FUNCTION();

		const ImGuiViewport *viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->Pos);
		ImGui::SetNextWindowSize(viewport->Size);
		ImGui::SetNextWindowViewport(viewport->ID);

		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollWithMouse |
			ImGuiWindowFlags_NoSavedSettings;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::Begin("Viewport##Fullscreen", nullptr, flags);
		ImGui::PopStyleVar(3);

		if (m_FocusViewportRequested)
		{
			ImGui::SetWindowFocus();
			m_FocusViewportRequested = false;
		}

		/// Bring the overlay above the floating toolbar/debug window when it
		/// appears, so the viewport owns the screen and the keyboard.
		if (ImGui::IsWindowAppearing())
			ImGui::SetWindowFocus();

		DrawViewportContent();

		ImGui::End();
	}

	void EditorLayer::DrawViewportContent()
	{
		KBR_TRACY_FUNCTION();

		m_ViewportFocused = ImGui::IsWindowFocused();
		m_ViewportHovered = ImGui::IsWindowHovered();

		/// In Play mode a focused viewport also owns keyboard events so game UI text
		/// fields keep receiving input when the cursor leaves the viewport.
		const bool viewportWantsEvents = m_ViewportHovered || (m_SceneState == SceneState::Play && m_ViewportFocused);
		Application::Get().BlockEvents(!viewportWantsEvents);

		m_ViewportSize = {ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y};

		const auto viewportImage = Renderer::GetCompositedOutputImageID();
		ImGui::Image(viewportImage, ImVec2(m_ViewportSize.x, m_ViewportSize.y));
		const ImVec2 viewportMin = ImGui::GetItemRectMin();
		const ImVec2 viewportMax = ImGui::GetItemRectMax();

		HandleDragAndDrop();

		/// Set the bounds of the viewport to the actual image item.
		m_ViewportBounds[0] = {viewportMin.x, viewportMin.y};
		m_ViewportBounds[1] = {viewportMax.x, viewportMax.y};

		/// Fullscreen toggle drawn over the top-right corner of the viewport image.
		constexpr float fullscreenButtonSize = 22.0f;
		constexpr float fullscreenButtonMargin = 8.0f;
		const float fullscreenButtonX = m_ViewportSize.x > fullscreenButtonSize + fullscreenButtonMargin * 2.0f
			? m_ViewportSize.x - fullscreenButtonSize - fullscreenButtonMargin
			: fullscreenButtonMargin;
		ImGui::SetCursorPos(ImVec2(fullscreenButtonX, fullscreenButtonMargin));
		if (EditorIcons::ImageButton("##ViewportFullscreenButton", EditorIcon::ActionFullscreen,
		                             fullscreenButtonSize, m_ViewportFullscreen))
		{
			m_ViewportFullscreen = !m_ViewportFullscreen;
		}
		m_ViewportOverlayHovered = ImGui::IsItemHovered();
		if (m_ViewportOverlayHovered)
			ImGui::SetTooltip(m_ViewportFullscreen ? "Exit Fullscreen (F11)" : "Fullscreen Viewport (F11)");

		/// Gizmos
		const bool gizmosEnabled = m_SceneState == SceneState::Edit || m_SceneState == SceneState::Simulate;
		if (const Entity selectedEntity = m_HierarchyPanel.GetSelectedEntity(); selectedEntity && m_GizmoType != GizmoType::None && gizmosEnabled)
		{
			ImGuizmo::SetOrthographic(false);
			ImGuizmo::SetDrawlist();

			ImGuizmo::SetRect(viewportMin.x, viewportMin.y, m_ViewportSize.x, m_ViewportSize.y);

			/// Will be used for the Runtime camera
			/*const Entity cameraEntity = m_ActiveScene->GetPrimaryCameraEntity();
			const auto& camera = cameraEntity.GetComponent<CameraComponent>().Camera;

			const glm::mat4 cameraProjection = camera.GetProjection();
			const glm::mat4 cameraView = glm::inverse(cameraEntity.GetComponent<TransformComponent>().GetTransform());*/

			glm::mat4 cameraProjection = m_EditorCamera->GetProjectionMatrix();
			cameraProjection[1][1] *= -1.0f;
			const glm::mat4 cameraView = m_EditorCamera->GetViewMatrix();

			/// Entity transform
			auto &tc = selectedEntity.GetComponent<TransformComponent>();
			auto transform = tc.WorldTransform;

			/// Snapping
			const bool snap = Input::IsKeyDown(Key::LeftControl);
			float snapValue = 0.5f;
			if (m_GizmoType == GizmoType::Rotate)
				snapValue = 45.0f;

			const float snapValues[3] = {snap ? snapValue : 0.0f, snap ? snapValue : 0.0f, snap ? snapValue : 0.0f};

			/// The first Manipulate of a drag writes into the transform, so the
			/// pre-drag value has to be captured before it runs.
			if (!m_GizmoEdit.Active)
				BeginGizmoEdit(selectedEntity);

			ImGuizmo::Manipulate(glm::value_ptr(cameraView), glm::value_ptr(cameraProjection),
													 static_cast<ImGuizmo::OPERATION>(m_GizmoType), ImGuizmo::WORLD, glm::value_ptr(transform), nullptr, snapValues);

			if (ImGuizmo::IsUsing())
			{
                glm::mat4 parentWorld = glm::mat4(1.0f);
                if (const Entity parent = m_ActiveScene->GetParent(selectedEntity); parent)
                    parentWorld = parent.GetComponent<TransformComponent>().WorldTransform;

                const glm::mat4 localTransform = glm::inverse(parentWorld) * transform;

				glm::vec3 translation, rotationDegrees, scale;
                ImGuizmo::DecomposeMatrixToComponents(glm::value_ptr(localTransform),
                                                      glm::value_ptr(translation),
                                                      glm::value_ptr(rotationDegrees),
                                                      glm::value_ptr(scale));

				tc.Translation = translation;
				tc.Rotation = glm::radians(rotationDegrees);
				tc.Scale = scale;

				CalculateEntityTransform(selectedEntity);
			}
			else
			{
				CommitGizmoEdit();
			}
		}
		else
		{
			/// The gizmo stopped being drawn mid-gesture (selection/gizmo/mode change)
			CommitGizmoEdit();
		}
	}

	void EditorLayer::BeginGizmoEdit(const Entity& entity)
	{
		/// Runtime edits target the scene copy, which is discarded when Play or
		/// Simulate stops, so only edit-mode drags are recorded.
		if (m_SceneState != SceneState::Edit || !entity || !entity.HasComponent<TransformComponent>())
			return;

		m_GizmoEdit.EntityID = entity.GetUUID();
		m_GizmoEdit.Before = entity.GetComponent<TransformComponent>();
		m_GizmoEdit.Active = true;
	}

	void EditorLayer::CommitGizmoEdit()
	{
		if (!m_GizmoEdit.Active)
			return;

		const UUID entityID = m_GizmoEdit.EntityID;
		const TransformComponent before = m_GizmoEdit.Before;
		m_GizmoEdit = {};

		if (!m_ActiveScene)
			return;

		const Entity entity = m_ActiveScene->TryGetEntityByUUID(entityID);
		if (!entity || !entity.HasComponent<TransformComponent>())
			return;

		const TransformComponent& after = entity.GetComponent<TransformComponent>();

		/// A click that only grabs a handle can round-trip through the matrix
		/// decomposition, so ignore changes below a visible threshold.
		constexpr float epsilon = 1.0e-5f;
		if (glm::all(glm::epsilonEqual(before.Translation, after.Translation, epsilon)) &&
			glm::all(glm::epsilonEqual(before.Rotation, after.Rotation, epsilon)) &&
			glm::all(glm::epsilonEqual(before.Scale, after.Scale, epsilon)))
			return;

		std::string commandName = "Gizmo Transform";
		switch (m_GizmoType)
		{
		case GizmoType::Translate:
			commandName = "Gizmo Translate";
			break;
		case GizmoType::Rotate:
			commandName = "Gizmo Rotate";
			break;
		case GizmoType::Scale:
			commandName = "Gizmo Scale";
			break;
		default:
			break;
		}

		m_UndoRedo.Record(std::make_unique<SetComponentValueCommand<TransformComponent>>(
			m_ActiveScene, entityID, before, after, std::move(commandName),
			[scene = m_ActiveScene](const Entity target) {
				if (scene)
					scene->CalculateEntityTransform(target);
			}));
	}

	void EditorLayer::DrawToolbar()
	{
		KBR_TRACY_FUNCTION();

		constexpr float margin = 8.0f;
		constexpr float spacing = 4.0f;
		constexpr float framePadding = 6.0f;

		/// Square controls sized relative to the editor height so the glyphs stay
		/// legible at any window size, clamped for very small or large windows.
		const float buttonSize = ImClamp(ImGui::GetMainViewport()->Size.y * 0.05f, 24.0f, 72.0f);
		const float imageSize = ImMax(buttonSize - framePadding * 2.0f, 8.0f);

		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar |
			ImGuiWindowFlags_NoScrollWithMouse;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(margin, 4.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(framePadding, framePadding));
		ImGui::Begin("Toolbar", nullptr, flags);

		const float contentY = ImGui::GetCursorPosY();

		const auto iconButton = [&](const char *id, const EditorIcon icon, const bool active,
		                            const char *tooltip) -> bool
		{
			const bool pressed = EditorIcons::ImageButton(id, icon, imageSize, active);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("%s", tooltip);
			return pressed;
		};

		/// Gizmo mode controls sit on the left side of the toolbar.
		const bool gizmosAvailable = m_SceneState == SceneState::Edit || m_SceneState == SceneState::Simulate;
		if (gizmosAvailable)
		{
			const auto gizmoButton = [&](const char *id, const EditorIcon icon, const GizmoType type,
			                             const char *tooltip)
			{
				if (iconButton(id, icon, m_GizmoType == type, tooltip))
					m_GizmoType = type;
				ImGui::SameLine(0.0f, spacing);
			};

			gizmoButton("##ToolbarSelectGizmo", EditorIcon::GizmoSelect, GizmoType::None, "Select (Q)");
			gizmoButton("##ToolbarTranslateGizmo", EditorIcon::GizmoTranslate, GizmoType::Translate, "Translate (W)");
			gizmoButton("##ToolbarScaleGizmo", EditorIcon::GizmoScale, GizmoType::Scale, "Scale (E)");
			gizmoButton("##ToolbarRotateGizmo", EditorIcon::GizmoRotate, GizmoType::Rotate, "Rotate (R)");
		}

		// Transport controls are centred in the toolbar.
		constexpr int transportCount = 2;
		const float transportWidth = transportCount * buttonSize + (transportCount - 1) * spacing;
		float x = ImMax(margin, (ImGui::GetWindowSize().x - transportWidth) * 0.5f);

		const auto transportButton = [&](const char *id, const EditorIcon icon, const char *tooltip) -> bool
		{
			ImGui::SetCursorPos(ImVec2(x, contentY));
			const bool pressed = iconButton(id, icon, false, tooltip);
			x += buttonSize + spacing;
			return pressed;
		};

		if (m_SceneState == SceneState::Edit)
		{
			if (transportButton("##ToolbarPlay", EditorIcon::TransportPlay, "Play (Ctrl + P)"))
				OnScenePlay();
			if (transportButton("##ToolbarSimulate", EditorIcon::TransportSimulate, "Simulate (Ctrl + L)"))
				OnSceneSimulate();
		}
		else
		{
			if (m_IsEditorPaused)
			{
				if (transportButton("##ToolbarResume", EditorIcon::TransportResume, "Resume"))
				{
					m_IsEditorPaused = false;
					m_ActiveScene->SetEditorPaused(m_IsEditorPaused);
				}
			}
			else
			{
				if (transportButton("##ToolbarPause", EditorIcon::TransportPause, "Pause"))
				{
					m_IsEditorPaused = true;
					m_ActiveScene->SetEditorPaused(m_IsEditorPaused);
				}
			}

			const char *stopTooltip = m_SceneState == SceneState::Play ? "Stop (Ctrl + P)" : "Stop Simulation (Ctrl + L)";
			if (transportButton("##ToolbarStop", EditorIcon::TransportStop, stopTooltip))
				OnSceneStop();
		}

		ImGui::End();
		ImGui::PopStyleVar(2);
	}

	void EditorLayer::DrawMenuBar()
	{
		KBR_TRACY_FUNCTION();

		if (ImGui::BeginMenuBar())
		{
			if (ImGui::BeginMenu("File"))
			{
				if (EditorIcons::MenuItem(EditorIcon::ActionExit, "Exit"))
				{
					/// TODO: Show a confirmation dialog and whether to save the scene if there are unsaved changes
					Application::Get().Close();
				}

				EditorIcons::Draw(EditorIcon::ActionFullscreen);
				ImGui::SameLine(0.0f, 6.0f);
				ImGui::MenuItem("Fullscreen", nullptr, &m_IsFullScreenPersistent);

				if (EditorIcons::MenuItem(EditorIcon::ActionOpen, "Open Project...", "Ctrl+Shift+O"))
                {
                    RequestOpenProject();
                }

				if (EditorIcons::MenuItem(EditorIcon::ActionNew, "New Project...", "Ctrl+Shift+N"))
                {
                    NewProject();
                }

				if (EditorIcons::MenuItem(EditorIcon::AssetScene, "New Scene", "Ctrl+N"))
				{
					NewScene();
				}

				if (EditorIcons::MenuItem(EditorIcon::ActionSave, "Save", "Ctrl+S"))
				{
					SaveScene();
				}

				if (EditorIcons::MenuItem(EditorIcon::ActionSaveAs, "Save As...", "Ctrl+Shift+S"))
				{
					SaveSceneAs();
				}

				if (EditorIcons::MenuItem(EditorIcon::ActionOpen, "Load...", "Ctrl+O"))
				{
					LoadScene();
				}

				ImGui::EndMenu();
			}

			if (ImGui::BeginMenu("Edit"))
			{
				const bool canEdit = m_SceneState == SceneState::Edit;
				const bool canUndo = canEdit && m_UndoRedo.CanUndo();
				const bool canRedo = canEdit && m_UndoRedo.CanRedo();

				const std::string undoName = m_UndoRedo.GetUndoName();
				const std::string redoName = m_UndoRedo.GetRedoName();
				const std::string undoLabel = (undoName.empty() ? "Undo" : "Undo " + undoName) + "##Undo";
				const std::string redoLabel = (redoName.empty() ? "Redo" : "Redo " + redoName) + "##Redo";

				if (EditorIcons::MenuItem(EditorIcon::ActionUndo, undoLabel.c_str(), "Ctrl+Z", false, canUndo))
				{
					Undo();
				}
				if (EditorIcons::MenuItem(EditorIcon::ActionRedo, redoLabel.c_str(), "Ctrl+Y", false, canRedo))
				{
					Redo();
				}

				ImGui::Separator();

				if (EditorIcons::MenuItem(EditorIcon::ActionCut, "Cut", "Ctrl+X", false, false))
				{
				}
				if (EditorIcons::MenuItem(EditorIcon::ActionCopy, "Copy", "Ctrl+C", false, false))
				{
				}
				if (EditorIcons::MenuItem(EditorIcon::ActionPaste, "Paste", "Ctrl+V", false, false))
				{
				}
				if (EditorIcons::MenuItem(EditorIcon::ActionDuplicate, "Duplicate", "Ctrl+D", false, false))
				{
				}
				ImGui::Separator();
				if (EditorIcons::MenuItem(EditorIcon::ActionDelete, "Delete", "Del", false, false))
				{
				}
				ImGui::EndMenu();
			}

			if (ImGui::BeginMenu("View"))
			{
				if (EditorIcons::MenuItem(EditorIcon::PanelAnimationEditor, "Animation Editor", nullptr,
				                          m_AnimationEditorPanel.IsOpen()))
					m_AnimationEditorPanel.SetOpen(!m_AnimationEditorPanel.IsOpen());

				if (EditorIcons::MenuItem(EditorIcon::ComponentAiStateMachine, "AI Editor", nullptr,
				                          m_AIEditorPanel.IsOpen()))
					m_AIEditorPanel.SetOpen(!m_AIEditorPanel.IsOpen());

				if (EditorIcons::MenuItem(EditorIcon::PanelConsole, "Console", nullptr, m_ShowConsolePanel))
					m_ShowConsolePanel = !m_ShowConsolePanel;

				if (EditorIcons::MenuItem(EditorIcon::PanelDebug, "Debug", nullptr, m_ShowDebugWindow))
					m_ShowDebugWindow = !m_ShowDebugWindow;

				if (EditorIcons::MenuItem(EditorIcon::ActionWireframe, "Show Wireframe"))
				{
					/*m_ShowWireframe = !m_ShowWireframe;
					Renderer3D::SetShowWireframe(m_ShowWireframe);*/
				}
				ImGui::EndMenu();
			}

			if (ImGui::BeginMenu("Debug"))
			{
				if (EditorIcons::MenuItem(EditorIcon::ActionReload, "Reload C# assemblies", "",
				                          false, m_SceneState == SceneState::Edit))
				{
					ScriptEngine::ReloadAssembly();
				}

				if (EditorIcons::MenuItem(EditorIcon::Shader, "Recompile shaders", "",
				                          false, m_SceneState == SceneState::Edit))
				{
					Renderer::RecompileShaders();
				}

				ImGui::EndMenu();
			}

			ImGui::EndMenuBar();
		}
	}

	void EditorLayer::ApplyPendingWindowRects()
	{
		if (m_PendingWindowRects.empty())
			return;

		for (const PendingWindowRect& rect : m_PendingWindowRects)
		{
			if (rect.Title.empty() || rect.Size.x <= 0.0f || rect.Size.y <= 0.0f)
				continue;
			if (ImGui::FindWindowByName(rect.Title.c_str()) == nullptr)
				continue;

			ImGui::SetWindowPos(rect.Title.c_str(), ImVec2(rect.Position.x, rect.Position.y));
			ImGui::SetWindowSize(rect.Title.c_str(), ImVec2(rect.Size.x, rect.Size.y));
		}

		m_PendingWindowRects.clear();
	}

	void EditorLayer::Undo()
	{
		m_UndoRedo.Undo();
		RefreshSelectionAfterHistoryChange();
	}

	void EditorLayer::Redo()
	{
		m_UndoRedo.Redo();
		RefreshSelectionAfterHistoryChange();
	}

	void EditorLayer::RefreshSelectionAfterHistoryChange()
	{
		const Entity selected = m_HierarchyPanel.GetSelectedEntity();
		if (selected && m_ActiveScene && !m_ActiveScene->IsEntityValid(selected))
			m_HierarchyPanel.SetSelectedEntity({});

		/// Undo/redo can destroy the hovered entity without going through the
		/// hierarchy's deletion callback, so its handle has to be invalidated here.
		if (m_HoveredEntity && m_ActiveScene && !m_ActiveScene->IsEntityValid(m_HoveredEntity))
		{
            ResetHoveredEntity();
		}
	}

	void EditorLayer::DrawDebugWindow() const
	{
		KBR_TRACY_FUNCTION();

		ImGui::Begin("Debug");

		ImGui::Text("Time: %.2f seconds", m_Time);
		ImGui::Text("FPS: %.2f", m_Fps);

		ImGui::SeparatorText("GPU Timings");
		const GPUTimings gpuTimings = Renderer::GetLatestGPUTimings();
		if (gpuTimings.IsValid)
		{
			ImGui::Text("Frame: %.3f ms", gpuTimings.FrameMilliseconds);
			ImGui::Text("Depth Pre-Pass: %.3f ms", gpuTimings.DepthPrePassMilliseconds);
			ImGui::Text("Shadow: %.3f ms", gpuTimings.ShadowPassMilliseconds);
			ImGui::Text("OmniShadow: %.3f ms", gpuTimings.OmniShadowPassMilliseconds);
			ImGui::Text("Light Culling: %.3f ms", gpuTimings.LightCullingPassMilliseconds);
			ImGui::Text("Opaque: %.3f ms", gpuTimings.OpaquePassMilliseconds);
			ImGui::Text("Grass: %.3f ms", gpuTimings.GrassPassMilliseconds);
			ImGui::Text("Particles Simulate: %.3f ms", gpuTimings.ParticlesSimulateMilliseconds);
			ImGui::Text("Particles Draw: %.3f ms", gpuTimings.ParticlesDrawMilliseconds);
			ImGui::Text("Transparent: %.3f ms", gpuTimings.TransparentPassMilliseconds);
			ImGui::Text("Transparency Resolve: %.3f ms", gpuTimings.TransparencyResolvePassMilliseconds);
			ImGui::Text("Bloom: %.3f ms", gpuTimings.BloomPassMilliseconds);
			ImGui::Text("Ambient Occlusion: %.3f ms", gpuTimings.AmbientOcclusionPassMilliseconds);
			ImGui::Text("Antialiasing: %.3f ms", gpuTimings.AntialiasingPassMilliseconds);
			ImGui::Text("Tonemapping: %.3f ms", gpuTimings.TonemappingPassMilliseconds);
			ImGui::Text("Upscaling: %.3f ms", gpuTimings.UpscalingPassMilliseconds);
			ImGui::Text("Game UI: %.3f ms", gpuTimings.GameUIPassMilliseconds);
		}
		else
		{
			ImGui::Text("GPU timings: unavailable");
		}

		ImGui::SeparatorText("Renderer Statistics");
		const RenderStatistics renderStatistics = Renderer::GetLatestRenderStatistics();
		if (renderStatistics.IsValid)
		{
			ImGui::Text("Rendered objects: %u", renderStatistics.RenderObjectCount);
			ImGui::Text("Unique materials: %u", renderStatistics.UniqueMaterialCount);
			ImGui::Text("Vertices: %u", renderStatistics.VertexCount);
			ImGui::Text("Indices: %u", renderStatistics.IndexCount);
			ImGui::Text("Faces: %u", renderStatistics.FaceCount);
			ImGui::Text("Debug line vertices: %u", renderStatistics.ColliderLineVertexCount);
			ImGui::Text("Omnishadow candidate count: %u", renderStatistics.PointShadowCandidateCount);
			ImGui::Text("Omnishadow caster count: %u", renderStatistics.PointShadowCasterCount);
		}
		else
		{
			ImGui::Text("Render statistics: unavailable");
		}

		ImGui::SeparatorText("Pipeline Statistics");
		const PipelineStatistics pipelineStatistics = Renderer::GetLatestPipelineStatistics();
		if (true /*pipelineStatistics.IsValid*/)
		{
			ImGui::Text("Input Assembly Vertices: %llu", static_cast<uint64_t>(pipelineStatistics.InputAssemblyVertices));
			ImGui::Text("Input Assembly Primitives: %llu", static_cast<uint64_t>(pipelineStatistics.InputAssemblyPrimitives));
			ImGui::Text("Vertex Shader Invocations: %llu", static_cast<uint64_t>(pipelineStatistics.VertexShaderInvocations));
			ImGui::Text("Task Shader Invocations: %llu", static_cast<uint64_t>(pipelineStatistics.TaskShaderInvocations));
			ImGui::Text("Mesh Shader Invocations: %llu", static_cast<uint64_t>(pipelineStatistics.MeshShaderInvocations));
			ImGui::Text("Fragment Shader Invocations: %llu", static_cast<uint64_t>(pipelineStatistics.FragmentShaderInvocations));
		}
		else
		{
			ImGui::Text("Pipeline statistics: unavailable");
		}

		ImGui::Separator();

		ImGui::Text("EditorCamera");
		const auto &camPos = m_EditorCamera->GetPosition();
		ImGui::Text("Position: (%.2f, %.2f, %.2f)", camPos.x, camPos.y, camPos.z);
		ImGui::Text("Rotation: (Pitch: %.2f, Yaw: %.2f)", m_EditorCamera->GetPitch(), m_EditorCamera->GetYaw());
		ImGui::Text("Distance: %.2f", m_EditorCamera->GetDistance());

		float nearClip = m_EditorCamera->GetNearClip();
		if (ImGui::DragFloat("Near clip", &nearClip, 0.1f, 0.01f, 100.0f))
		{
			m_EditorCamera->SetNearClip(nearClip);
		}

		float farClip = m_EditorCamera->GetFarClip();
		if (ImGui::DragFloat("Far clip", &farClip, 1.0f, 1.0f))
		{
			m_EditorCamera->SetFarClip(farClip);
		}

		float moveSpeed = m_EditorCamera->GetMoveSpeed();
		if (ImGui::DragFloat("Camera speed", &moveSpeed, 0.1f, 0.1f, 100.0f))
		{
			m_EditorCamera->SetMoveSpeed(moveSpeed);
		}

		glm::vec3 focalPoint = m_EditorCamera->GetFocalPoint();
		ImGui::DragFloat3("Focal point", glm::value_ptr(focalPoint), 0.1f, 0.0f, 0.0f, "%.3f", ImGuiSliderFlags_NoInput);

		ImGui::Separator();

		const std::string activeGizmoTypeString = GetActiveGizmoTypeString();
		ImGui::Text("Gizmo Type: %s", activeGizmoTypeString.c_str());
        ImGui::Text("Viewport size: %.2f x %.2f", m_ViewportSize.x, m_ViewportSize.y);
		ImGui::Text("Viewport Focused: %s", m_ViewportFocused ? "Yes" : "No");
		ImGui::Text("Viewport Hovered: %s", m_ViewportHovered ? "Yes" : "No");
		ImGui::Text("ImGui Capturing Input: %s", m_DoesImGuiWantInput ? "Yes" : "No");
        const glm::vec2 renderImageSize = Renderer::GetRenderImageSize();
        ImGui::Text("Render image size: %.2f x %.2f", renderImageSize.x, renderImageSize.y);

		std::string hoveredEntityName = "None";
		if (m_HoveredEntity && m_ActiveScene && m_ActiveScene->IsEntityValid(m_HoveredEntity))
		{
			hoveredEntityName = m_HoveredEntity.GetComponent<TagComponent>().Tag;
		}
		ImGui::Text("Hovered entity: %s", hoveredEntityName.c_str());

		ImGui::Separator();

		ImGui::Text("Frustum culling");

		ImGui::Checkbox("Use Frustum Culling", &Renderer::GetUseFrustumCulling());
		ImGui::Checkbox("Freeze Frustum", &Renderer::GetFreezeFrustum());
		ImGui::Text("All objects: %u", Renderer::GetAllObjectCount());
		ImGui::Text("Visible objects: %u", Renderer::GetVisibleObjectCount());
		ImGui::Text("Culled objects: %u", Renderer::GetCulledObjectCount());

		ImGui::Separator();

		// Light controls
		/*ImGui::Text("Light directions");
		ImGui::DragFloat3("Light 1 Direction", glm::value_ptr(m_UniformDataParams.lights[0]), 0.1f);
		ImGui::Text("Light 2: (%.2f, %.2f, %.2f)", m_UniformDataParams.lights[1].x, m_UniformDataParams.lights[1].y, m_UniformDataParams.lights[1].z);
		ImGui::Text("Light 2: (%.2f, %.2f, %.2f)", m_UniformDataParams.lights[2].x, m_UniformDataParams.lights[2].y, m_UniformDataParams.lights[2].z);
		ImGui::DragFloat3("Light 4 Direction", glm::value_ptr(m_UniformDataParams.lights[3]), 0.1f);*/
		ImGui::Text("Lighting settings");
		ImGui::DragFloat("Exposure (EV100)", &Renderer::GetExposureEV100(), 0.1f, -10.0f, 30.0f);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("15 = sunny 16, 8 = typical indoor, 6 = dim/night scene");
		ImGui::DragFloat("Exposure Compensation", &Renderer::GetExposureCompensation(), 0.1f, -10.0f, 10.0f);
		ImGui::Text("Exposure scale: %.6g", Renderer::GetExposure());
		ImGui::TextDisabled("Output transfer: exact sRGB (not adjustable)");
		// ImGui::DragFloat3("Ambient Light Color", glm::value_ptr(m_SceneUniformData.ambientLightColor), 0.01f, 0.0f, 1.0f);

		ImGui::Separator();

		// Display shadow map
		ImGui::Text("Shadow Map");
		static int shadowMapCascadeIndex = 0;
		ImGui::DragInt("Shadow Map Cascade Index", &shadowMapCascadeIndex, 0.1f, 0, static_cast<int>(Renderer::GetShadowMapCascadeCount()) - 1);
		const auto shadowMapImage = Renderer::GetShadowMapDepthImageID(shadowMapCascadeIndex);
		ImGui::Image(shadowMapImage, ImVec2(256.0f, 256.0f));

		/*const glm::vec3 lightPosForShadowMapCalculation = Renderer::GetLightPositionForShadowMapCalculation();
		ImGui::Text("Light position for shadow map calculation:");
		ImGui::Text("(%.2f, %.2f, %.2f)",
					lightPosForShadowMapCalculation.x,
					lightPosForShadowMapCalculation.y,
					lightPosForShadowMapCalculation.z);*/

		ImGui::Text("Depth Bias");
		auto &[ConstantFactor, SlopeFactor, Clamp] = Renderer::GetShadowMapDepthBiasSettings();
		ImGui::DragFloat("Constant Factor", &ConstantFactor, 0.001f, 0.0f, 5.0f);
		ImGui::DragFloat("Clamp", &Clamp, 0.001f, 0.0f, 1.0f);
		ImGui::DragFloat("Slope Factor", &SlopeFactor, 0.01f, 0.0f, 10.0f);
	    
	    ImGui::SeparatorText("Point Light Shadows");
	    const bool pointShadowSupported = Renderer::IsPointShadowSupported();
	    ImGui::BeginDisabled(!pointShadowSupported);
	    ImGui::Checkbox("Enable point shadows", &Renderer::GetPointShadowsEnabled());

	    int maxCasters = static_cast<int>(Renderer::GetMaxPointShadowCasters());
	    if (ImGui::SliderInt("Max point shadow casters", &maxCasters, 0,
                             static_cast<int>(Renderer::GetPointShadowCasterCapacity())))
	    {
	        Renderer::GetMaxPointShadowCasters() = static_cast<uint32_t>(maxCasters);
	    }

	    ImGui::Checkbox("Wide PCF (3x3)", &Renderer::GetUseWidePointShadowPCF());

	    auto& pointBias = Renderer::GetPointShadowDepthBiasSettings();
	    ImGui::DragFloat("Point bias constant", &pointBias.ConstantFactor, 0.001f, 0.0f, 5.0f);
	    ImGui::DragFloat("Point bias clamp", &pointBias.Clamp, 0.001f, 0.0f, 1.0f);
	    ImGui::DragFloat("Point bias slope", &pointBias.SlopeFactor, 0.01f, 0.0f, 10.0f);

	    const RenderStatistics stats = Renderer::GetLatestRenderStatistics();
	    ImGui::Text("Candidates: %u", stats.PointShadowCandidateCount);
	    ImGui::Text("Active casters: %u", stats.PointShadowCasterCount);
	    ImGui::Text("Allocation: %u casters x 6 faces @ %u x %u",
                    Renderer::GetPointShadowCasterCapacity(),
                    Renderer::GetPointShadowResolution(),
                    Renderer::GetPointShadowResolution());

	    if (pointShadowSupported)
	    {
	        static int previewSlot = 0;
	        static int previewFace = 0;
	        ImGui::SliderInt("Preview slot", &previewSlot, 0,
                             static_cast<int>(Renderer::GetPointShadowCasterCapacity()) - 1);
	        ImGui::SliderInt("Preview face", &previewFace, 0, 5);
	        ImGui::Image(Renderer::GetPointShadowDepthImageID(
                             static_cast<uint32_t>(previewSlot),
                             static_cast<uint32_t>(previewFace)),
                         ImVec2(256.0f, 256.0f));
		}
		ImGui::EndDisabled();
		if (!pointShadowSupported)
			ImGui::TextDisabled("Point shadows require cube-array image support.");

		ImGui::Separator();

		ImGui::Text("Font Atlas");
		const uint64_t fontAtlasTextureID = VulkanContext::Get().GetImGuiRendererID(m_BasicFont->GetAtlasTexture());
		ImGui::Image(fontAtlasTextureID, ImVec2{256, 256}, ImVec2{0, 1}, ImVec2{1, 0});

		ImGui::Separator();

		// Scene settings
		ImGui::Text("Settings");
		ImGui::Checkbox("Display Skybox", &Renderer::GetDisplaySkybox());
		ImGui::Checkbox("Display normals", &Renderer::GetDisplayDebugNormals());
		ImGui::Checkbox("Display grass LOD colors", &Renderer::GetDisplayGrassLODColoring());
		ImGui::Checkbox("Display physics colliders", &Renderer::GetDisplayPhysicsColliders());
		ImGui::Checkbox("Display mesh AABBs", &Renderer::GetDisplayMeshAABBs());
		ImGui::Checkbox("Display AI perception", &Renderer::GetDisplayAIPerception());

		bool &useRayQueryBasedShadows = Renderer::GetUseRayQueryBasedShadows();
		ImGui::BeginDisabled(!Renderer::IsRayTracingSupported());
		ImGui::Checkbox("Ray query based shadows", &useRayQueryBasedShadows);
		ImGui::EndDisabled();
		if (useRayQueryBasedShadows)
		{
			ImGui::Indent();
			ImGui::Checkbox("Ray query soft shadows", &Renderer::GetUseRayQueryBasedSoftShadows());
			ImGui::Checkbox("Ray query ambient occlusion", &Renderer::GetUseRayQueryAmbientOcclusion());
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
			{
				ImGui::SetTooltip("When enabled, the ray-query path computes AO and the GTAO compute pass is skipped.\n"
				                  "When disabled, the ray-query path samples GTAO and does not trace AO rays.");
			}
			ImGui::Unindent();
		}
		else
		{
			ImGui::Checkbox("Enable PCF", &Renderer::GetIsPCFEnabledForShadowMap());
		}

		UpscalerType upscalingMode = Renderer::GetUpscalingMode();
		const char *upscalingModeItems[] = {"Disabled", "FSR3"};
		if (ImGui::Combo("Upscaling mode", reinterpret_cast<int*>(&upscalingMode), upscalingModeItems, IM_ARRAYSIZE(upscalingModeItems)))
		{
            Renderer::SetUpscalingMode(static_cast<UpscalerType>(upscalingMode));
		}
        if (upscalingMode != UpscalerType::Native) 
		{
            ImGui::Indent();

            UpscalerQuality upscalingQuality = Renderer::GetUpscalingQuality();
            const char* upscalingModeQualityItems[] = { "Native AA", "Ultra Quality", "Quality", "Balanced", "Performance", "Ultra Performance" };
            if (ImGui::Combo("Quality",
                             reinterpret_cast<int*>(&upscalingQuality),
                             upscalingModeQualityItems,
                             IM_ARRAYSIZE(upscalingModeQualityItems))) {
                Renderer::SetUpscalingQuality(static_cast<UpscalerQuality>(upscalingQuality));
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                ImGui::SetTooltip("Native AA renders at the display resolution and uses FSR3's temporal\n"
                                  "anti-aliasing at 1.0x. The spatial anti-aliasing pass stays disabled.");
            }

			ImGui::Unindent();
        }
        /*if (upscalingMode == UpscalerType::FSR3) {
            ImGui::Indent();
            ImGui::Checkbox("Use FSR3 Auto Exposure", &Renderer::GetUseFSR3AutoExposure());
            ImGui::Unindent();
        }*/
	    
	    bool& useClusteredLighting = Renderer::GetUseClusteredLighting();
	    ImGui::Checkbox("Use Clustered Lighting (Forward+)", &useClusteredLighting);
	    if (useClusteredLighting)
	    {
	        // TODO: Show slices/tiles/capacity and occupancy
	    }

		bool& useGTAO = Renderer::GetUseGTAO();
		ImGui::Checkbox("Use GTAO", &useGTAO);
		if (Renderer::GetUseRayQueryAmbientOcclusion() && useRayQueryBasedShadows)
			ImGui::TextDisabled("GTAO compute is skipped while ray query AO is active.");
		if (useGTAO)
		{
			ImGui::Indent();

			ImGui::Checkbox("Blur GTAO image", &Renderer::GetUseBlurForGTAO());

			GTAOConstants &gtaoConstants = Renderer::GetGTAOConstants();
			ImGui::DragFloat("Radius", &gtaoConstants.radius, 0.01f, 0.01f, 10.0f);
			ImGui::DragFloat("Falloff", &gtaoConstants.falloff, 0.01f, 0.01f, 10.0f);
			ImGui::DragFloat("Sample Count", &gtaoConstants.sampleCount, 0.1f, 1.0f, 16.0f);
			ImGui::DragFloat("Direction Count", &gtaoConstants.directionCount, 0.1f, 1.0f, 8.0f);

			ImGui::Unindent();
		}

		AntiAliasingMode &aaMode = Renderer::GetAntiAliasingMode();
		const char *aaModeItems[] = {"None", "FXAA", "SMAA"};
		if (ImGui::Combo("Anti-aliasing mode", reinterpret_cast<int *>(&aaMode), aaModeItems, IM_ARRAYSIZE(aaModeItems)))
		{
			Renderer::GetAntiAliasingMode() = static_cast<AntiAliasingMode>(aaMode);
		}

		TonemappingOperator &tonemappingOperator = Renderer::GetTonemappingOperator();
		const char *tonemappingOperatorItems[] = {"Uncharted 2", "Reinhard", "ACES", "ACES Fitted"};
		if (ImGui::Combo("Tonemapping operator", reinterpret_cast<int *>(&tonemappingOperator), tonemappingOperatorItems, IM_ARRAYSIZE(tonemappingOperatorItems)))
		{
			Renderer::GetTonemappingOperator() = static_cast<TonemappingOperator>(tonemappingOperator);
		}

		if (ImGui::CollapsingHeader("Bloom", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::Indent();

			ImGui::DragFloat("Bloom Intensity", &Renderer::GetBloomIntensity(), 0.01f, 0.0f, 1.0f);

			BloomMode &bloomMode = Renderer::GetBloomMode();
			const char *bloomModeItems[] = {"Legacy", "Bright-pass prefilter"};
			if (ImGui::Combo("Bloom mode", reinterpret_cast<int *>(&bloomMode), bloomModeItems, IM_ARRAYSIZE(bloomModeItems)))
			{
				Renderer::GetBloomMode() = static_cast<BloomMode>(bloomMode);
			}

			if (Renderer::GetBloomMode() == BloomMode::BrightPassPrefilter)
			{
				ImGui::DragFloat("Bloom Threshold", &Renderer::GetBloomThreshold(), 0.01f, 0.0f, 20.0f);
				ImGui::DragFloat("Bloom Knee", &Renderer::GetBloomKnee(), 0.005f, 0.0f, 5.0f);
				ImGui::DragFloat("Max Bloom Brightness", &Renderer::GetBloomMaxBrightness(), 0.5f, 0.0f);
			}

			ImGui::Unindent();
		}

		ImGui::SeparatorText("Descriptor Allocators");
		if (const std::vector<DescriptorAllocatorStats> descriptorStats = Renderer::GetDescriptorAllocatorStats(); descriptorStats.empty())
		{
			ImGui::Text("Descriptor allocator usage: unavailable");
		}
		else if (ImGui::BeginTable("DescriptorAllocatorUsage",
								   4,
								   ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
									   ImGuiTableFlags_BordersInnerH))
		{
			ImGui::TableSetupColumn("Allocator");
			ImGui::TableSetupColumn("Backend");
			ImGui::TableSetupColumn("Used / Capacity");
			ImGui::TableSetupColumn("Peak");
			ImGui::TableHeadersRow();

			for (const DescriptorAllocatorStats& usage : descriptorStats)
			{
				ImGui::TableNextRow();

				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(usage.Name.c_str());

				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(usage.UsesDescriptorBuffers ? "Descriptor buffer" : "Traditional pool");

				ImGui::TableSetColumnIndex(2);
				if (usage.UsesDescriptorBuffers && usage.CapacityBytes > 0)
				{
					const double usedKb = static_cast<double>(usage.UsedBytes) / 1024.0;
					const double capacityKb = static_cast<double>(usage.CapacityBytes) / 1024.0;
					const double percent = capacityKb > 0.0 ? (usedKb / capacityKb) * 100.0 : 0.0;
					ImGui::Text("%.1f / %.1f KB (%.0f%%)", usedKb, capacityKb, percent);
				}
				else
				{
					ImGui::TextUnformatted("-");
				}

				ImGui::TableSetColumnIndex(3);
				if (usage.UsesDescriptorBuffers && usage.CapacityBytes > 0)
					ImGui::Text("%.1f KB", static_cast<double>(usage.PeakBytes) / 1024.0);
				else
					ImGui::TextUnformatted("-");
			}

			ImGui::EndTable();
		}

		ImGui::Separator();
	    
	    if (ImGui::CollapsingHeader("Virtual buffer pool"))
	    {
	        static std::string cachedStats;
	        static int lastRefreshFrame = -(1 << 20);

	        const int frameCount = ImGui::GetFrameCount();
	        if (ImGui::Button("Refresh") || frameCount - lastRefreshFrame > 120)
	        {
	            cachedStats = VulkanContext::Get().GetVirtualBufferPool().BuildStatsString();
	            lastRefreshFrame = frameCount;
	        }

	        ImGui::TextUnformatted(cachedStats.c_str());
	    }
	    
	    ImGui::Separator();

		const auto memoryBudgetInfo = VulkanContext::Get().GetMemoryBudgetInfo();

		auto convertedMemory = MemoryBudget::ConvertBytes(memoryBudgetInfo.DeviceMemoryTotalUsage);
		ImGui::Text("Total memory usage: %.2f %s", convertedMemory.data, convertedMemory.units.c_str());

		convertedMemory = MemoryBudget::ConvertBytes(memoryBudgetInfo.DeviceMemoryTotalBudget);
		ImGui::Text("Total memory budget: %.2f %s", convertedMemory.data, convertedMemory.units.c_str());
		if (ImGui::CollapsingHeader("Detailed Memory Usage"))
		{
			ImGui::Indent();

			for (uint32_t i = 0; i < static_cast<uint32_t>(memoryBudgetInfo.DeviceMemoryHeapCount); i++)
			{
				std::string header = "Memory Heap Index: " + std::to_string(i);
				if (ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
				{
					convertedMemory = MemoryBudget::ConvertBytes(memoryBudgetInfo.MemoryBudgetProps.heapUsage[i]);
					ImGui::Text("Usage: %.2f %s", convertedMemory.data, convertedMemory.units.c_str());

					convertedMemory = MemoryBudget::ConvertBytes(memoryBudgetInfo.MemoryBudgetProps.heapBudget[i]);
					ImGui::Text("Budget: %.2f %s", convertedMemory.data, convertedMemory.units.c_str());
					ImGui::Text("Heap Flag: %s", MemoryBudget::ReadMemoryHeapFlags(memoryBudgetInfo.DeviceMemoryProps.memoryHeaps[i].flags).c_str());
				}
			}

			ImGui::Unindent();
		}

		ImGui::End();
	}

	bool EditorLayer::ComputeSceneBounds(AABB& outBounds) const
	{
		if (!m_ActiveScene)
			return false;

		m_ActiveScene->CalculateEntityTransforms();

		bool hasBounds = false;
		glm::vec3 minimum(std::numeric_limits<float>::max());
		glm::vec3 maximum(std::numeric_limits<float>::lowest());

		const auto expand = [&](const AABB& localBounds, const glm::mat4& worldTransform)
		{
			const glm::vec3& localMin = localBounds.Min;
			const glm::vec3& localMax = localBounds.Max;
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 localPoint{
					(corner & 1) ? localMax.x : localMin.x,
					(corner & 2) ? localMax.y : localMin.y,
					(corner & 4) ? localMax.z : localMin.z,
				};
				const glm::vec3 worldPoint = glm::vec3(worldTransform * glm::vec4(localPoint, 1.0f));
				minimum = glm::min(minimum, worldPoint);
				maximum = glm::max(maximum, worldPoint);
				hasBounds = true;
			}
		};

		const auto& registry = m_ActiveScene->GetRegistry();
		registry.view<TransformComponent, StaticMeshComponent>().each(
			[&](const TransformComponent& transform, const StaticMeshComponent& component)
			{
				if (component.StaticMesh)
					expand(component.StaticMesh->GetBoundingBox(), transform.WorldTransform);
				else
					expand(AABB(glm::vec3(transform.WorldTransform[3]), 0.5f), glm::mat4(1.0f));
			});
		registry.view<TransformComponent, SkinnedMeshComponent>().each(
			[&](const TransformComponent& transform, const SkinnedMeshComponent& component)
			{
				if (component.Mesh)
					expand(component.Mesh->GetBoundingBox(), transform.WorldTransform);
				else
					expand(AABB(glm::vec3(transform.WorldTransform[3]), 0.5f), glm::mat4(1.0f));
			});

		if (!hasBounds)
		{
			// Prefab-only or procedural scenes may not expose a resolved mesh
			// asset, fall back to the authored entity positions so camera
			// framing still has a useful pivot.
			registry.view<TransformComponent>().each(
				[&](const TransformComponent& transform)
				{
					expand(AABB(glm::vec3(transform.WorldTransform[3]), 0.5f), glm::mat4(1.0f));
				});
		}

		if (!hasBounds)
			return false;

		outBounds = AABB(minimum, maximum);
		return true;
	}

	void EditorLayer::CalculateEntityTransform(const Entity &entity) const
	{
		KBR_TRACY_FUNCTION();

		if (entity.HasComponent<RigidBody3DComponent>())
			entity.GetComponent<RigidBody3DComponent>().NeedsTransformSync = true;
		m_ActiveScene->CalculateEntityTransform(entity);
	}

	bool EditorLayer::OnKeyTyped(const KeyTypedEvent &event)
	{
		if (m_SceneState != SceneState::Play)
			return false;

		if (!m_ViewportFocused || m_DoesImGuiWantInput)
			return false;

		const int codepoint = event.GetKeyCode();
		if (codepoint >= 32 && codepoint < 127)
			m_UITypedCharacters.push_back(static_cast<char>(codepoint));

		return false;
	}

	void EditorLayer::FeedUIInput()
	{
	    KBR_TRACY_FUNCTION();
	    
		if (!m_ActiveScene)
			return;

		UIInputState input{};

		const glm::vec2 outputSize = Renderer::GetOutputImageSize();
		const glm::vec2 viewportSize = m_ViewportBounds[1] - m_ViewportBounds[0];
		const glm::vec2 scale = (viewportSize.x > 1.0f && viewportSize.y > 1.0f)
		                            ? glm::vec2(outputSize.x / viewportSize.x, outputSize.y / viewportSize.y)
		                            : glm::vec2(1.0f);

		const glm::vec2 local = (Input::GetMousePosition() - glm::vec2(m_ViewportBounds[0].x, m_ViewportBounds[0].y)) * scale;
		input.MousePosition = local;
		input.MouseInsideViewport = m_ViewportHovered && !m_ViewportOverlayHovered &&
		                           local.x >= 0.0f && local.y >= 0.0f &&
		                           local.x <= outputSize.x && local.y <= outputSize.y;
		input.LeftDown = Input::IsMouseButtonDown(Mouse::ButtonLeft);
		input.RightDown = Input::IsMouseButtonDown(Mouse::ButtonRight);

		// Buffered edges so a press+release between two polls still clicks.
		input.LeftPressed = m_UIInputLeftPressed;
		input.LeftReleased = m_UIInputLeftReleased;
		m_UIInputLeftPressed = false;
		m_UIInputLeftReleased = false;

		input.TypedCharacters = std::move(m_UITypedCharacters);
		m_UITypedCharacters.clear();

		input.Backspace = m_UIInputBackspace;
		input.Enter = m_UIInputEnter;
		input.Tab = m_UIInputTab;
		input.Escape = m_UIInputEscape;
		m_UIInputBackspace = false;
		m_UIInputEnter = false;
		m_UIInputTab = false;
		m_UIInputEscape = false;

		m_ActiveScene->SetUIInput(input);
	}

	bool EditorLayer::OnKeyPressed(const KeyPressedEvent &event)
	{
		/// Game UI text input runs before the editor shortcut gate so key repeat
		/// reaches text fields while the viewport owns the keyboard.
		if (m_SceneState == SceneState::Play && m_ViewportFocused && !m_DoesImGuiWantInput)
		{
			switch (event.GetKeyCode())
			{
			case Key::Backspace: m_UIInputBackspace = true; break;
			case Key::Enter:
			case Key::KPEnter: m_UIInputEnter = true; break;
			case Key::Tab: m_UIInputTab = true; break;
			case Key::Escape: m_UIInputEscape = true; break;
			default: break;
			}
		}

		/// Shortcuts
		if (event.GetRepeatCount() > 0)
			return false;

		const bool ctrl = Input::IsKeyDown(Key::LeftControl) || Input::IsKeyDown(Key::RightControl);
		const bool shift = Input::IsKeyDown(Key::LeftShift) || Input::IsKeyDown(Key::RightShift);

		const bool isInputCaptured = ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive();
        const bool isInEditMode = m_SceneState == SceneState::Edit;

		switch (event.GetKeyCode())
		{
		case Key::S:
			if (ctrl && shift)
			{
				SaveSceneAs();
			}
			else if (ctrl)
			{
				if (m_AIEditorPanel.IsFocused())
					m_AIEditorPanel.SaveActiveTab();
				else
					SaveScene();
			}
			break;
		case Key::N:
			if (ctrl && shift)
			{
				NewProject();
			}
			else if (ctrl)
			{
				NewScene();
			}
			break;
		case Key::O:
			if (ctrl && shift)
			{
				RequestOpenProject();
			}
			else if (ctrl)
			{
				LoadScene();
			}
			break;
		case Key::Z:
			if (ctrl && isInEditMode && !isInputCaptured)
			{
				if (m_AIEditorPanel.IsFocused())
				{
					if (shift)
						m_AIEditorPanel.RedoActiveTab();
					else
						m_AIEditorPanel.UndoActiveTab();
				}
				else
				{
					Undo();
				}
			}
			break;
		case Key::Y:
			if (ctrl && isInEditMode && !isInputCaptured)
			{
				if (m_AIEditorPanel.IsFocused())
					m_AIEditorPanel.RedoActiveTab();
				else
					Redo();
			}
			break;

		case Key::F11:
			if (!isInputCaptured)
			{
				m_ViewportFullscreen = !m_ViewportFullscreen;
			}
			break;

			/// Gizmos
		case Key::Q: 
		    if (!isInputCaptured)
		    {
			    m_GizmoType = GizmoType::None;
		    }
			break;
		case Key::W:
            if (!isInputCaptured)
            {
			    m_GizmoType = GizmoType::Translate;
            }
            break;
		case Key::E:
            if (!isInputCaptured)
            {
			    m_GizmoType = GizmoType::Scale;
            }
            break;
		case Key::R:
            if (!isInputCaptured)
            {
			    m_GizmoType = GizmoType::Rotate;
            }
            break;
		case Key::F:
		{
			if (const Entity &entity = m_HierarchyPanel.GetSelectedEntity())
			{
				m_EditorCamera->Focus(entity.GetComponent<TransformComponent>().Translation);
			}
			break;
		}
		default:
			break;
		}

		return false;
	}

	bool EditorLayer::OnMouseButtonPressed(const MouseButtonPressedEvent &event)
	{
		if (event.GetButton() == Mouse::ButtonLeft)
			m_UIInputLeftPressed = true;

		/// Handle mouse picking
		/// Only select the entity if we are not using the gizmos or the camera
		/// TODO: Check if isViewportHovered is needed, Application::BlockEvents should prevent this from firing
		if (event.GetButton() == Mouse::ButtonLeft && !ImGuizmo::IsOver() && !Input::IsKeyDown(Key::LeftAlt) &&
			m_ViewportHovered && !m_ViewportOverlayHovered)
		{
			if (m_HoveredEntity && m_ActiveScene && m_ActiveScene->IsEntityValid(m_HoveredEntity))
				m_HierarchyPanel.SetSelectedEntity(m_HoveredEntity);
			else
				m_HierarchyPanel.SetSelectedEntity({});
		}
		return false;
	}

	bool EditorLayer::OnMouseButtonReleased(const MouseButtonReleasedEvent &event)
	{
		if (event.GetButton() == Mouse::ButtonLeft)
			m_UIInputLeftReleased = true;

		return false;
	}

	bool EditorLayer::OnWindowDrop([[maybe_unused]] const WindowDropEvent &event)
	{
		/// TODO: Implement file dropping to load scenes or import models
		throw std::logic_error("Not implemented");
	}

	std::string EditorLayer::GetActiveGizmoTypeString() const
	{
		switch (m_GizmoType)
		{
		case GizmoType::None:
			return "None";
		case GizmoType::Translate:
			return "Translate";
		case GizmoType::Rotate:
			return "Rotate";
		case GizmoType::Scale:
			return "Scale";
		}

		KBRAssert(false, "Invalid gizmo type");
		return "";
	}

	bool EditorLayer::DoesImGuiWantInput()
	{
		// Check if any ImGui item is actively being interacted with
		return ImGui::IsAnyItemActive() || ImGui::IsAnyItemFocused();
	}

    std::filesystem::path EditorLayer::LookForNameForNewScene(const std::filesystem::path& startingPath, const std::string& defaultName)
    {
        const std::filesystem::path defaultPath = startingPath / defaultName;
        if (!std::filesystem::exists(defaultPath))
        {
            return defaultPath;
        }

        // If the default name is taken, try to find a unique name
        int counter = 1;
        while (true)
        {
            const std::filesystem::path newPath = startingPath / (defaultName + std::to_string(counter));
            if (!std::filesystem::exists(newPath))
            {
                return newPath;
            }
            counter++;
        }
    }

    void EditorLayer::ResetHoveredEntity()
    {
        m_HoveredEntity = {};
        m_HoveredEntityDeletedLastFrame = true;
    }
}
