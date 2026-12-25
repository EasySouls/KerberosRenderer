# Editor system context

Applies to `KerberosEditor/Source/**`,
`KerberosEngine/Source/Editor*`, `KerberosEngine/Source/Application*`,
`KerberosEngine/Source/Project/**`, `KerberosEngine/Source/Scene/**`, and
`KerberosEngine/Source/Serialization/**`.

## Lifecycle and ownership

`Application` owns the GLFW window, layer stack, `VulkanContext`, main-thread
queue, GPU upload queue, frame loop, and the application-wide `AudioManager`.
`EditorLayer` owns editor-facing project/scene state, cameras, panels/windows,
viewport state, selection, and editor UI lifecycle. `Scene` owns an `AudioSystem`
that uses the application `AudioManager`; never create an audio device inside a
scene. See `KerberosEngine/Source/Audio/AGENTS.md` for the audio ownership,
voice, listener, and serialization contract.

The application loop polls events, updates layers, captures and builds the
scene `RenderPacket` on the main thread, hands it to `RenderThread`, builds
ImGui, then hands the finished draw data to the render thread. The render
thread records/submits the scene and owns main-swapchain acquire, composite,
submit, and present; main handles platform windows, swapchain recreation, and
frame-slot advancement.
`EditorLayer::OnAttach`, `OnUpdate`, `OnImGuiRender`, and event handlers are
the primary editor lifecycle points.

## Runtime automation

`Application` owns the optional `Automation::RemoteControlServer` when
`ApplicationSpecification::AutomationPort` is non-zero. The server binds to
`127.0.0.1`, transports newline-delimited JSON, and executes every handler on
the main thread through `Application::SubmitToMainThreadQueue`. It writes a
port file (`pid`, actual port, build, working directory) when listening and
removes it on stop. `KerberosEditorApplication.cpp` parses `--project`,
`--automation`, `--automation-port`, `--automation-port-file` and `--headless`;
automation launches require an explicit existing project and never fall back to
a file dialog or project creation.

Engine-level commands (`app.info`, `app.quit`, `app.fixed_timestep`,
`settings.*`, `profiler.snapshot`) live in
`KerberosEngine/Source/Automation/AutomationCommands.*`. Editor commands
(`scene.*`, `camera.*`, `viewport.*`, `benchmark.*`, `screenshot.*`, `window.*`,
`ui.*`, `entity.*`) live in
`KerberosEditor/Source/Automation/EditorAutomation.*`; it is a friend of
`EditorLayer` so it can reuse the real scene/camera/mode lifecycle rather than
duplicating it. Keep new command handlers on the main thread; a handler must not
assume it runs during idle time.

`screenshot.capture` has two sources: `viewport` synchronously reads
`Renderer::CaptureOutputImage` (the display-referred `FinalImage`, including the
game UI overlay) at the pinned output resolution, while `window` queues the next
swapchain composite through `VulkanContext::RequestWindowCapture`, includes the
editor ImGui overlay, and completes asynchronously on the render thread. Poll
`screenshot.status` for the window source. `ui.window_rect` only affects
floating windows and is applied after the panels are submitted, so scripts
should allow a frame before capturing. `ui.layout` and `ui.panel` rebuild the
dockspace or toggle the Debug/Console windows for reproducible figures; the
`Scripts/Thesis/Capture-Figures.ps1` driver uses this surface end to end.

`Automation::BenchmarkController` owns one benchmark run: it applies scene,
camera, settings, optional fixed delta time and optional render-size override,
waits `settleFrames`, discards `warmupFrames`, samples `sampleFrames` completed
frames through `Profiling::FrameMetrics`, writes per-frame CSV, aggregates
statistics, then restores the previous settings/fixed timestep/viewport
override. Settings are snapshotted before the run. During Sampling the editor
camera input and mouse picking are locked. Benchmark `mode` is edit, simulate
or play; Play requires a primary camera and camera overrides are ignored.

`EditorLayer::m_RenderSizeOverride` pins the logical render size independently
of the ImGui viewport area (used by `viewport.set`); the viewport image and
input mapping keep using the real viewport size. `EditorLayer::ComputeSceneBounds`
provides the mesh AABB used by `scene.bounds`, `camera.frame` and auto-framed
benchmark cameras.

Renderer settings exposed to automation are registered by
`RegisterRendererSettings` at the end of `Renderer::Init`. Add new settings
there (or in the owning subsystem) rather than inventing a second config path;
`settings.list` is the discovery surface for agents and the debug UI continues
to read the same globals.

Use `docs/Benchmarking.md` and the `kerberos-benchmark` skill for the driver,
config schema, metrics and validation. Never treat a Debug build as a
representative measurement.

The working directory is changed to the project directory before renderer and
shader initialization. Do not add path assumptions that bypass this project
root convention.

## Main-thread and UI rules

The Vulkan boundary and ImGui calls are main/render-thread operations.
Background work must enqueue application main-thread callbacks before mutating
editor state or invoking UI-dependent systems. GPU upload jobs are drained on
the render thread and propagate failures rather than silently succeeding.

Editor panels should not mutate collections while iterating them. For
filesystem-backed views such as `AssetsPanel`, defer refresh/navigation until
after the current ImGui loop and stack cleanup.

Preserve ImGui Begin/End, popup, ID, style-color, columns/table, and drag/drop
pairing rules. Give repeated controls stable `##` IDs and avoid duplicate
labels across windows. Authoring color pickers use
`Widgets/ColorWidgets` (`SrgbColorEdit3/4`); they display 0..255 via
`ImGuiColorEditFlags_Uint8` as a UI choice only while storing normalized sRGB
values. Do not treat picker values as linear; the renderer converts authored
sRGB at the GPU boundary, while native glTF factors remain linear. Single-type asset fields should use
`Widgets/AssetPicker` instead of custom button/drop-target pairs; it provides
the searchable asset list and keeps the matching asset-browser payload as a
drop target.

## Icon assets and EditorIcons

Editor-authored glyph icons live under `KerberosEditor/Assets/Editor/Icons` as
white-on-transparent PNGs (with SVG sources and `icons.json` beside them).
`KerberosEditor/Source/Widgets/EditorIcons` loads them through
`EnginePaths::Assets()/Editor/Icons` during `EditorLayer::OnAttach`, converts
them to ImGui texture IDs once, and releases them in `OnDetach`. Panels should
use its `Draw`/`ImageButton`/`Selectable`/`MenuItem` helpers (tinted from the
ImGui text color) instead of hard-coded placeholder text or per-panel texture
loads. `TextureImporter` flips raster sources vertically for the renderer, so
`EditorIcons` samples its textures with flipped V coordinates
(`uv0=(0,1)`, `uv1=(1,0)`) to display the authored top-down glyphs upright; keep
those flips inside the helpers rather than in each panel. Use `ForAssetType` for
asset rows and pickers. Add new glyphs to both the
PNG/SVG set and the `KBR_EDITOR_ICON_LIST` macro.

## Panels and integration

`EditorLayer` submits the single viewport-wide dockspace (`EditorDockSpace`,
internal ID `MyDockspace`) and its menu bar. Do not add another
viewport-wide dockspace from engine code (for example
`ImGui::DockSpaceOverViewport`): a second dockspace lets docked panels attach
to nodes outside the menu-bar host, which covers the menu bar. When no saved
layout contains the expected panels, `EditorLayer` builds one programmatically
(`BuildDefaultDockLayout`/`HasEditorDockLayout`) so panel placement does not
depend on `imgui.ini` contents.

Editor windows live mainly under
`KerberosEditor/Source/Windows`. Important integrations include:

- `AssetsPanel`: filesystem browser, previews, context menus, material editor,
  asset drag/drop, source import, and source-asset selection (single click).
  The material editor loads materials through the asset manager (authored
  `.kbrmat` sources are imported into cache artifacts) and edits texture slots
  with a filterable dropdown backed by `AssetManager::GetAssetsOfType`. It also
  edits the glTF alpha mode (`Opaque`/`Mask`/`Blend`) and shows `Alpha Cutoff`
  for masked materials; `Blend` opacity is the product of texture alpha and the
  albedo factor alpha. Saving
  writes handle-based texture slots to the source YAML, updates the already
  loaded material instance, and force-reimports the source so the cache artifact
  and future loads stay in sync.
- `HierarchyPanel`: entity selection, component add/remove, and component
  editing, including particle emitters and the animation components
  (skeletons, skinned meshes, joints, and animators). The `Grass` add-component
  submenu creates `GrassFieldComponent` and `GrassInteractorComponent`; the
  Grass Field inspector edits the ground source, heightmap/mesh handles, bake
  resolution, and blade/wind/interaction/LOD values, and marks the field dirty
  for rebake on commit or via `Rebake Now`. The Grass Interactor inspector edits
  radius/height/strength/affect-when-still plus the velocity source: the two
  checkboxes are mutually exclusive, the manual `Velocity` field is shown
  (disabled) while auto calculation is on, and rigidbody mode shows an entity
  picker for the body (empty = the interactor entity). Its window context menu
  also has a debug "Create Skinned Test Mesh" action that builds a procedural
  two-bone strip for validating the skinning path without imported glTF data.
  Static and skinned mesh `Cast Shadows` flags are honored by both the CSM and
  omni shadow passes.
  Entity rows only draw a tree expander when `HierarchyComponent::Children` is
  non-empty; the check reads the live hierarchy list per drawn row, so editor
  edits, undo/redo, prefab instantiation, and runtime spawning update it
  immediately without a rebuilt cache or a recursive scan. Children are walked
  from that live list instead of being copied through `Scene::GetChildren`, and
  stale child IDs are skipped.
  Single-asset component fields use the shared
  `KerberosEditor/Source/Widgets/AssetPicker` searchable dropdown, which keeps
  the matching asset-browser drag/drop payload working. The Animator component
  exposes skeleton-entity selection, clip add/remove/reorder-by-selection,
  active-clip selection, time, speed, playing, looping, and Play On Start
  controls plus a Stop button. Playback is evaluated by the scene-owned
  `AnimationRuntime` in Edit, Simulate, and Play, so toggling Playing or
  scrubbing Time previews the pose immediately unless the scene is paused. C# scripts control the same state
  through `Kerberos.Scene.AnimatorComponent` (`Play`, `Play(string)`, `Pause`,
  `Stop`, `CrossFade(int, float, bool)`, `CrossFade(string, float, bool)`,
  `CurrentTime`, `PlaybackSpeed`, `IsPlaying`, `IsLooping`, `PlayOnStart`,
  `ActiveClip`, `ClipCount`, and `GetClipDuration`). `Play`/`SetActiveClip` snap
  to the requested clip; `CrossFade` blends from the current pose over the given
  duration and can interrupt an in-flight fade from the current blended pose.
  A zero or negative fade duration snaps. Animation
  events are delivered to scripts through
  `Entity.OnAnimationEvent(AnimationEvent)` with Point/Begin/Tick/End phases;
  events dispatch on the animator entity in Play mode only, while Edit and
  Simulate clear pending events without invoking gameplay scripts. The Socket
  component attaches an entity to a named joint; its authored offset is edited
  in the hierarchy and scripts can attach newly spawned entities at runtime
  with `Entity.AttachToSocket(skeletonEntity, jointName, ...)` and detach with
  `Entity.DetachFromSocket()`. Sockets are derived from the authoritative
  skeleton pose. The runtime also publishes derived joint entity world
  transforms (never authored local TRS) so rigid attachments parented under
  joints follow the pose. Socket components are
  scene-serialized and copied with scenes; authored prefab templates do not
  carry them yet, so runtime-spawned attachments use the scripting API. The
  Ragdoll component exposes skeleton-entity selection, blend duration, joint
  radius scale, and Start In Ragdoll, shows the live state/physics weight in
  Play/Simulate, and provides an Enable/Disable Ragdoll button there. C# scripts
  use `Kerberos.Scene.RagdollComponent`
  (`EnableRagdoll`, `DisableRagdoll`, `IsRagdoll`, `State`, `BlendWeight`,
  `BlendDuration`, `StartInRagdoll`, and `JointRadiusScale`). The component is
  authored setup only; `Scene::RagdollSystem` owns the runtime bodies,
  constraints, offsets, and blend state. Authored prefab templates do not carry
  the Ragdoll component yet, so add it after instantiation or from C#.
  The AI components are added through the `AI` component submenu; the
  "AI Agent" entry creates the blackboard, state machine, controller, and
  perception together. The inspector binds a persistent `.kbrai` state tree
  asset through `AssetPicker` (editable in the AI editor) or selects a
  registered native/C# tree (view-only). It shows the live current/previous
  state and time in state during Play/Simulate, and edits perception/controller
  fields plus the authored blackboard values. Runtime blackboard values are
  shown read-only. Removing any AI component uses the same component-popup
  pattern as the rest of the hierarchy.
- `AnimationEditorPanel`: opened from `View > Animation Editor`; it resolves the
  animator from the selected entity, a parent, or the skeleton-linked animator.
  Its timeline shows one lane per event name plus a marker lane, supports
  scrubbing/zooming, point events as draggable diamonds, duration events as
  draggable/resizable bars, and a marker lane. The event inspector edits the
  generic name, time, duration, payload, trigger weight, flags, and a list of
  named typed parameters (`Bool`, `Int`, `Float`, `Vector3`, `String`, `Asset`)
  with an asset picker for asset values. Add/remove controls cover events and
  markers. Save/Revert writes the source `.meta` through
  `EditorAssetManager::SetAnimationClipMeta` and reimports; editing is disabled
  outside Edit mode. There is no timeline undo yet, so Revert reloads the source.
  Events are delivered to C# through `OnAnimationEvent`; the managed
  `AnimationEvent` exposes typed parameter getters. Weapon-style hitboxes can be
  queried from C# with `Physics.OverlapBox(Entity source, localCenter,
  localHalfExtents, ignore)` or `Physics.OverlapSphere`; the entity-relative
  overload uses the entity's world transform, so a socket-driven weapon is
  enough and no dedicated hitbox component is required.
- `AIEditorPanel`: opened from `View > AI Editor`; also opened by double-clicking
  a `.kbrai` asset in `AssetsPanel`. It provides a tabbed document workspace,
  an AI state-tree asset picker, a registered-tree picker, New/Save/Revert/
  Validate actions, a validation issue list, a debug layout list, and an
  `imgui-node-editor` canvas. The canvas draws one node per state (entry badge,
  task list, one output pin per transition, and a trailing `+ Transition` pin)
  and one link per transition. Dragging `+ Transition` onto a state input
  creates a transition, dragging an existing transition pin retargets it, and
  node/link deletion, entry-state selection, and state creation are available
  through the canvas context menus. Node drags persist through
  `AIDocumentState::EditorPosition`; structural edits, entry changes, and drags
  mark the document dirty. Editable `.kbrai` documents save through
  `AIEditorAssetSession`, which recompiles the asset and force-reimports the
  source; registered C++/C# trees open read-only. Editing is disabled while
  Play/Simulate is active.
  The side inspector (`Windows/AIEditor/AIEditorInspector`) follows the selected
  state or transition. It edits the state name and entry flag, task and
  condition lists (add/remove/reorder), and the transition name, target, and
  priority, and it generates parameter widgets from `AINodeTypeInfo::Params`
  via `AIEditorNodeSchema`. Parameter edits use the same snapshot undo commands;
  schema defaults are only written when the user actually changes a parameter.
  Selecting a validation issue or a transition row requests graph selection
  through the tab's pending-selection fields, which `AIEditorGraph` consumes
  inside the canvas frame.
  In Play/Simulate the panel enables `AISystem` debug capture while the window
  is open. The inspector picks among agents bound to the open tree, and the
  canvas overlays the selected agent's snapshot: current/previous/pending/
  evaluated node markers and borders, task result rows, candidate link colors
  (satisfied/unsatisfied), and the winning transition. Capture is disabled when
  the window closes or the editor returns to Edit; paused scenes keep the last
  snapshot. A transition history table below the workspace shows capture-relative
  time, agent, reason, transition name, from/to states, and time in the previous
  state; clicking a row selects the matching link (or state) and agent.
  Graph and inspector edits (create/retarget/delete transitions, delete states,
  set entry, add/duplicate/rename state, add state, add/remove/reorder tasks and
  conditions, retarget and reorder transitions, rename, parameters, node moves,
  and auto layout) are undoable per tab via snapshot commands. While the AI
  Editor window is focused, `EditorLayer` routes Ctrl+Z/Ctrl+Shift+Z/Ctrl+Y and
  Ctrl+S to the active tab instead of the scene history or scene save; Revert
  clears the history.
  Validation failures color error nodes/links red and warnings amber, and link
  hover tooltips show the transition target and condition count. The toolbar
  provides `Auto Layout` (BFS from the entry state) and `Frame All`. The asset
  browser file context menu has `Open in AI Editor`, the folder context menu has
  `Create AI State Tree...` (prompts for a file name, creates the default
  document through `AIEditorPanel::CreateAssetAtPath`, imports it, and opens
  it), and an AI state machine bound to a `.kbrai` asset shows an
  `Open in AI Editor` button in the inspector.
  Multi-selection deletes resolve every document
  index before mutating so session-ID renumbering cannot remove the wrong
  item. Deleting the entry state promotes the first remaining state (or clears
  the entry when none remain), and new states/transitions receive unique names.
  The editor-only model lives in `KerberosEditor/Source/Windows/AIEditor/**`;
  graph IDs, validation, tabs, and undo are editor-local and do not modify
  `AIStateTreeDocument` or `AIStateTreeSerializer`. `AIEditorDocument` stays
  free of ImGui/node-editor dependencies; `AIEditorTab` owns the node-editor
  context, per-tab undo history, node-position cache, refit request, selection,
  and runtime agent. UI-free runtime resolution (state/link highlights and
  history rows) lives in `AIEditorRuntimeView.*`; the shared agent picker and
  transition-history table live in `AIEditorDebugView.*`.
- `InspectorPanel`: the unified right-side "Properties" window. It shows entity
  components when an entity is selected and asset import options when a source
  asset is selected in `AssetsPanel` (asset selection takes display precedence).
  Selecting an entity in `HierarchyPanel` clears the asset selection so entity
  properties become visible again; the hierarchy exposes this through its
  `SetOnEntitySelected` callback.
  Texture assets show a preview image plus an sRGB toggle; glTF assets list
  their generated texture sub-assets with per-texture sRGB toggles. Edits are
  staged locally and applied with Apply/Revert, which persists the `.meta` and
  re-imports the source.
- `ViewportPanel`: rendered image display, viewport resize, camera input, and
  GPU mouse picking. The dedicated `Toolbar` dock strip above the viewport
  hosts the gizmo mode buttons on its left side and the transport buttons
  (Play/Simulate in Edit; Pause/Resume and Stop in Play/Simulate) centred in the
  strip; every control is a square sized from 5% of the main viewport height so
  the glyphs stay legible at any window size. Its top-right overlay button (or
  `F11`) toggles a borderless fullscreen viewport drawn as a `NoDocking` window
  over the whole ImGui main viewport; the docked `Viewport` window keeps being
  submitted (empty) while fullscreen so Dear ImGui does not prune its dock node,
  and that overlay button is excluded from scene picking and game-UI clicks. The
  `View` menu can overlay physics colliders and AI
  perception cones; the AI Editor runtime bar also exposes the perception
  toggle. Perception cones show sight/retain sectors, FOV direction, eye height,
  and the current target or last-known-position line.
- Renderer debug window (`EditorLayer`): GPU timings, renderer and pipeline
  statistics, shadow-map preview, and point/omni shadow controls. The
  point-shadow section exposes enable, max active casters, wide PCF, and point
  depth-bias settings, plus candidate/caster counts and a slot/face cube
  preview. Its controls are disabled when the device lacks cube-array support.
  GPU timings reports `OmniShadowPassMilliseconds` separately from the
  directional shadow pass and reports a near-zero fallback when the omni pass is
  skipped (feature disabled or ray-query shadows active).
- project/scene panels: project settings, serialization, scene lifecycle, and
  runtime/editor mode transitions.

Panels consume engine-owned project, scene, asset, renderer, and event
systems. Keep ownership clear: UI state belongs to the panel, persistent
scene/project state belongs to the corresponding engine object, and GPU
resources belong to Vulkan/renderer owners.

## Game UI authoring and input

The runtime game UI is authored with `UICanvasComponent` and
`UIElementComponent` (see `KerberosEngine/Source/UI/AGENTS.md`). They are
edited in `HierarchyPanel::DrawUICanvasComponent` / `DrawUIElementComponent`;
the "Add Component" popup has a `UI` submenu with a canvas entry and one preset
per element type (Panel, Text, Button, Toggle, Bar, Text Input, Image, World
Label). Presets are created by `AddUIElementWithPreset`, which returns false when
the entity already has an element so a preset never overwrites an authored one.
Component edits record one `SetComponentValueCommand` per gesture when the
component block's items deactivate, and only when one of that component's own
widgets changed the value.

`EditorLayer::FeedUIInput` runs at the start of `Scene::OnUpdate` and builds a
`UIInputState` from the viewport bounds, `Input::GetMousePosition`,
`Renderer::GetOutputImageSize`, the buffered keyboard state, and the buffered
left-button edges latched from `MouseButtonPressedEvent`/`MouseButtonReleasedEvent`
(so a click between two polls is not lost). `OnKeyTyped`
accumulates ASCII characters only while Play is active, the viewport is focused,
and `m_DoesImGuiWantInput` is false. `OnKeyPressed` buffers Backspace, Enter,
Tab, and Escape before the editor shortcut gate so key repeat reaches text
fields.

UI rendering happens in the renderer, not in the editor: the "Game UI" graph
pass draws into `FinalImage`, which the viewport already displays. Edit mode
lays out authored UI without interaction, so the canvas is visible while
authoring.

C# access: `Kerberos.Scene.UIElementComponent` (`Text`, `Value`, `Visible`,
`Clicked`, `IsHovered`, `IsOn`, `InputText`),
`Kerberos.Scene.UICanvasComponent` (`Visible`, `BlockSceneInput`),
`Kerberos.Core.UI.InputCaptured`, and `Kerberos.Graphics` for renderer toggles
(ray-query shadows/soft shadows/RTAO, GTAO, point shadows, PCF, exposure
compensation, anti-aliasing mode). `Kerberos.Graphics` ray-tracing setters are
gated on `IsRayTracingSupported`, matching the editor's disabled controls.

## Undo and redo

`EditorLayer` owns the `UndoRedoManager` (`KerberosEditor/Source/Undo`) and
hands it to `HierarchyPanel`. Commands are polymorphic `ICommand`
implementations: `CreateEntityCommand`, `DestroyEntityCommand`,
`DuplicateEntityCommand`, `InstantiatePrefabCommand`, `RevertPrefabCommand`,
and `SetComponentValueCommand<T>`. `UndoRedoManager::Execute` runs then records a
command, while `Record` records an edit an ImGui widget already applied. The
undo and redo stacks are bounded `std::vector<std::unique_ptr<ICommand>>`
containers, and any new edit clears the redo stack. `CanMerge`/`Merge` remain
available for commands that deliberately coalesce, but widget edits already
produce one command per gesture.

Commands address entities by `UUID` and resolve them through
`Scene::TryGetEntityByUUID` on every execute/undo, because `entt::entity`
handles are recycled after destroy and recreate. `CreateEntityCommand` recreates
the same UUID on redo. `DestroyEntityCommand` captures the entity subtree as a
self-contained YAML blob before deleting it, restores it on undo, and reparents
the restored root. `DuplicateEntityCommand` and `InstantiatePrefabCommand`
capture the subtree they create on the first execute and restore that blob on
redo, so the created entities keep their UUIDs for later commands.

Undo recording is edit-mode only. `OnScenePlay`/`OnSceneSimulate` clear the
panel's manager pointer so runtime-copy edits are not recorded, and
`OnSceneStop` restores it. `NewScene`/`OpenScene` clear the history. Menu and
keyboard undo/redo are gated on `SceneState::Edit` and skip while an ImGui text
field is active.

ImGui-driven edits capture the before value on `ImGui::IsItemActivated()` and
record one command on `ImGui::IsItemDeactivatedAfterEdit()`.
`SetComponentValueCommand<T>` applies absolute values, so recording after the
widget already changed the component is safe. Transform commands also
recalculate entity transforms after applying, and vector-field snapshots are
keyed by widget ID plus entity UUID so a selection change cannot mix them up.

Gizmo drags in `EditorLayer::DrawViewport` use the same command type.
`EditorLayer` snapshots the selected entity's authored `TransformComponent`
before the first `ImGuizmo::Manipulate` call that reports `IsUsing()`, and when
the gesture ends it records a single `SetComponentValueCommand<TransformComponent>`
(with a `CalculateEntityTransform` callback) if the decomposed TRS visibly
changed. Gizmo edits are only recorded in `SceneState::Edit`; Simulate/Play
manipulate the runtime copy, which is discarded on stop. A pending gesture is
also committed if the gizmo stops being drawn (selection, gizmo type, or mode
change).

`SceneSerializer` exposes `SerializeEntitySubtree`/`DeserializeEntitySubtree`
and shares per-entity deserialization with whole-scene loading. The whole-scene
path still loads every entity in the file, while the subtree path restores only
the entities present in the blob. `Scene::Copy` covers the serializer's authored
components, including prefab instances, particles, joints, skeletons, skinned
meshes, animators, and script field initializers, resets transient runtime
state, and intentionally does not copy `NativeScriptComponent` runtime
instances. The scene serializer persists `JointComponent`, `SkeletonComponent`,
`SkinnedMeshComponent`, `AnimatorComponent`, and `RagdollComponent`; legacy
`AnimationComponent` records are migrated to a single-clip animator on load.
It also persists `GrassFieldComponent` and `GrassInteractorComponent` authored
fields, including ground source, heightmap/mesh handles, bake resolution,
and interactor tuning; baked GPU data is runtime state owned by
`GrassFieldBakeService`/`GrassSystem`, not serialized.
`RagdollComponent` serializes only authored setup; runtime bodies and
constraints belong to `Scene::RagdollSystem` and are recreated on simulation
start.

## C# script components

`ScriptComponent` (`KerberosEngine/Source/Scene/Components.hpp`) stores an
ordered `ClassNames` list, so a single entity can run several C# scripts.
`ScriptEngine` keys both runtime instances and authored field initializers by
`(entity UUID, script class full name)`; the managed `ScriptGlue` bridge stores
instances per entity in a class-name dictionary. `Entity.As<T>()` and
`Entity.GetScript<T>()` resolve a specific script instance by type.

C# also exposes scene-wide queries through `Kerberos.Scene.Entities`:
`All()`, `With<T>()`, `WithTag(tag)`, `Find(name)`, and `FindFirst<T>()`.
`Entity` exposes `IsValid`, `Name`, `Parent`, `GetChildren()`,
`FindChild(name, recursive)`, public `HasComponent<T>()`,
`TryGetComponent<T>()`, `GetComponentOrNull<T>()`, and public
`GetScript<T>()`/`TryGetScript<T>()`. Queries use the same component type-name
map as `HasComponent`; unknown component names return an empty result and log a
warning. The native query callbacks are part of the positional
`NativeCallbackTable`, so append new callbacks on both sides together.

`HierarchyPanel` renders one entry per script class with add/remove controls
and per-script field editors. `SceneSerializer` emits a `Scripts` sequence
(each entry has `ClassName` and `ScriptFields`) and still accepts the legacy
single `ClassName`/`ScriptFields` form. When script lifecycle, managed interop
signatures, or the serialized script format changes, update this file and keep
the native callback/bridge signatures synchronized.

Script fields support `PrefabRef`, `TextureRef`, `SoundRef`, and `AssetHandle`
reference types with asset-browser drag/drop. `SoundRef` fields are played with
`Kerberos.Core.Audio.Play(SoundRef, volume)`; an unassigned `SoundRef` is a
no-op. Audio and cubemap assets are source-backed: their standalone importers
register no cache payload, so `EditorAssetManager` treats a registered source
file as valid and loads it directly, and the asset browser reports it as
`Ready` and allows drag/drop. Packaged runtime projects still need cache
payloads for these types. They also support `EntityRef`: a C# field
declared as `Entity` (or a concrete `Entity`-derived script type) is stored and
serialized as the target entity's UUID and edited by dragging an entity from
the hierarchy onto the field; `0` means no entity assigned. The managed bridge
marshals entity references through `Entity.GetID()` and resolves them back to
an existing script instance or a new `Entity`.

String script fields are stored as owned `std::string` values on
`ScriptFieldInitializer`, not memcpy'd into its raw field buffer. The managed
bridge reads and writes them as UTF-8 through a 4096-byte native buffer, and
they use the normal `Data` serialization and initializer-copy paths. When
adding another variable-length field type, give it owned storage in the
initializer and a dedicated bridge path instead of widening `maxFieldSize`.

Complex script fields are supported through a managed reflection schema.
`ScriptGlue.GetClassSchema` returns ordered field descriptors
(`Array`, `Dictionary`, and user `Struct` nodes plus the existing primitive,
vector, asset-reference, and entity kinds). `GetFieldValueJson`,
`SetFieldValueJson`, `GetDefaultFieldValueJson`, and `GetDefaultValueJson`
exchange values as JSON; `ScriptFieldInitializer` stores the JSON in its owned
`m_ComplexJson` string. `ScriptFieldValue` parses both the schema and values
into `ScriptTypeInfo`/`ScriptValue` trees. Supported collections are `T[]`,
`List<T>`, and `Dictionary<TKey,TValue>` with string or integer keys; nested
arrays and structs recurse. Struct members must be public mutable fields
(`readonly`/`const` members are ignored). Prefer `PrefabRef` for prefab
references so the existing `AssetPicker` search and asset-browser drag/drop
work inside structs; `Entity`/script references use `EntityRef`. Scene and
prefab YAML keep the existing `Name`/`Type`/`Data` records and write the
managed JSON as the `Data` string for complex fields, so an unavailable script
assembly can still preserve and re-save authored data. The inspector's
recursive editor lives in `Widgets/ScriptFieldEditor`; top-level primitive
fields continue to use the existing per-type widgets. Adding a new collection
or struct element asks the managed side for its declared default
(`GetDefaultValueJson`) so C# field initializers are honored.

Script field initializers are reconciled against the current `ScriptClass`
field list when a scene or authored prefab is deserialized and when the
inspector draws a script component. Initializers for fields that no longer
exist on the script are dropped (so stale serialized fields stop being shown
and re-saved), newly added and retyped fields are seeded from the field's
declared C# default through the managed `GetDefaultFieldValue` bridge
(`ScriptGlue` constructs a throwaway instance and reads the field), and fall
back to a zeroed buffer when no managed default is available (assembly not
loaded, no default constructor, null entity reference). Do not silently zero
new gameplay tuning fields again. `Entity.Instantiate(PrefabRef)` spawns a
prefab through `Scene::InstantiatePrefab`; while the scene is running, spawned
scripted-prefab entities get script instances created and `OnCreate` invoked
immediately. `Scene::UpdateScripts`/`OnRuntimeStart` snapshot the script entity
list before invoking callbacks so scripts may spawn prefabs during lifecycle
methods.

C# prefab spawning is public and has name/transform overloads:
`Entity.Instantiate(PrefabRef)`, `Instantiate(PrefabRef, name)`, and
`Instantiate(PrefabRef, position, rotation)`. When
`Prefab::RequiresInstanceRoot` is true the returned entity is the synthetic
instance root and the prefab's top-level nodes are its children; otherwise the
returned entity is the prefab root itself. The root always carries a
`PrefabInstanceComponent` (managed wrapper exposes `Prefab`) so scripts can
identify instances and inspect their source asset. Traverse spawned prefabs
with `GetChildren()`/`FindChild(name, recursive)` rather than matching names at
the scene level. `Scene::InstantiatePrefab` also has a
`const Ref<Prefab>&` overload for engine code and tests that already hold the
loaded asset. New prefab callbacks are appended to the positional
`NativeCallbackTable` on both sides together.

Authored prefabs are created and edited from the hierarchy. The entity context
menu exposes `Save as Prefab...`, plus `Apply to Prefab` and `Revert Prefab` for
entities carrying `PrefabInstanceComponent`. Actions are queued through
`HierarchyPanel::PendingPrefabAction` and run after the hierarchy ImGui frame so
they cannot invalidate the node iteration; `EditorLayer` implements the file
dialog, `PrefabSerializer::SerializePrefabFromEntity`, asset import/reimport,
asset-browser refresh, and notifications. `Save as Prefab...` writes a v2
authored document, imports it through the prefab pipeline, and links the source
entity to the new handle. `Apply to Prefab` only accepts project-authored
`.kbrprefab` sources (native glTF prefabs are read-only) and force-reimports the
source. `Revert Prefab` runs `RevertPrefabCommand`: it snapshots the old subtree,
destroys the current instance, and instantiates a fresh copy under the same
parent, preserving the instance's local translation and rotation while
restoring the prefab's authored scale and components. The command restores the
old subtree on undo/redo. Imported glTF prefabs remain generated read-only
assets; variations are separate authored prefabs that reference the same
mesh/material/animation sub-assets.

Play mode focuses the Viewport automatically (`EditorLayer` requests focus on
`OnScenePlay`). Pause is split into two independent states:

- Editor pause (`Scene::SetEditorPaused`/`IsEditorPaused`) is the viewport
  toolbar pause used for debugging. It freezes Edit/Simulate preview and, in
  Play, the runtime world; it runs no scripts at all (including
  `OnPauseUpdate`) and is the only state the toolbar reads or writes. It is
  exposed to automation as `scene.pause`.
- Game pause (`Kerberos.Core.Game.Paused` →
  `Scene::SetGamePaused`/`IsGamePaused`) is gameplay-owned. While it is set,
  `Scene::OnUpdateRuntime` still updates the game UI and audio, runs
  `OnPauseUpdate` on script instances, and skips normal `OnUpdate`/AI/physics,
  which keeps a pause menu's Resume button responsive. It never changes the
  editor toolbar. `Scene::IsPaused()` is the combined "world frozen" query used
  by internal systems such as grass interactor velocity.

The editor unlocks the cursor on Stop as a safety net. While the game has
locked the cursor (`Input::IsCursorLocked()`), `VulkanContext::PrepareImGuiFrame`
sets `ImGuiConfigFlags_NoMouse` for that frame so the hidden/virtual cursor
does not hover editor panels, spawn tooltips, set `WantCaptureMouse`, or pick
scene entities. Gameplay input (`Input::GetMouseDelta`, cursor-locked camera
look) is unaffected, and the flag is cleared as soon as the game unlocks the
cursor (for example when a pause menu opens).
`ParticleEmitterComponent.Burst(count)` queues a
transient one-shot burst that `ParticleSystem` consumes even when the emitter's
continuous `IsActive` state is off; use a persistent emitter moved to the hit
point for impact effects.

Persistent AI trees are `.kbrai` assets bound with
`AIStateMachineComponent.TreeAsset`; the dedicated AI editor window loads the
`AIStateTreeAsset` document, edits it, recompiles the runtime tree, and saves it
through `SaveSource`/the asset manager. Native C++/C# trees are registered with
`Kerberos.AI.AI.RegisterStateTree(name, docOrJson)` or the C++ registry and
remain view-only in the editor. Script-owned trees are cleared on project
open and script-assembly reload, so register them in `OnCreate` (not a static
constructor). Scripts are not instantiated in Simulate, so C#-registered trees
are available in Play only; native trees work in both. The managed AI
components expose blackboard typed get/set, state-machine tree/current state/
`RequestState`, controller intent, perception fields, and targetable faction.
Native callback-table additions must be appended at the end on both sides; the
table is read positionally.

Script classes use the `Kerberos.*` namespace (renamed from
`Kerberos.Source.Kerberos.*`); `ScriptUtils::MigrateLegacyScriptClassName`
rewrites the old prefix when scenes/prefabs are deserialized. The built-in
sample scripts (`Player`, `Camera`, `CameraFollow`, `CSharpDemoTree`, `GameHud`)
live in
`KerberosScriptCoreLib` under `Kerberos`; user scripts live in their own
per-project assembly. `GameHud` (`Kerberos/Samples/GameHud.cs`) drives
editor-authored bars/prompts through `UIElementComponent` and
`Kerberos.Core.UI.InputCaptured`. `CSharpDemoTree` registers the view-only
`CSharpDemo`
state tree from `OnCreate`, so attaching it to an entity and entering Play makes
the tree available in the AI Editor's registered-tree picker. It is the sample
used to exercise C# trees in the AI Editor and AI runtime inspector.

Each project owns a C# project at `<project>/Assets/Scripts/<PascalName>.csproj`
(referencing `KerberosScriptCoreLib` through `$(KerberosEnginePath)`, with
`<Private>false</Private>` so the core library is provided by the host),
generated on project creation by `WriteUserScriptProject` with the project name
PascalCased (`Project::ToPascalCaseName`). The generated project imports the
sibling `Kerberos.Generated.props` when it exists; `ScriptEngine::OnProjectOpened`
writes or refreshes that machine-local file (only when its contents change) with
the current `EnginePaths::GetRoot()`. This keeps the project resolvable in IDEs
(Rider/Visual Studio) outside the editor's own `dotnet build`, which passes
`-p:KerberosEnginePath=...`; an explicit `KerberosEnginePath` environment
variable or MSBuild property takes precedence over the generated value.
`ScriptEngine::OnProjectOpened` builds it with
`dotnet build -c Debug -o <project>/Library/Scripts`, loads it
into a collectible `AssemblyLoadContext`, and watches `Assets/Scripts` for
rebuilds. The watcher ignores generated `bin`/`obj` output so IDE builds that
write `AssemblyInfo`/`GlobalUsings` sources do not trigger redundant engine
rebuilds. New projects also get a default `.gitignore` from
`WriteProjectGitignore` (build output, `Library`, the generated props file, and
IDE/OS state). The user load context resolves `KerberosScriptCoreLib` to the
already loaded core assembly (not a copy from the output directory) so user
script types derive from the same `Entity` base type. The core assembly path
comes from `EnginePaths::ScriptAssemblies()`.

## Project and scene flow

`File > New Project...` asks for an empty folder through
`FileDialog::SelectFolder`; the selected folder becomes the project directory
and its name becomes the project name. The editor creates `Assets/Scenes`,
writes a default `Untitled Scene.kerberos`, activates the new project, registers
the engine-bundled primitive meshes
(`EditorAssetManager::EnsureBuiltinAssets`), registers the start scene, and
persists `<ProjectName>.kbrproj`. The default scene is written before the
project is activated so a failure leaves the current project untouched, and
the bundled meshes are registered before the start scene import so the first
persisted registry already references them. Project loads also ensure the
bundled meshes after deserializing an older registry.

The UI thread is initialized as a single-threaded apartment with `OleInitialize`
at the start of `Application` construction, before audio/other COM consumers
run. Shell dialogs (`IFileOpenDialog`) require an STA thread; the audio backends
otherwise initialize the thread as MTA. `FileDialog::SelectFolder` shows the
modern dialog synchronously on the UI thread and falls back to the legacy
`SHBrowseForFolder` only if the thread is unexpectedly MTA.

Project switches triggered from the menu (`New Project...` and `Open Project...`)
are deferred with `Application::SubmitToMainThreadQueue` and run at the start of
the next frame; `CreateProject`/`OpenProject` call `VulkanContext::WaitIdle()`
before releasing the old project. Never replace the active project or scene
synchronously from an ImGui callback: releasing the old project destroys cached
GPU mesh/texture buffers while the current frame's command buffer may still
reference them (validation error `vkFreeMemory ... currently in use`, followed
by a fence wait hang).

Project-relative paths must resolve through `Project::GetProjectDirectory()` and
`Project::GetAssetDirectory()`. `GetAssetDirectory()` returns an absolute
project-directory/asset-directory path; do not assume the process working
directory is the project directory. Engine-owned content (fonts, icons, shaders,
and the managed script assembly) resolves through `Core/EnginePaths`
(`EnginePaths::Assets()`, `Shaders()`, `ScriptAssemblies()`, ...), initialized
by `Application` from `ApplicationSpecification::EngineRoot`.

Project loading creates/activates an editor asset manager, loads the asset
registry, ensures metadata, builds sources, logs build diagnostics, and starts
watching. Project reconfiguration follows a separate path and may not perform
all of the same registry/build steps; preserve or explicitly reconcile that
behavior when changing project lifecycle.
`Project::Load` also supports an explicit headless option for tests; headless
loads validate project state without creating the editor asset manager or
starting its watcher.
`ApplicationSpecification::Headless` is available to `TestApplication` for
hidden-window Vulkan lifecycle tests. Those tests still use the real
application, renderer, scripting, asset-manager, and scene-loading paths, but
must close and release project resources before the application is destroyed.

Scene updates drive editor/runtime simulation and then queue rendering. Hot
hierarchy walks (transform propagation, joint/socket attachment propagation, UI
layout, and editor entity pickers) use `Scene::GetChildIDs`, a non-allocating
span over `HierarchyComponent::Children`, and resolve each ID with
`TryGetEntityByUUID`; `Scene::GetChildren` remains only for callers that need a
snapshot because they mutate the hierarchy while iterating.

`TransformComponent::WorldTransform` is derived state recomputed by
`Scene::CalculateEntityTransforms`. The pass is dirty-gated: per-entity
`TransformComponent::Dirty` (with `Scene::m_AnyTransformDirty` as the frame
early-out) skips work when nothing moved, and `Scene::MarkAllTransformsDirty`
covers scene load, scene copy, and bulk edits. Every direct write to
`Translation`/`Rotation`/`Scale` must call `Scene::MarkTransformDirty` (or
`Scene::CalculateEntityTransform` when the value is needed immediately);
physics readback and AI look-at do this. Animation publishes joint, socket, and
attachment world transforms directly and must not mark those entities dirty —
they are derived from the pose, and the dirty pass skips them because their
flags stay clear. `CalculateEntityTransform` refreshes the ancestor chain once
from the highest dirty node and then rebuilds the entity's subtree, instead of
rebuilding it once per ancestor.

`RigidBody3DComponent::IsDirty` means the physics body itself must be rebuilt
(collider/shape/settings changes); transform-only edits must not set it.
`TransformComponent::Dirty` is consumed by the transform pass before physics
runs, so `RigidBody3DComponent::NeedsTransformSync` is the transient handoff to
Jolt. `Scene::UpdateChildTransforms` marks static and kinematic bodies whenever
their world transform is recomputed; `JoltPhysicsSystem::SyncBodyTransforms`
consumes the flag before the step, using `MoveKinematic` for normal kinematic
motion, `SetPositionAndRotationWhenChanged` for static bodies, and a teleport
path for large kinematic jumps or explicit dynamic transform writes. Dynamic
body transforms are otherwise owned by Jolt and read back after the step, which
must not set `NeedsTransformSync`. Direct static/kinematic transform writes use
`CalculateEntityTransform` (or `Scene::MarkTransformDirty` plus the frame pass);
editor gizmo/inspector edits and C# transform setters set the flag explicitly
when they intentionally teleport a dynamic body.

The Play/Simulate update order is transforms → animation clocks/pose → events →
scripts → `AISystem::Update` (perception → state machine → movement) →
`RagdollSystem::PreparePhysics` → `PhysicsSystem::Update` →
`RagdollSystem::ReadPhysicsPose` → `AnimationRuntime::FinalizePose` → queue
render; the renderer only uploads the already-final skin matrices and joint
entities/sockets are published from the ragdoll-blended `FinalPose`. Animation
markers/events are stored per source in the `.meta` (`AnimationClips`, schema 3),
including generic typed event parameters; `EditorAssetManager` exposes
`GetAnimationClipMeta`/`SetAnimationClipMeta`, and applying changes persists the
metadata and force-reimports the source. The `AnimationEditorPanel` is the
timeline UI for this metadata. Play evaluates animation again after scripts when
playback state changed so C# controls (including `CrossFade`) apply in the same
frame; the fade clock advances on the following update. Edit and Simulate
render through the editor camera; Play renders through the runtime scene's
primary `CameraComponent`. The runtime view matrix is the inverse of the
camera entity's world transform, and both editor/runtime scene projection
matrices apply the Vulkan Y flip. The editor camera is neither updated nor given
input while Play is active.

All camera types must share `CalculateLightSpaceMatrices` for shadow cascades.
It fits each cascade to the camera frustum and snaps the light-space origin to
shadow-map texels while preserving the ortho extents. Duplicating the
calculation without snapping, or snapping min/max independently, makes the
shadow grid swim as the camera moves; temporal upscaling turns that into
lagging/snapping shadows. Point/omni shadows do not use the CSM cascade
matrices; each active point light renders its own six cube faces, while the
main camera frustum is still used to cull point-light shadow candidates.

Scene serialization must preserve authored component
data while leaving transient runtime state transient. Scene and project
transitions must not leave non-owning pointers to destroyed managers or stale
selected entities.

## Events, selection, and resources

Use the repository’s event classes and layer dispatch path rather than
introducing ad-hoc global callbacks. Selection-dependent panels should handle
entity destruction and scene changes without dereferencing stale handles.

The editor displays renderer-owned images in ImGui but does not own their
Vulkan lifetime. Viewport/output resources must remain valid until the GPU has
finished using them, and resize requests must follow the renderer’s deferred
resource/lifetime rules.

Asset watcher callbacks arrive from a worker thread and are handed to the
main-thread queue. Asset panels should request refreshes after event handling,
not race the filesystem or registry while rendering.

## Error handling and UX

Surface failures through the project’s logging and notification systems.
Avoid broad catches, silent fallback assets, or success-shaped UI state when
loading/importing/serializing fails. Preserve actionable paths and handles in
errors.

Context menus that mutate files or entities should account for confirmation,
registry/metadata cleanup, selection invalidation, and a subsequent panel
refresh. Direct filesystem operations can bypass asset-system bookkeeping;
prefer the asset manager/pipeline integration where available.

## Validation

Use the repository’s Windows CMake workflow:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

For editor changes, validate startup/project load, scene open/save, panel
navigation, selection/entity deletion, viewport resize, ImGui stack balance,
drag/drop payloads, asset watcher updates, and runtime/editor transitions.
For authored prefab changes, validate `Save as Prefab...` from an imported
model instance and from a plain scene subtree, the asset browser showing the
new `.kbrprefab` as Ready, dragging/spawning it from the asset browser and via
`PrefabRef`/`Entity.Instantiate`, editing the instance then `Apply to Prefab`
followed by a fresh spawn showing the changes, `Revert Prefab` restoring the
authored transform/components while keeping the instance's parent and local
translation/rotation, and that material/scale/script/grass/audio/AI/UI fields
survive the round-trip. Also confirm external entity references remain external
and internal references point inside each spawned instance.
For AI editor changes, run
`.\out\build\vs2026\Tests\Debug\KerberosEditorModelTests.exe` and manually validate:
opening a `.kbrai` through `View > AI Editor` and the asset browser, opening a
registered tree in read-only mode, creating a new tree, save/revert/reimport,
validation errors blocking save, graph link create/retarget/delete, node deletion,
multi-selection deletion, entry-state reassignment after deleting the entry,
unique naming for new states/transitions, inspector state/transition editing,
every parameter type, task/condition/transition add-remove-reorder with undo,
transition retarget/reorder after ID rebuilds, node-move undo, rename/duplicate
state, auto layout, frame-all, validation node/link colors and link tooltips,
runtime overlays and transition history in Play, history-row selection,
debug capture disabled outside Play/Simulate, structural undo/redo and
history clearing on revert, the asset-browser and inspector `Open in AI Editor`
paths, the folder `Create AI State Tree...` flow (including duplicate-name
rejection), tab close/discard behavior, and project switching clearing AI tabs. For
undo changes, validate create/delete round-trips (including entity subtrees),
component field edits, history clearing on new/open scene, and that history is
inert during Play/Simulate. For the point/omni shadow debug controls, validate
toggling, max active casters, wide PCF, point depth bias, the slot/face preview,
candidate vs. active caster counts, and the separate OmniShadow GPU timing line.
For game UI changes, validate every preset, nested anchor layout at several
viewport sizes, gradient/border/radius rendering, MSDF text, Play-mode
hover/press/click, text input focus and key repeat, `UI.InputCaptured`
suppressing gameplay input, pause-menu interaction, scene save/load round-trip,
and the Play/Stop transient reset.
For pause changes, verify the editor toolbar pause freezes Play without setting
`Game.Paused`, that Escape/game pause leaves the toolbar on "Pause", and that
the pause menu stays interactive in game pause. For cursor-locked play,
validate mouse look while locked and that editor panels/tooltips do not react
to the hidden cursor. For source-backed audio, validate `SoundRef`
dropdown/drag/drop selection, persistence after save/load, and playback through
`Audio.Play`.
Run shader compilation when the editor changes shader assets. Update this
file whenever editor lifecycle, panel ownership, threading, UI conventions,
project/scene integration, or validation procedures change.
