# Game UI context

Applies to `KerberosEngine/Source/UI/**`,
`KerberosEngine/Source/Renderer/UI/**`,
`KerberosEngine/Source/Scene/Components/UIComponents.hpp`,
`KerberosEditor/Assets/Shaders/ui.slang`, and the game-UI parts of
`KerberosEditor/Source/Windows/HierarchyPanel.cpp`,
`KerberosEditor/Source/EditorLayer.cpp`, and
`KerberosEngine/Source/Scripting/ScriptInterface.cpp`.

This is the runtime game UI, not the editor's ImGui UI. The editor's own panels
remain ImGui-based.

## Ownership

- `UISystem` is a value member of `Scene`, like `AnimationRuntime` and
  `RagdollSystem`. A runtime scene copy therefore has independent transient
  hover/press/focus state, and `Scene::Copy` clears it.
- `UIRenderer` is owned by `Renderer` (`RendererData::UIRender`). It owns the
  pipeline, pipeline layout, and two host-visible staging buffers per frame in
  flight. It owns no images and needs no resize path.
- `UIFontLibrary` is a process-wide cache initialized with `TextureManager` by
  `Renderer::Init` and cleared by `Renderer::Shutdown`. It owns every `Ref<Font>`
  it creates and registers each MSDF atlas once with
  `TextureManager::RegisterTexture`.
- `UIElementComponent` and `UICanvasComponent` are authored scene data; their
  transient fields (`IsHovered`, `IsPressed`, `IsFocused`, `Clicked`,
  `InputBuffer`, `CaretIndex`) are never serialized and are reset by
  `Scene::Copy` and `UISystem::ResetTransientState`.

## Authoring model

`UICanvasComponent` defines a screen-space scope: visibility, sort order, a
reference resolution, `InputEnabled`, and `BlockSceneInput` (modal). It may sit
on an entity that also carries a `UIElementComponent` (for example a full-screen
backdrop).

A canvas owns its whole subtree. When a canvas is hidden, neither the canvas nor
any element below it renders; per-element `Visible` toggles are unnecessary. The
canvas-less fallback in `UISystem::ResolveElements` therefore rejects any element
that has a canvas ancestor, visible or hidden, and only genuinely canvas-less
elements are laid out there.

`UIElementComponent::Type` selects the element behavior:

- `Panel` — rounded/gradient rectangle with optional border.
- `Text` — word-wrapped, `TextAlign`-aligned MSDF text, optional drop shadow. Text
  blocks are vertically centered in the element rect (`UITextLayout::AppendText`).
  The first baseline is `block top + half-leading + font ascent` (ascender and
  descender are em metrics scaled by `FontSize`), so a font whose ascender is
  shorter than its line box is centered instead of hugging the rect top. A block
  taller than the rect starts at the top instead of spilling above it.
- `Button` — panel + centered label; hover/press/disabled colors are tint
  multipliers (`HoverColor`/`PressColor`/`DisabledColor` multiply `Color`).
- `Toggle` — button that flips `IsOn` on click and draws a knob.
- `Bar` — background plus a normalized `Value` fill in one of four directions.
- `TextInput` — single-line field with placeholder, caret, max length, and
  `InputBuffer` for scripts.
- `Image` — textured quad using `Texture` (a `Texture2D` asset handle).

Layout is anchor/pivot based: `Anchor` picks a point in the parent rect (the
canvas rect or the nearest ancestor `UIElementComponent`), `Offset` and `Size`
are design pixels, and `Pivot` positions the element around the anchor point.
`Anchor::Stretch` uses `Margin` (left, top, right, bottom) instead. `SortOrder`
orders siblings; the canvas `SortOrder` orders canvases.

`Space::World` elements ignore the canvas hierarchy and project their entity's
`TransformComponent` world position to screen space. This makes a "Press E"
label a normal child of a pickup entity, movable with the transform gizmo.

Canvas scaling uses `ScaleMode`: `MatchHeight` scales by
`screenHeight / ReferenceHeight`, `MatchWidth` by `screenWidth / ReferenceWidth`,
and `None` keeps 1:1 design pixels.

## Update and render order

- `Scene::OnUpdateRuntime` resolves the primary camera, then calls
  `UISystem::Update(..., interact = true)` **before** scripts and **outside**
  the paused block, so `Clicked`/`IsHovered` are visible to scripts in the same
  frame and pause menus stay interactive while the scene is paused.
- `Scene::OnUpdateEditor` and `Scene::OnUpdateSimulation` call
  `UISystem::Update(..., interact = false)`. Layout still runs so authored UI is
  visible while editing, but pointer/keyboard interaction is disabled.
- The renderer's "Game UI" graph pass runs between `Tonemapping` and
  `Presentation`. It calls `UISystem::BuildDrawData` with the pending render's
  **unjittered** view-projection, then records one indexed draw into
  `FinalImage` with `loadOp = LOAD`.

`FinalImage` is display-referred (sRGB-encoded values in a float format), so
authored UI colors are written without any transfer conversion. Only image
elements convert, because their sRGB texture views decode to linear in
hardware. Do not add exposure or tonemapping to the UI shader.

`BuildDrawData` re-reads component values at record time; this is what makes a
script assigning `Bar.Value` visible in the same frame. Do not cache draw data
across frames. `UISystem::Update` also warms the resources the draw path needs —
font atlases (`UIFontLibrary::Get`) and image textures
(`AssetManager::GetAsset<Texture2D>` for `Image` elements) — so neither a first
font nor a first texture upload has to create a one-time command buffer while
the frame is being recorded.

## Input contract

`EditorLayer::FeedUIInput` builds a `UIInputState` each frame from the viewport
bounds, window mouse position, and buffered keyboard events, then calls
`Scene::SetUIInput`.

- Mouse coordinates are converted into output-image pixels using
  `Renderer::GetOutputImageSize()` and the ImGui viewport bounds.
- `MouseInsideViewport` gates hover; clicks outside the viewport are ignored.
- `TypedCharacters` only accumulates while the viewport is focused and ImGui is
  not capturing text input (`KeyTypedEvent`, ASCII only).
- Backspace/Enter/Tab/Escape flags are edge flags consumed by `UISystem::Update`.
- `UISystem` computes press/release edges from `LeftDown`, plus the buffered
  `LeftPressed`/`LeftReleased` flags `EditorLayer` latches from
  `MouseButtonPressedEvent`/`MouseButtonReleasedEvent`. A press and release that
  both happen between two polls therefore still produces a click; `LeftDown`
  remains the fallback for poll-only hosts.

`UISystem::IsInputCaptured()` is true while a visible canvas with
`BlockSceneInput` exists or a text field is focused. The canvas check reads
`UICanvasComponent` directly, so a modal canvas with no elements of its own
(an empty pause-screen backdrop) still captures. `Scene::IsUIInputCaptured`
exposes it, and C# reads it as `Kerberos.Core.UI.InputCaptured`. Gameplay
scripts must skip camera/character input while it is true.

When the game is paused (`Kerberos.Core.Game.Paused`, separate from the
editor's debug pause), `Scene::OnUpdateRuntime` still calls `UISystem::Update`,
so pause-menu hover/click state is live, and then invokes `OnPauseUpdate` on
scripts instead of normal `OnUpdate`. A pause controller should toggle
`Game.Paused`, show/hide its modal canvas, and lock/unlock
`Kerberos.Core.Input.CursorLocked` from `OnPauseUpdate`. The editor toolbar
pause is editor-only and runs no scripts, so it never drives the pause
menu/`Game.Paused` state.

## Fonts

`UIFontLibrary::Get(authoredPath, fontSize)` resolves the path against the
project asset directory first and `EnginePaths::Assets()` second, then caches a
`Font` per `(path, emSize bucket)`. Buckets are 16/20/24/32/40/48/64 to keep
small text crisp; layout uses the requested `FontSize` because glyph plane bounds
are in em units.

`Font::Font(name, path, emSize)` rasterizes the atlas at the requested em size.
`UIFontLibrary` never depends on `EditorAssetManager`, so a future standalone
game executable can use the same path.

After the atlas packer runs, `Font` bakes a per-character `GlyphData` table
(presence, advance, quad plane bounds, atlas cell bounds) and a compact kerning
map keyed by the character pair. `GetGlyphData(char)` is one array read and
`GetKerning(left, right)` is one hashed lookup, so layout must use those instead
of the `FontGeometry` glyph maps, which are `std::map` lookups per character per
call. Character index 0 is deliberately absent (layout passes `'\0'` as the
"no next character" marker).

`UITextLayout::WrapLines` fills a caller-owned `UITextScratch` with a
whitespace-normalized copy of the text plus one `UITextLine` (byte range and
measured pixel width) per line, in a single pass that carries the running line
width and the pending kerning pair. `AppendText` draws those ranges and uses the
stored widths, so it never re-measures a line; `UISystem` owns one scratch and
reuses it every frame. Wrapping must stay O(n): do not go back to measuring a
line-so-far per word, and keep the wrap and the draw path using the same space
advances or center/right alignment drifts.

`UIFontLibrary::Get` caches one `Family` per authored path (resolved path plus a
"resolution attempted" flag, so a missing font is resolved and logged once). The
fonts themselves live in a second cache keyed by resolved absolute path with one
entry per em bucket, so two authored spellings of the same file share one atlas
and a project switch never destroys a font. A lookup is a string hash plus a path
hash and an array index, with no `path#size` key string. The bindless atlas index
is cached per `Font*`, so `GetTextureIndex` is O(1) instead of an entry scan.

`UIFontLibrary::GetFontFiles()` is the cached list the editor font picker draws.
It must never be re-derived per frame: the list is built once (project
`Fonts/`, project asset-tree fallback, then `EnginePaths::Assets()/Fonts`) and
is only rescanned when the active project changes (`EnsureProjectKey`, which
also clears the resolved-path cache because authored paths are
project-relative) or when a scanned root's `last_write_time` moves, which is
polled at most once per 500 ms. Font atlas generation is expensive (seconds for
the full Latin-1 charset), so `Get()` is also called from `UISystem::Update` to
warm atlases outside command recording; do not move font creation into a draw
path.

## Shader contract

`ui.slang` binds the global bindless texture set at set 0 (bindings 0 and 1),
one push constant block (`screenSize`, vertex + fragment stages), and these
vertex attributes in order:

0. `float2 position` (output pixels, top-left origin)
1. `float2 uv`
2. `float4 color`
3. `float2 localUV` (0..1 inside the quad)
4. `float4 style` (xy = half size, z = radius, w = border width)
5. `uint textureIndex` (`TextureManager::Pack(index, sampler)`)
6. `uint mode` (0 rect, 1 text, 2 image, 3 border ring)

Positions are pixels with a **top-left origin** and the vertex stage must not
negate NDC Y. Vulkan already maps NDC `-1` to the top framebuffer row, and the
renderer's view-projections carry their own `[1][1] *= -1` flip, so an extra
negation draws the whole UI upside down (mirrored canvas layout and mirrored
glyphs) and forces the glyph V mapping to compensate. World-space labels
therefore convert clip space with `y = (ndc.y * 0.5f + 0.5f) * height`; flipping
that expression together with the shader double-mirrors the labels.

`UIVertex` must remain 64 bytes and match the attribute layout in
`UIRenderer::Init`. Integer attributes must not be marked `nointerpolation` in
`VSInput` (SPIR-V forbids `Flat` on vertex inputs) but must be
`nointerpolation` in `VSOutput`.

The preset pipeline uses no depth attachment, no culling, alpha blending,
dynamic viewport/scissor, and `UsingDescriptorBuffers = false`; the global
texture set is bound with `cmd.bindDescriptorSets`.

Color handling: authored colors (`Color`, gradients, text, borders, bar fill)
are display-referred and written as-is. Image elements sample their texture
through an sRGB view, so the fragment shader re-encodes the linear texels with
`LinearToSrgb` (imported from the `tonemapping` module) before blending.
`FinalImage` is post-tonemapping, so no other pass may add exposure or a second
encode.

The rounded-box distance field is in pixels. Radius and border width are both
clamped to the shorter half extent so an authored radius/width can never fold
the shape inside out, and the AA ramp uses `1 - smoothstep(-aa, aa, x)` because
`smoothstep` is undefined for reversed edges. The border ring is
`max(outer - inner, 0)`.

Font atlases are uploaded exactly as msdf-atlas-gen packs them: bitmap rows are
stored **y-up**, so atlas row 0 is the bottom of the atlas and
`getQuadAtlasBounds` counts rows from the bottom (`ab` is the glyph's lower,
descender-side row and `at` its upper, ascender-side row). The upload is
unchanged, so V grows with the stored row index and `UITextLayout` maps the
quad's top edge to `at` and its bottom edge to `ab`. Do not flip the rows on
upload, and do not map `ab` to the top edge: either mistake mirrors every glyph
inside its own cell (`p/q/b/d/g/y` hang upward, `W`/`M` look wrong). This mapping
is the only compensation for the atlas layout, the vertex stage must not add a
second one (see the shader contract).

## Editor authoring

The hierarchy "Add Component" popup has a `UI` submenu: `UI Canvas`, plus
presets for Panel, Text, Button, Toggle, Bar, Text Input, Image, and World Label.
Presets add a preconfigured `UIElementComponent`; the inspector edits layout,
style, type-specific fields, fonts (the picker draws the cached
`UIFontLibrary::GetFontFiles()` list, never its own directory scan), and shows
runtime state while the scene is running.

Undo for UI component edits is a single `SetComponentValueCommand` per gesture,
committed when the component block's items deactivate and only when one of that
component's own widgets actually changed the value (the dirty latch). Recording
on `IsAnyItemActive()` alone would push no-op commands while an unrelated
inspector widget is dragged, and every such command clears the redo stack.

Scene serialization writes the full authored component state; enum fields are
stored as the strings returned by the `ToString` helpers in
`UIComponents.hpp`. Read paths use defaults so older scenes load.

## Known limitations

- No editor viewport hit-testing or drag-to-position of UI elements; use the
  inspector fields (world labels use the transform gizmo).
- Text is ASCII/Latin-1 (the font charset); no RTL, shaping, or horizontal
  scrolling in text fields.
- No general scissor clipping: `ClipChildren` clips by dropping out-of-bounds
  glyphs and is intended for simple overlays, not scroll views.
- World labels have no occlusion test or stacking; they draw in canvas/world
  order.
- No UI-specific asset format; UI lives in the scene.
- Font atlases are never evicted: every distinct `(font path, size bucket)` keeps
  an RGBA8 atlas alive and permanently holds one bindless texture slot, so a
  scene that cycles through many fonts/sizes can exhaust slots. Generate a
  character range that matches the game text rather than widening it casually.

## Validation

Build and compile the shader:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
cd KerberosEditor\Assets\Shaders
.\compile_shaders.bat
```

Validate: creating each preset, nesting elements, anchor/offset/size changes at
several viewport sizes, gradient/border/radius rendering, MSDF text at small and
large sizes, Play-mode hover/press/click, `UI.InputCaptured` suppressing gameplay
input, bar values from C#, text input focus/backspace/max length, pause-menu
interaction, scene save/load round-trip, Play→Stop→Play transient reset, world
labels following entities and hiding behind the camera, and Vulkan +
synchronization validation with two frames in flight and FSR3 on/off.
