# Audio system context

Applies to `KerberosEngine/Source/Audio/**`,
`KerberosEngine/Source/Scene/Components/AudioComponents.hpp`,
`KerberosEngine/Source/Audio/AudioSystem.*`, audio portions of
`Scene/Scene.*`, `Serialization/SceneSerializer.*`, and
`Scripting/ScriptInterface.*`.

## Ownership and layering

- `Application` owns the single application-wide `AudioManager` and calls
  `Init`/`Shutdown`. Do not create an `AudioManager` in `Scene` or `AudioSystem`;
  switching or recreating scenes must not recreate the audio device.
- `AudioManager` is the backend/mixer layer. It owns live voices (`ma_sound` in
  the miniaudio backend), voice IDs, buses, listener state, and reaps finished
  voices in `Update`. It never sees entities, transforms, components, or
  scripts.
- `Scene` owns one `AudioSystem` by value. `AudioSystem` is the ECS bridge: it
  maps entity handles to voice IDs, reads component/transform state, selects the
  listener, routes script playback, and stops scene-owned voices. It fetches the
  manager through `Application::TryGet()` and must tolerate a null manager
  during shutdown/headless tests.
- `Sound` is an asset only (`Name`, source `Filepath`). It has no playback
  methods. Playback settings live on voices/components, never on the asset.

## Voices and identity

- `AudioVoiceID` is a monotonic 64-bit manager ID; `0` / `InvalidAudioVoiceID`
  is invalid. IDs are never reused, so stale script handles fail safely.
- One asset can have any number of simultaneous voices (multiple entities,
  repeated `Audio.Play`/`Play3D`, overlapping one-shots).
- The manager stores voices in
  `unordered_map<AudioVoiceID, std::unique_ptr<Voice>>`. `ma_sound` must stay at
  a stable address because the miniaudio node graph points into it; never store
  it by value in a movable container.
- `AudioSystem::Update` calls `AudioManager::Update()` once per frame to reap
  ended voices. It then treats `IsVoiceValid == false` as "voice finished".

## Scene state

`AudioSystem` keeps `SourceState` per entity/component kind (`2D` and `3D`
separate maps). A state can exist while its `Voice == 0`: this records that
`PlayOnStart` has already been consumed, so a one-shot component does not
restart after finishing. State is erased on entity destruction or component
removal. The runtime scene is a `Scene::Copy` of the editor scene, so editor
`PlayOnStart` consumption never affects Play/Simulate. `Scene::StopAll` stops
scene voices on run/simulation stop and on scene destruction without clearing
the state maps.

Do not store voice handles in `AudioSource2DComponent` or
`AudioSource3DComponent`: component copies, duplication, prefabs, and
serialization would copy stale handles. `IsPlaying` is a runtime-only,
non-serialized mirror updated by `AudioSystem`.

## Listener and coordinate conventions

Listener priority in `AudioSystem::UpdateListener`:

1. first entity with `AudioListenerComponent` + `TransformComponent`,
2. in Edit/Simulate only: the editor camera passed as fallback,
3. the primary scene camera (`CameraComponent.IsPrimary`),
4. any fallback camera, else origin.

Camera/listener forward is local `-Z`; up is world `+Y` from the transform.
3D source cone direction uses gameplay-entity local `+Z` (movement/model
forward). Listener velocity and 3D source velocity are estimated from previous
frame positions, clamped to 100 units/s, and suppressed across teleports (more
than 5 units in one frame) to avoid Doppler spikes. `AudioSystem` passes world
positions directly to the right-handed miniaudio engine.

## Playback API

- Persistent emitters: `AudioSource2DComponent` (non-spatial) and
  `AudioSource3DComponent` (spatial, attenuation/cone/Doppler settings). Both
  support one sound per component with `Loop`, `PlayOnStart`, `Volume`, `Pitch`,
  `Bus`, and runtime `IsPlaying`. For multiple persistent emitters on one
  entity, use child entities; for any number of overlapping one-shots, use the
  script API.
- Fire-and-forget C#: `Audio.Play` / `Audio.Play2D(sound, volume, pitch)` and
  `Audio.Play3D(sound, position, volume, pitch)` return an `AudioVoiceID`
  handle; `Audio.Stop(handle)` stops it. C# callbacks route through the active
  scene's `AudioSystem::PlayOneShot2D/3D` so scene stop can stop them. Native
  `Audio_PlaySound`/`Audio_PlaySound3D`/`Audio_StopSound` live in
  `ScriptInterface.cpp` and match the appended entries at the end of
  `NativeCallbackTable` and `InternalCalls.cs` in the same order.
- `AudioSource*Component` scripting callbacks mutate component state;
  `Volume`, `Pitch`, and `Loop` changes are pushed to the active voice on the
  next `AudioSystem::Update`. `MinDistance`/`MaxDistance` and the other 3D
  attenuation settings are read when a voice starts; restart the source to
  apply structural changes while playing.
- Playback UI/inspector fields are authored in `HierarchyPanel.cpp` and
  serialized with optional-key deserialization (`ReadOptional`) so older `.kerberos`
  scenes load with defaults. `IsPlaying` is never serialized.

## Backends

- Miniaudio (`MiniaudioAudioManager`) is the active backend (`KBR_USE_MINIAUDIO`
  in `KerberosEngine/CMakeLists.txt`). It creates an engine, Sfx/Music/Ui sound
  groups, supports spatialized voices via `ma_sound_set_positioning`,
  attenuation model, min/max distance, rolloff, cone, Doppler, listener
  position/direction/up/velocity, and `ma_sound_at_end` reaping. It sets
  volume/pitch/loop and initial transform before `ma_sound_start`.
- XAudio2 (`XAudio2AudioManager`) is a compile-only Windows fallback. It
  implements voice creation, WAV loading, 2D playback, volume, pitch, and
  lifetime; listener/3D setters are intentional no-ops. Do not rely on it for
  spatialization.
- Miniaudio currently provides OpenAL-style panning/attenuation, not HRTF or
  occlusion. A future HRTF implementation belongs on the CPU audio thread (for
  example as a custom `ma_node`), not in the Vulkan frame loop.

## Validation

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
dotnet build <project>/Assets/Scripts/<Assembly>.csproj -c Debug --nologo `
  -p:KerberosEnginePath=<repo>/KerberosEditor
```

- Run `KerberosEngineTests --gtest_filter="*Prefab*:*SceneTransform*"` after
  component/serialization changes.
- Launch the editor with `--project <project> --automation-port <port>
  --headless`, open a scene, switch `scene.mode` to `play`, wait, then switch
  back/`app.quit`; check `KerberosRenderer.log` for miniaudio init/decode errors.
- Manually verify with a test tone: source at +X pans right, listener facing
  `-Z`, listener rotation flips the side, two entities sharing one `Sound` play
  independently, `Audio.Play3D` uses the passed world position, and entity
  destruction/play-stop/`scene.mode edit` leaves no continuing voice.
