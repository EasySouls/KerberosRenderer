#pragma once

#include "Layer.hpp"
#include "Vulkan.hpp"

#include "Windows/AIEditorPanel.hpp"
#include "Windows/AnimationEditorPanel.hpp"
#include "Windows/AssetsPanel.hpp"
#include "Windows/HierarchyPanel.hpp"
#include "Windows/ConsolePanel.hpp"
#include "Windows/InspectorPanel.hpp"
#include "Undo/UndoRedoManager.hpp"

#include "Buffer.hpp"
#include "Core/Core.hpp"
#include "Core/UUID.hpp"
#include "Scene/Camera/Camera.hpp"
#include "Scene/Components.hpp"
#include "Events/MouseButtonPressedEvent.hpp"
#include "Events/MouseButtonReleasedEvent.hpp"
#include "Events/WindowDropEvent.hpp"
#include "Events/KeyTypedEvent.hpp"

#include <glm/glm.hpp>

#include <string>
#include <array>
#include <memory>
#include <filesystem>
#include <optional>
#include <vector>


namespace Kerberos
{
	struct AABB;

	namespace Automation
	{
		class BenchmarkController;
		class EditorAutomation;
	}

	class EditorLayer : public Layer
	{
	public:
		EditorLayer();
		~EditorLayer() override;
		void OnAttach() override;
		void OnDetach() override;

		void OnUpdate(float deltaTime) override;
		void OnEvent(Event& event) override;
		void OnImGuiRender() override;

	private:
		void OnScenePlay();
		void OnSceneSimulate();
		void OnSceneStop();

		void HandleDragAndDrop();
		void HandleMousePicking();

		void NewProject();
		void CreateProject(const std::filesystem::path& projectDirectory, const std::string& projectName);
		void OpenProject(const std::filesystem::path& filepath);
		[[nodiscard]] bool OpenProject();
		void RequestOpenProject();

		bool CanSaveScene();
		void SaveScene();
		void SaveSceneAs();

		void SaveEntityAsPrefab(Entity entity);
		void ApplyEntityToPrefab(Entity entity);
		void RevertPrefabInstance(Entity entity);


		/**
		 * Opens the file system dialog to select a scene file to open.
		 */
		void LoadScene();

		/**
		 * Loads a scene from the specified file path.
		 * @param filepath The path to the scene file to open.
		 */
		void OpenScene(const std::filesystem::path& filepath);
		void OpenScene(const Ref<Scene>& scene);
		void NewScene();

		void DrawViewport();
		void DrawViewportContent();
		void DrawFullscreenViewport();
		void DrawToolbar();
		void DrawMenuBar();
		void DrawDebugWindow() const;
		void ApplyPendingWindowRects();

		void CalculateEntityTransform(const Entity& entity) const;

		bool OnKeyPressed(const KeyPressedEvent& event);
		bool OnKeyTyped(const KeyTypedEvent& event);
		bool OnMouseButtonPressed(const MouseButtonPressedEvent& event);
		bool OnMouseButtonReleased(const MouseButtonReleasedEvent& event);
		bool OnWindowDrop(const WindowDropEvent& event);

		/// Builds this frame's game-UI input snapshot and hands it to the active scene.
		void FeedUIInput();
	    
	    /// Captures the transform of the gizmo entity before a manipulation starts,
	    /// so the whole drag is recorded as one undo command.
	    void BeginGizmoEdit(const Entity& entity);

	    /// Records the finished gizmo drag, if it actually changed the transform.
	    void CommitGizmoEdit();

		void Undo();
		void Redo();
		void RefreshSelectionAfterHistoryChange();

		std::string GetActiveGizmoTypeString() const;

		static bool DoesImGuiWantInput();

        static std::filesystem::path LookForNameForNewScene(const std::filesystem::path& startingPath, const std::string& defaultName);

		void ResetHoveredEntity();

		void WireAssetsPanel();

		/// Computes a world-space AABB covering the active scene's static and
		/// skinned meshes. Used by the automation camera framing commands.
		[[nodiscard]] bool ComputeSceneBounds(AABB& outBounds) const;

	private:
		friend class Automation::BenchmarkController;
		friend class Automation::EditorAutomation;

		float m_Time = 0.0f;
		float m_Fps = 0.0f;

		HierarchyPanel m_HierarchyPanel;
		Owner<AssetsPanel> m_AssetsPanel;
		ConsolePanel m_ConsolePanel;
		InspectorPanel m_InspectorPanel;
		AnimationEditorPanel m_AnimationEditorPanel;
		AIEditorPanel m_AIEditorPanel;

		NotificationManager m_NotificationManager;

		UndoRedoManager m_UndoRedo;

		Ref<Scene> m_ActiveScene;
		Ref<Scene> m_EditorScene;
		Ref<Scene> m_RuntimeScene;

		std::filesystem::path m_ActiveScenePath{};

		Entity m_CameraEntity;

		Entity m_HoveredEntity;
		bool m_HoveredEntityDeletedLastFrame = false;

		Ref<Font> m_BasicFont;

		enum class SceneState : uint8_t
		{
			Edit,
			Play,
			Simulate
		};
		SceneState m_SceneState = SceneState::Edit;
		bool m_IsEditorPaused = false;

		/// Dock layout presets that automation can request. The request is
		/// consumed inside the ImGui frame, before any panel begins.
		enum class DockLayoutPreset : uint8_t
		{
			Default,
			Screenshot
		};
		std::optional<DockLayoutPreset> m_PendingDockLayout;

		/// Floating-window geometry requests (material editor, AI editor).
		/// Applied after the panels are submitted so the next frame uses them.
		struct PendingWindowRect
		{
			std::string Title;
			glm::vec2 Position{ 0.0f };
			glm::vec2 Size{ 0.0f };
		};
		std::vector<PendingWindowRect> m_PendingWindowRects;

		bool m_ShowConsolePanel = true;
		bool m_ShowDebugWindow = true;

		bool m_ViewportFocused = false;
		bool m_ViewportHovered = false;
		bool m_ViewportFullscreen = false;
		bool m_FocusViewportRequested = false;
		/// True while the cursor is over the viewport overlay controls (e.g. the
		/// fullscreen button), so clicks there are not turned into scene picks or
		/// game-UI clicks.
		bool m_ViewportOverlayHovered = false;
		std::array<glm::vec2, 2> m_ViewportBounds{ glm::vec2(0.0f), glm::vec2(0.0f) };

		/// Buffered game-UI keyboard input for the current frame.
		std::string m_UITypedCharacters;
		bool m_UIInputBackspace = false;
		bool m_UIInputEnter = false;
		bool m_UIInputTab = false;
		bool m_UIInputEscape = false;

		/// Buffered left-button edges so a press+release between two polls is not
		/// lost by the polled UI input snapshot.
		bool m_UIInputLeftPressed = false;
		bool m_UIInputLeftReleased = false;

		bool m_DoesImGuiWantInput = false;

		// From ImGuizmo.h
		enum class GizmoType : std::uint16_t
		{
			None = 0,
			Translate = 7,
			Rotate = 896,
			Scale = 120
		};
		GizmoType m_GizmoType = GizmoType::None;

		/// Pre-drag transform of the entity being manipulated by the gizmo. Active
		/// spans the whole gesture so it becomes a single undo command.
		struct GizmoEditSnapshot
		{
			UUID EntityID = UUID::Invalid();
			TransformComponent Before;
			bool Active = false;
		};
		GizmoEditSnapshot m_GizmoEdit;

		bool m_IsFullScreenPersistent = true;

		Owner<Camera> m_EditorCamera = nullptr;
		// Size of the ImGui viewport.
		glm::vec2 m_ViewportSize{ 0.0f };

		/// When set, the scene/camera render at this size regardless of the ImGui
		/// viewport area. Used by automated benchmarks for a stable resolution.
		std::optional<glm::ivec2> m_RenderSizeOverride;
		bool m_AutomationInputLocked = false;

		Owner<Automation::BenchmarkController> m_BenchmarkController;
		Owner<Automation::EditorAutomation> m_EditorAutomation;
	};

}
