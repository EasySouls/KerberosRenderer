#pragma once

#include "EditorWindow.hpp"
#include "Core/Core.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Entity.hpp"
#include "Renderer/Textures/Texture2D.hpp"
#include "Renderer/Material.hpp"
#include "Renderer/Mesh.hpp"
#include "Events/KeyPressedEvent.hpp"
#include "../Notification/NotificationManager.hpp"

#include <vector>
#include <functional>
#include <string>
#include <unordered_map>

namespace Kerberos
{
	class UndoRedoManager;

	class HierarchyPanel : public EditorWindow
	{
	public:
		HierarchyPanel() = default;
		explicit HierarchyPanel(const Ref<Scene>& context);
		~HierarchyPanel() override = default;

		void SetContext(const Ref<Scene>& context);

		/// Routes scene edits through the given history. Pass nullptr while the
		/// editor is running a runtime copy so edits are not recorded.
		void SetUndoRedoManager(UndoRedoManager* manager);

		void OnImGuiRender() override;
		void DrawComponents(Entity entity);

		Entity GetSelectedEntity() const { return m_SelectedEntity; }
		void SetSelectedEntity(Entity entity);

		void OnEvent(Event& event) override;

		void SetOnEntityDeleted(const std::function<void(Entity)>& callback);

		/**
		 * Called whenever the selected entity changes through user interaction or
		 * SetSelectedEntity(), so other panels can react to the new selection.
		 */
		void SetOnEntitySelected(const std::function<void(Entity)>& callback);

		/// Called when the inspector requests that an AI state tree asset be
		/// opened in the dedicated AI editor window.
		void SetOnOpenAIStateTree(const std::function<void(AssetHandle)>& callback);

		/// Called when the selected entity should be written as an authored
		/// prefab asset.
		void SetOnSaveEntityAsPrefab(const std::function<void(Entity)>& callback);
		/// Called when an authored prefab instance should overwrite its source.
		void SetOnApplyEntityToPrefab(const std::function<void(Entity)>& callback);
		/// Called when an authored prefab instance should be replaced by a fresh
		/// copy of its source asset.
		void SetOnRevertPrefabInstance(const std::function<void(Entity)>& callback);

		void AddComponentPopup(Entity entity);

	private:
		void DrawEntityNode(const Entity& entity);
		void DrawEntityNodeContextMenu(const Entity& entity, bool& entityDeleted);
		void DrawEntityNodeChildren(const Entity& entity);
		void QueueEntityDeletion(const Entity& entity);

		bool OnKeyPressed(const KeyPressedEvent& event);

		bool HandleHierarchyPanelDragAndDrop();

		void ExecuteCreateEntity(const std::string& name);

		/// Adds a UIElementComponent preconfigured for the requested element type.
		/// Returns false when the entity already has one.
		bool AddUIElementWithPreset(Entity entity, UIElementType type);
		void DrawUICanvasComponent(Entity entity);
		void DrawUIElementComponent(Entity entity);

		void DrawVec3Control(const std::string& label,
			UUID entityID,
			glm::vec3& values,
			float resetValue = 0.0f,
			float columnWidth = 80.0f,
			const std::function<void()>& onValueChanged = nullptr,
			const std::function<void(const glm::vec3&)>& onEditCommitted = nullptr);

		template<typename T>
		void AddComponentWithCheck(Entity entity)
		{
			if (entity.HasComponent<T>())
			{
				m_NotificationManager.AddNotification("Entity already has a " + std::string(typeid(T).name()) + " component!", Notification::Type::Warning);
				return;
			}

			entity.AddComponent<T>();
		}

	private:
		Ref<Scene> m_Context;

		Entity m_SelectedEntity;

		/// Set on mouse-down over an entity node and applied on mouse release.
		/// This keeps the inspector on the current entity while another entity is
		/// being dragged onto its script fields.
		Entity m_PendingSelectedEntity;

		/// Snapshot for undoable UI component edits, committed when the gesture ends.
		struct UIComponentEditState
		{
			UIElementComponent ElementBefore;
			UICanvasComponent CanvasBefore;
			UUID Entity = UUID::Invalid();
			bool ElementActive = false;
			bool CanvasActive = false;
			/// True when one of the component's own widgets edited the value
			/// during the current gesture, so no-op commands are not recorded.
			bool ElementDirty = false;
			bool CanvasDirty = false;
		};
		UIComponentEditState m_UIEdit;

		enum class PendingPrefabAction
		{
			None,
			Save,
			Apply,
			Revert
		};

		std::vector<Entity> m_DeletionQueue;
		PendingPrefabAction m_PendingPrefabAction = PendingPrefabAction::None;
		UUID m_PendingPrefabEntity = UUID::Invalid();
		std::function<void(Entity)> m_OnEntityDeleted;
		std::function<void(Entity)> m_OnEntitySelected;
		std::function<void(AssetHandle)> m_OnOpenAIStateTree;
		std::function<void(Entity)> m_OnSaveEntityAsPrefab;
		std::function<void(Entity)> m_OnApplyEntityToPrefab;
		std::function<void(Entity)> m_OnRevertPrefabInstance;

		UndoRedoManager* m_UndoRedo = nullptr;

		struct Vec3EditSnapshot
		{
			UUID EntityID = UUID::Invalid();
			glm::vec3 Value{ 0.0f };
		};

		/// Snapshot of a vector field taken when an ImGui drag starts, keyed by the
		/// widget ID so Position, Rotation, and Scale stay independent.
		std::unordered_map<unsigned int, Vec3EditSnapshot> m_Vec3EditSnapshots;

		std::string m_TagBeforeEdit;
		UUID m_TagEditEntity = UUID::Invalid();
		bool m_TagEditActive = false;

		// Examples
		Ref<Texture2D> m_WhiteTexture;

		Ref<Mesh> m_CubeMesh;
		Ref<Mesh> m_SphereMesh;

		Ref<Material> m_WhiteMaterial;

		NotificationManager m_NotificationManager;
	};
}