# Asset system context

Applies to `KerberosEngine/Source/Assets/**`, `KerberosEngine/Source/Project/**`,
`KerberosEditor/Source/Windows/AssetsPanel.cpp`,
`KerberosEditor/Source/AssetConstants.hpp`, and `KerberosEditor/Assets/**`.

## Responsibilities and ownership

The asset system has four related layers:

- Identity/contracts: `AssetHandle` is a `UUID`; `AssetType`, `AssetMetadata`,
  and `AssetRegistry` define identity and relationships.
- Editor management: `EditorAssetManager` owns the editor registry, loaded
  asset cache, metadata service, importer registry, build coordinator, and
  file watcher.
- Build/import pipeline: `.meta` files, source scanning, staleness checks,
  staged cache transactions, and registered pipeline importers.
- Runtime loading: `RuntimeAssetManager`, `RuntimeAssetResolver`, and
  `RuntimeAssetLoader` resolve registry entries and load supported native data.

Async work is split by responsibility. `TaskPool` parses/imports artifacts on
worker threads and never calls Vulkan; `AssetImporter::ImportAssetAsync` and
`AssetBuildCoordinator::BuildAsync` submit to it and deliver results through a
`std::promise`. `UploadService` owns the transfer queue on one upload thread and
performs GPU uploads. `Mesh::Create` allocates pool slices and schedules the
upload, setting `IsReady()` only after the transfer submit has published its
acquire record, so loaders must not construct `Mesh` through `CreateRef`
directly.

The active manager is selected through `Project`; `AssetManager` is the static
facade used by engine and editor consumers. See
`KerberosEngine/Source/Assets/Asset.hpp`,
`AssetMetadata.hpp`, `AssetRegistry.hpp`,
`EditorAssetManager.hpp`, `RuntimeAssetManager.hpp`, and
`KerberosEngine/Source/Project/Project.cpp`.
Normal editor project loads create and activate an `EditorAssetManager`;
headless `Project::Load` callers may intentionally omit manager initialization
for project-state tests and must not use asset-manager APIs in that mode.

## Root assets versus generated sub-assets

Do not confuse a source asset with its generated library outputs.

- Root source metadata uses a source-relative `Filepath`.
- Generated entries use a cache-relative `LibraryPath`, point to the root with
  `RootSourceHandle`/`ParentHandle`, and have a stable `SubAssetKey`.
- glTF/GLB sources are imported as prefab root assets and can generate meshes,
  skinned meshes, materials, textures, skeletons, animations, and prefab
  subassets.
- Stable local keys are required to reuse sub-asset handles across rebuilds.
- Generated cache/staging outputs must not recursively become watched sources.
- Source files may live anywhere below the assets root; importers must not
  require user-facing folders such as `Assets/Prefabs`. Cache subdirectories
  are an internal organization choice only.

## Engine-bundled assets

`Assets/Builtin/BuiltinAssets.*` owns engine content that every project can
reference without copying files. It defines the primitive meshes (`Cube`,
`Sphere`, `Plane`, `Cylinder`, `Cone`, `Capsule`, `Torus`) with fixed asset
handles and builds their native `.kbrmesh` payloads procedurally. Missing or
outdated artifacts are written to
`EnginePaths::Assets()/Cache/Builtin/Meshes/<Name>.kbrmesh`.

`EditorAssetManager::EnsureBuiltinAssets` registers those artifacts as root
`Mesh` entries with `AssetSourceRoot::Engine` and `RootSourceHandle` equal to
the mesh handle. `Project::Load` calls it after registry deserialization, and
`EditorLayer::CreateProject` calls it before importing the start scene, so a
new project's persisted `AssetRegistry.kbrar` already references the bundled
meshes. The registration is idempotent, does not use the source scanner or
`.meta` files, and reserializes the registry only when an artifact or entry
changed.

Bundled handles are fixed constants (the `0x4B42524D4553480x` range) because
scenes serialize mesh handles; never renumber them. The artifacts are cache
data, not project sources, and must not be copied into projects. Engine-root
`LibraryPath` values resolve against the engine cache root in both
`EditorAssetManager` and `RuntimeAssetResolver`, which is what lets a project
store only the reference. `Builtin/Meshes/BuiltinMeshes.revision` records the
builder revision; bump `BuiltinMeshRevision` in `BuiltinAssets.cpp` whenever a
primitive's geometry, winding, UVs, or normals change so existing engine caches
regenerate instead of serving stale meshes. Regenerating an artifact requires
no project change because registry entries are reconciled by handle.

The active in-memory registry is `std::map<AssetHandle, AssetMetadata>`.
`AssetRegistry` also maintains a dense per-`AssetType` handle index (vector plus
handle-to-slot map) that is updated by `Add`/`Remove`/`Clear`; `GetAssetsOfType`
returns a span over that index without scanning the registry or rereading
`AssetRegistry.kbrar`. Treat metadata `Type` as immutable after insertion;
re-adding a handle through `Add` is the supported way to change its type.
`AssetRegistryTypes.hpp` contains a newer serialized-entry model that is not
the active in-memory representation; do not assume both models are equivalent.
`AssetRegistry.kbrar` is required persisted editor/runtime index state, but it
is derived and repairable: source `.meta` files own importer state and stable
source/subasset identity, while successful builds reconcile the registry's
handle-to-library metadata. Path lookups are linear and case-normalized.

## Source formats and import paths

`EditorAssetManager.cpp` currently defines source extensions for textures
(`.png`, `.jpg`, `.jpeg`, `.ktx`, `.ktx2`), cubemaps, FBX/OBJ/glTF/GLB models,
Kerberos scenes, WAV audio, materials, prefabs, animations, and AI state trees
(`.kbrai`).

There are two import concepts:

- `AssetImporter` is the legacy/direct object-loading switch used by
  `GetAsset()` and `ImportAsset()`.
- `ImporterRegistry`/`IAssetImporter` are build-pipeline importers used by
  `AssetBuildCoordinator`.

`GLTFPipelineImporter` performs real conversion and emits derived native
outputs. Its public root type is `Prefab`: a glTF file is the source input,
while the imported binary `.kbrprefab` artifact plus its `.kbrscene` manifest
are what runtime loading consumes. A scene must not resolve the glTF source
directly, and native cache prefabs must not be sent through the legacy YAML
`PrefabSerializer`.
The `.kbrscene` manifest stores the imported node graph (including node TRS),
the ordered joint node list for each supported skeleton, and one record for
each mesh primitive, including its generated mesh or skinned mesh index and
material index. Native glTF loading preserves source parent relationships,
applies node transforms, creates primitive child entities, assigns
`StaticMeshComponent::MeshMaterial` for static primitives, and adds a synthetic
instance root so files with multiple glTF roots remain grouped. For skinned
primitives it creates `SkinnedMeshComponent`s linked to the skeleton entity,
marks joint nodes with `JointComponent`, adds `SkeletonComponent` to the
skeleton node, and adds an `AnimatorComponent` containing all clips imported
for that skeleton. Legacy YAML prefabs do not receive this wrapper behavior.
glTF skeleton import topologically sorts joints, remaps vertex joint indices,
and stores per-joint rest TRS and inverse-bind matrices. Animation import
preserves all skeletal T/R/S channels, interpolation modes, keyframe times,
values, and cubic-spline tangents. Only the first skin in a glTF file is
supported; additional skins are reported and ignored.

Animation markers and events are authored in the source `.meta` (schema 3)
under `AnimationClips`, keyed by the clip's stable `LocalKey`/`SubAssetKey`
(`animation:<i>`). Each clip entry has `Markers` (`Time`, `Name`) and `Events`
(`Time`, `Duration`, `Name`, `Payload`, `FireInEditor`, `MinTriggerWeight`,
`Flags`, and optional `Parameters`). Event parameters are generic named typed
values (`Bool`, `Int`, `Float`, `Vector3`, `String`, `Asset`); the engine does
not assign gameplay meaning to names such as "Damage" or "Hitbox". The glTF
importer bakes events and parameters into `.kbranimation` version 3 after
rejecting non-finite values, clamping times to the clip range, and sorting by
time. Version 1 clips still load with empty marker/event lists; version 2 clips
load with events but no parameters. Editing this metadata must go through
`EditorAssetManager::SetAnimationClipMeta`, which persists the `.meta` and
force-reimports the source; the runtime re-resolves clips after the reimport.
Reordering glTF animations remaps `animation:<i>` keys, so keep clip names
visible when authoring events. The editor's Animation Editor panel is the
authoring UI for this metadata.
Authored prefabs are first-class `.kbrprefab` source assets. Schema version 2
stores the complete entity subtree as scene-style records (`Entity`,
`TagComponent`, `TransformComponent`, `HierarchyComponent`, scripts, and every
other component `SceneSerializer` supports) under `Prefab.RootEntity` and
`Entities`. `PrefabSerializer::SerializePrefabFromEntity` creates them from a
scene subtree: it clears the root's external parent, strips all
`PrefabInstanceComponent` markers (nested prefabs are flattened), and records
the source prefab handle as `BasePrefab`. The corresponding
`PrefabPipelineImporter` validates the document and copies it into the cache so
editor and runtime loading use a registry `LibraryPath`. Legacy v1 prefabs keep
the `PrefabEntityTemplate` path, and native glTF prefabs remain script-free and
use their imported entity templates.
`PrefabSerializer::BuildAuthoredInstance` parses the authored document,
assigns fresh UUIDs to every entity, and remaps internal references before
`Scene::InstantiatePrefab` deserializes it through `SceneSerializer`. Remapped
references include hierarchy parent/children, skeleton joints, skinned-mesh and
animator skeletons, ragdoll/socket skeletons, the grass interactor rigidbody,
AI blackboard entity values, top-level `EntityRef` script fields, and entity
references nested inside complex array/dictionary/struct script JSON (when the
script class schema is available). References whose UUID is not part of the
prefab are external and are preserved, so shared references such as player
entities keep working; per-instance external references must be rebound by
gameplay code after spawning. When the scene is running,
`Scene::InstantiatePrefab` creates script instances and runs `OnCreate` for
scripted prefab entities immediately. Both the asset-handle and the
loaded-`Ref<Prefab>` overload mark the returned instance root with a
`PrefabInstanceComponent` carrying the source handle (invalid for in-memory
prefabs created outside the asset manager). At runtime that component is
exposed to C# gameplay code.
Authored prefab entity records may also carry per-entity script records
(`PrefabScriptTemplate`: class name plus serialized field initializers).
Complex script fields (arrays, dictionaries, and user structs) persist their
managed JSON as the existing `Data` string and are preserved as opaque data
when the script class is unavailable. Legacy authored prefabs still use
`PrefabEntityTemplate::ToEntity`, which recreates the entity's
`ScriptComponent` and field initializers and reconciles them with the current
script class so removed fields are dropped and new fields get defaults. Legacy
prefab entity records also carry an optional joint index, an optional
skinned-mesh record with a prefab-local skeleton-entity reference, and an
`Animator` record (skeleton-entity reference, clip handles, and an `AutoPlay`
flag). `AnimatorComponentTemplate::AutoPlay` maps to
`AnimatorComponent::PlayOnStart` and the initial `IsPlaying` state when the
template is instantiated.
The importer also emits one native material record per glTF material (named
after the material, not just its index) and one `.ktx2` texture artifact per
referenced image. Material records reference their textures by image index so
runtime loading can resolve the corresponding `texture:<imageIndex>`
sub-assets. Decoded glTF images are flipped vertically before encoding to KTX2
so they match the renderer's sampling convention; this is the same flip
`TextureImporter::LoadTextureData` applies to standalone images and cubemap
faces. The combined glTF `metallicRoughnessTexture` is bound to both the
metallic and roughness material slots; shaders read roughness from the G
channel and metallic from the B channel (R and A are unused), per the glTF 2.0
spec. Texture color space follows glTF slot semantics: base color and emissive
images are encoded as sRGB formats (hardware-decoded to linear on sampling)
while normal, metallic-roughness, and occlusion images stay linear. Images
referenced by no material slot default to sRGB; an image used by both color
and data slots is encoded as sRGB with a warning. Raster texture sources use
the `TextureSrgb["source"]` value from their source `.meta` (default sRGB)
because raster formats cannot reliably describe their color space; KTX/KTX2
sources self-describe via their embedded format. Multi-face `.kbrcubemap`
descriptors pass their `IsSRGB` option through `LoadTextureData`, so 8-bit
color faces get an sRGB format, 16-bit color faces are linearized, and HDR
faces stay `RGBA32F`; `TextureCube` then uses each face's specification
directly. KTX2 inputs are also checked for a DFD sRGB transfer function with a
UNORM `vkFormat` (common in cubemaps converted from PNG), and the loader
reinterprets the view as sRGB in that case.
Authored `.kbrmat` materials warn when a normal/metallic/roughness/AO slot is
sRGB or an albedo/emissive slot is linear; fix the texture's sRGB import option
in the texture inspector rather than changing shader math.

glTF material color factors are linear by specification and are loaded with
`Material::ColorEncoding::Linear`; authored `.kbrmat` factors are sRGB and are
converted by the renderer. Do not apply an sRGB-to-linear conversion to glTF
`baseColorFactor` or `emissiveFactor` again.

All artifacts produced by a glTF import are written under a per-source cache
namespace derived from the source path relative to the assets root (extension
stripped), e.g. `Models/FlightHelmet/glTF/FlightHelmet/...`. This guarantees
one source's cache entries never overwrite another source's, even when two
glTF files share the same stem. Within that namespace, sub-asset file names
are readable hints rather than bare indices: meshes use
`mesh_<m>_<p>[_<meshName>]`, skinned meshes use
`skinnedmesh_<m>_<p>[_<meshName>]`, textures use
`texture_<i>[_<imageName>]`, and materials/skeletons/animations use their glTF
name with an index fallback.
The leading index tokens are the source of the stable `SubAssetKey`
(`mesh:<m>_<p>`, `skinnedmesh:<m>_<p>`, `texture:<i>`, etc.), so the readable
suffix never changes sub-asset identity. Skeleton, animation, and skinned-mesh
artifacts also store their `LocalKey` and source index internally; the pipeline
importer reads identity from those headers instead of relying on file names.

`TexturePipelineImporter` converts texture sources into cached `.ktx2`
artifacts so runtime loading only consumes KTX2. Raster images are decoded
(flipped) and encoded; KTX1 sources are converted with the `ktx2ktx2` tool;
KTX2 sources are copied as-is. Raster loading preserves 16-bit integer data
(`R16`/`RG16`/`RGB16`/`RGBA16`) and loads HDR `.hdr` sources as `RGBA32F`; it no
longer funnels those through the 8-bit decoder. Vulkan has no 16-bit
UNORM+sRGB format, so 16-bit color is linearized during import and marked with
`TextureSpecification::SourceSrgb`; the KTX2 encoder stores that intent under
the `KBR_SourceSrgb` key. `KTX2Encoder` writes the base level only; the runtime
texture loader generates a full chain with `vkCmdBlitImage` when a texture
arrives with one level, and uploads authored levels unchanged when present.
Each texture source gets its own cache
namespace that keeps the source extension (e.g. `Textures/foo.png/foo.ktx2`),
so same-stem sources such as `foo.png` and `foo.ktx2` never overwrite each
other. Generated artifacts live only in the cache, never in the source tree,
so they are never rescanned as sources.

`StandaloneAssetPipelineImporter` remains a lightweight adapter for the
non-texture single-file sources (FBX/OBJ, audio, animations, cubemaps): it
supplies extension/type/build registration but emits no cache payload. Do not
describe it as a full format converter; add a format-specific pipeline importer
when a format gains cache conversion.

`PrefabPipelineImporter` handles authored `.kbrprefab` sources. It validates
the prefab document with `PrefabSerializer::ValidatePrefab` and copies the
source YAML into the cache at the source-relative path, so `RuntimeAssetLoader`
never reads the project source tree. Native glTF prefab artifacts are produced
by `GLTFPipelineImporter` and never pass through this importer. A stale
`ImporterType::Standalone` metadata entry migrates automatically because the
build coordinator rebuilds when the importer type or version changes.

`MaterialPipelineImporter` handles `.kbrmat` authored materials. It copies the
YAML source into the cache at the source-relative path (for example
`Materials/armor.kbrmat`) and records that as the root `LibraryPath`, so editor
and runtime material loading always consumes an imported artifact rather than
reaching back into the source tree. Material texture slots serialize stable
`Texture2D` asset handles (`0` means unset); `MaterialImporter` resolves those
handles through the active asset manager and loads the texture artifacts. It
must not call `Texture2D::FromFile` on source or legacy paths; unresolved or
non-handle references are warnings that leave the slot empty. `SaveMaterial`
writes handles for registered `Texture2D` assets.

`AIStateTreePipelineImporter` handles authored `.kbrai` AI state-tree documents.
It validates the document with `AIStateTreeSerializer` and copies the source
YAML into the cache at the source-relative path, so `RuntimeAssetLoader` always
consumes the registered `LibraryPath`. The imported root type is
`AssetType::AIStateTree`; `AIStateTreeAsset` stores the editable
`AIStateTreeDocument` plus the compiled `AIStateTree`. Asset trees are
registered with `AIStateTreeOrigin::Asset` only when their document name does
not shadow a native/script tree; entity components bind to the asset directly
through `AIStateMachineComponent::TreeAsset`, which takes precedence over
`TreeName`.

Deferred texture features (not yet implemented):
- `KTX2Encoder` writes only the base level. Runtime loading generates a full
  chain with `vkCmdBlitImage` when the format supports blit+linear filtering;
  compressed KTX2 inputs and formats without those features stay at their
  authored level count.
- 16-bit and HDR loading is implemented for standalone raster sources. glTF
  raster images still pass through tinygltf's 8-bit decode; KTX2 images embedded
  in or referenced by glTF keep their embedded format.
- The cubemap pipeline (`.kbrcubemap`) still uses the no-payload standalone
  adapter and is not converted to cache artifacts yet. The editor loads these
  sources directly through `RuntimeAssetLoader` (`TextureCube` case) so
  `EnvironmentComponent` works in-editor; packaged runtime cubemaps still need a
  cache-payload importer. A `Path` entry must point at KTX2; six-face
  descriptors can use HDR/LDR raster faces. Relative `Path`/face references are
  resolved beside the `.kbrcubemap` first and fall back to the authored path
  for older project-root-relative descriptors, so descriptors do not depend on
  the process working directory. Equirectangular HDR-to-cubemap conversion is
  not implemented.
- The legacy `TextureImporter`/`AssetImporter` direct-loading path remains in
  the codebase.
- The sRGB import option is editable only for raster sources. Authored KTX/KTX2
  files self-describe sRGB through their `vkFormat` (and, for converted files,
  the DFD transfer function); a future read-only sRGB display is planned for the
  inspector.

Importer extension lookup normalizes the leading dot and case. Unknown file
types must not silently become `Texture2D`; preserve explicit error/warning
behavior when changing type classification.

`AssetTypeFromString` accepts the legacy serialized names `Skin` and
`AnimationClip` as aliases for `Skeleton` and `Animation` so projects written
before the rename continue to load. New data should use the canonical names.

## Known glTF import limitations

The glTF pipeline currently handles opaque, single-UV, unanimated
metallic-roughness content. Valid glTF files using the following are not yet
imported, or are imported lossily:

- Per-texture `texCoord` indices beyond `TEXCOORD_0` (lightmaps, multi-UV).
- `COLOR_0` vertex colors and `TEXCOORD_1+` attribute sets.
- Morph targets and `weights` animation channels.
- Multiple skins per glTF file; only the first skin is imported for now.
- Non-joint node animation channels outside the supported skeleton are skipped.
- `doubleSided` material settings (glTF `alphaMode`/`alphaCutoff` are imported).
- `TANGENT` is generated during glTF import when a primitive omits it or
  supplies degenerate tangents, using positions, normals, UVs, and indices. If
  UVs are absent, the generated tangent basis falls back to an arbitrary basis
  orthogonal to the normal; normal maps on such meshes are not correctly
  oriented. Bump the importer version when changing this behavior so cached
  meshes rebuild. The generator lives in `Assets/Formats/MeshTangents.hpp` and
  is shared with the procedural engine-bundled meshes, so both paths produce
  the same handedness convention.
- Texture sampler wrap/filter modes and `KHR_texture_transform`.
- Raster glTF images decode at 8-bit; KTX2 images keep their embedded format
  (including 16-bit/HDR when authored that way).
- Draco / meshopt mesh compression and `KHR_materials_*` extensions.
- Multiple scenes per file and punctual lights (`KHR_lights_punctual`).

Extend the importer deliberately rather than assuming full glTF coverage.

## Metadata, registry, and staleness

Registry entries carry an `AssetSourceRoot` (`Project` or `Engine`) serialized
as the `SourceRoot` field; missing values default to `Project` so older
registries stay readable. `AssetUri` (`Assets/AssetUri.hpp`) formats and parses
`project::/<rel>` and `engine::/<rel>` URIs, which are the authoring/tooling
form of `(SourceRoot, relative path)`. Project assets resolve against
`Project::GetAssetDirectory()`; engine assets (when registered) resolve against
`EnginePaths::Assets()` and their artifacts against the engine cache root
(`EditorAssetManager::GetEngineCacheRoot()`). `EditorAssetManager` and
`RuntimeAssetResolver` both pick the cache/library root per `SourceRoot`.

`AssetMetaService` owns source `.meta` files. Metadata includes schema version,
source handle, importer type/version, source hash, and sub-asset handle/key
records. Missing metadata is created; writes use a temporary file and rename.
Meta files are named by appending `.meta` to the full source filename (e.g.
`foo.png.meta`, `foo.ktx.meta`), so sources that share a stem get distinct
metadata. Older stem-named metas (e.g. `foo.meta`) are not migrated
automatically; renaming them is a manual/offline operation.
`AssetStalenessEvaluator` checks force rebuilds, source existence/hash, and
registry completeness, and the build coordinator additionally verifies that
artifact-producing importers have a root `LibraryPath` and an existing root
artifact. Generated sub-asset output existence is not currently fully
validated, so changes involving cache artifacts should address that gap
deliberately. `EditorAssetManager::EnsureAssetMetas` also removes stale root
entries for a source path when a regenerated `.meta` uses a different source
handle, including that stale root's generated subassets, so path lookup cannot
keep resolving to an obsolete import.

Import options also live in the `.meta` (`AssetMetaFile::TextureSrgb`), a map
from a stable key to an sRGB boolean. glTF sources use `texture:<imageIndex>`
keys; a standalone texture source uses the key `source`. Importers materialize
derived defaults into this map on first import (so a glTF's slot-derived sRGB
choices persist until the user changes them) and the build coordinator writes
the importer's materialized map back to the `.meta`. The inspector panel edits
these values and applies them via
`EditorAssetManager::SetTextureSrgbOptions` (which persists the `.meta` and
force-rebuilds via `ReimportAsset`, evicting cached loaded artifacts).

`AssetBuildCoordinator` serializes builds, finds the registered importer,
ensures metadata, evaluates staleness, imports into a staging transaction,
commits outputs, updates metadata, reconciles obsolete generated entries, and
updates the registry. `EditorAssetManager::ImportAsset` persists the resulting
registry. `EditorAssetManager::BuildAssets` also persists the registry when any
source is rebuilt, so pipeline migrations repair previously persisted entries
during project load. For artifact-producing importers, the build coordinator
treats a missing root `LibraryPath` or missing root artifact as stale even when
the source meta is current; `Standalone` sources without payload are exempt.
Preserve stable handles and avoid partial registry updates on failed builds;
stale registry data must be repaired from successful metadata/build results
rather than treated as authoritative.

## File watching and events

`AssetFileWatchService` normalizes paths/extensions, filters paths outside the
assets root, ignores hidden/cache/staging components, debounces events, and
converts filewatch notifications into Added/Modified/Removed/Renamed events.
Its callback runs off the main thread. `EditorAssetManager` must hand events
to the application main-thread queue and guard queued callbacks with its
lifetime flag.

Removal must remove the root and associated generated sub-assets from both the
loaded cache and registry. Rename must update registry paths and rebind the
source `.meta` file before rebuilding the new path. Deletion currently does
not automatically remove stale `.meta` or cache files; do not assume cleanup
is complete.

`AssetSourceScanner` recursively scans normalized source extensions and skips
hidden paths, cache/staging directories, and `.meta` files. Keep initial
scanning and watcher filtering based on the same source policy.

## Editor/runtime integration

`EditorAssetManager::GetAsset()` must load through the imported artifact loader
using registry `LibraryPath` values. Native glTF prefab records resolve their
generated mesh handles through registry `RootSourceHandle` and
`SubAssetKey`. It must not call the legacy `AssetImporter` source-loading
switch. `ImportSource`/build operations are the only source ingestion path;
the returned root handle represents the imported prefab or other imported
artifact, not a live source-file object.

Source-backed types (`IsSourceBackedAssetType`: audio and cubemaps) are the
exception: their standalone importers emit no cache payload, so the editor
treats the registered source file as the loadable data.
`EditorAssetManager::IsAssetHandleValid` accepts such a handle while
`(SourceRoot == Engine ? EnginePaths::Assets() : AssetsRoot) / Filepath`
exists, and `EditorAssetManager::GetAsset` resolves that source path and lets
`RuntimeAssetLoader` load it (audio through the audio manager, cubemaps through
`CubemapImporter`). The asset browser tracks "loadable data exists" rather than
artifact existence, so these assets show `Ready` and can be dragged onto
`AssetPicker` fields. Packaged runtime projects still require cache payloads
for these types. Do not broaden this to artifact-producing types: a missing
artifact there is a real build failure.

`AssetManagerBase::GetArtifactPath(handle)` resolves the imported cache
artifact (`LibraryPath` against the editor/runtime cache root, or the runtime
resolver's resolved path). It is the supported path for CPU consumers that
must read imported data directly instead of using a loaded GPU asset, such as
heightmap baking. It returns an empty path for invalid handles, missing
artifacts, and sources without a payload.

`RuntimeAssetManager` owns a registry snapshot and resolves runtime entries
only through their imported `LibraryPath`. It must not retain an editor-manager
pointer, fall back to `Filepath`, invoke source importers, or mutate metadata.
Invalid handles are errors rather than defaulting to an unrelated asset type.
Both managers expose `GetAssetsOfType` (backed by the registry's dense type
index) through `AssetManagerBase` and the `AssetManager` facade; UI code should
use that query instead of scanning the registry or walking the filesystem when
it needs assets of a particular type.
The runtime loader supports textures, meshes, skinned meshes, materials,
skeletons, animations, audio, cubemaps, and prefabs. Add loaders explicitly
and preserve unsupported-asset errors until they exist.
`RuntimeAssetLoader` recognizes native prefab payloads first, then loads
authored `.kbrprefab` YAML through `PrefabSerializer`. Authored prefabs set
`Prefab::Format == PrefabFormat::Authored` and keep the scene-style document in
`Prefab::AuthoredYaml`; native imports set `PrefabFormat::Native` and keep using
the local-index `Entities` templates.
glTF imports emit native texture artifacts: each referenced image is
imported as a `.ktx2` file under `Textures/` (via `KTX2Encoder`/`KtxConversion`)
and registered as a `Texture2D` sub-asset keyed `texture:<imageIndex>`. Native
material records carry the base color, metallic, roughness, and emissive
factors plus per-slot texture references by image index. They also carry the
glTF `alphaMode` (`OPAQUE`/`MASK`/`BLEND`) and `alphaCutoff`, which
`RuntimeAssetLoader` maps to `Material::AlphaMode`/`AlphaCutoff`. Native
records written before this field existed fall back to treating base-color
alpha below one as `BLEND`. `GLTFPipelineImporter::Version` is bumped when the
record schema or derived material semantics change so existing projects
re-import. `LoadNativeMaterial`
resolves those references through the registry (`RootSourceHandle` +
`SubAssetKey`) and loads the matching textures. Authored YAML material files
are loaded from their cached copies through `MaterialImporter`; their texture
slots are asset handles resolved through the active manager, so the material
reader no longer depends on source paths or the legacy texture loader.

Editor UI glyphs live under `KerberosEditor/Assets/Editor/Icons` and are loaded
directly through `TextureImporter` by the editor's `EditorIcons` widget; they
are not a user-facing project asset type. The editor asset manager may still
create `.meta` files for them when the engine asset root is scanned, which is
expected.

The asset browser is `KerberosEditor/Source/Windows/AssetsPanel.cpp`. It
enumerates the filesystem, looks up handles, previews textures, opens files,
supports drag/drop payloads, and edits materials. Drag/drop payloads use
`AssetDragPayload` and carry both the selected handle and its root source
handle; consumers must decode through `ReadAssetDragPayload` rather than
casting the payload to a bare handle. Refreshing its content list must not
occur while iterating it.

## Validation

Configure/build from the repository root:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

For asset changes, validate initial source scanning and watcher add/modify/
remove/rename behavior, metadata/registry persistence, extension normalization,
and glTF sub-asset handle reuse. For authored prefab changes, run
`KerberosEngineTests --gtest_filter=*Prefab*` and confirm the v2 document
round-trips, internal entity references remap per instance, external references
are preserved, the pipeline importer copies the source into the cache, and
`RuntimeAssetLoader` returns an authored prefab. For bundled asset changes, run
`KerberosEngineTests --gtest_filter=BuiltinAssets.*` and confirm a project load
regenerates missing artifacts and persists `SourceRoot: 1` registry entries.
Keep this context file updated whenever the asset architecture or any of these
invariants changes.
