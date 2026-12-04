# Runtime benchmarking and automation

The editor exposes a runtime automation endpoint so an external CLI or AI
agent can drive scenes, cameras, renderer settings and measurements while the
normal windowed editor is running. This is not a headless mode: Vulkan, ImGui,
the asset watcher and all editor systems stay live.

## Build and launch

Use an optimized build for measurements:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-release --target KerberosEditor
```

Launch the editor with a project and the automation endpoint:

```powershell
out\build\vs2026\KerberosEditor\Release\KerberosEditor.exe `
  --project KerberosEditor\TestProject.kbrproj `
  --automation-port 45454 `
  --automation-port-file Benchmarks\runtime\control.json `
  --present-mode immediate
```

`--automation` uses the default port `45454`. Choose a free port when starting
multiple instances; the driver picks one automatically. The server binds only
to IPv4 loopback (`127.0.0.1`). The first launch may trigger a Windows Firewall
prompt.

Command-line arguments:

| Argument | Meaning |
|---|---|
| `--project <path>` | Startup project file. Required with automation. |
| `--automation` | Enables the endpoint on port 45454. |
| `--automation-port <n>` | Enables the endpoint on a specific port. |
| `--automation-port-file <path>` | Writes `{pid, port, ready, build, ...}` when listening. |
| `--present-mode <mode>` | `immediate`, `mailbox` or `fifo`; useful for uncapped measurements. |
| `--headless` | Hidden window; still a real Vulkan context. |

## Protocol

Newline-delimited JSON over TCP. One request per line:

```json
{"id": 1, "cmd": "scene.open", "args": {"path": "Scenes/GrassDemo.kerberos"}}
```

Response:

```json
{"id": 1, "ok": true, "result": { ... }}
```

Errors use `ok: false` and an `error` string. Handlers run on the application
main thread; the socket thread only transports requests. Long operations are
started with `benchmark.start` and polled with `benchmark.status`.

## Commands

### Application

| Command | Description |
|---|---|
| `ping` | Liveness check. |
| `help`, `commands.list` | Lists registered commands. |
| `app.info` | Build, project, device, driver, present mode, sizes, capabilities. |
| `app.quit` | Replies, then closes the editor on the next frame. |
| `app.fixed_timestep` | `{enabled, delta_time}` fixed frame delta override. |
| `profiler.snapshot` | Latest completed CPU/GPU/render snapshot. |

### Scenes

| Command | Description |
|---|---|
| `scene.list` | Scenes under the project asset directory. |
| `scene.open` | `{path}`; relative paths resolve against `Assets/`. |
| `scene.info` | Path, mode, entity/component counts, sizes. |
| `scene.bounds` | World-space mesh AABB (`min`, `max`, `center`, `size`). |
| `scene.mode` | `{mode: "edit" \| "simulate" \| "play"}`. |
| `scene.pause` | `{paused: bool}`. |
| `scene.stop` | Returns to Edit and discards the runtime scene copy. |

### Camera and viewport

| Command | Description |
|---|---|
| `camera.get` | Editor camera position, yaw, pitch, FOV, near/far. |
| `camera.set` | `{position, pitch, yaw, fov}`. |
| `camera.look_at` | `{position, target, fov}`. |
| `camera.frame` | Frames `scene.bounds`; optional `direction`, `padding`. |
| `viewport.set` | `{resolution: [w, h]}` pins the render resolution. |
| `viewport.reset` | Returns to the ImGui viewport size. |

Camera commands are rejected in Play mode; Play uses the scene's primary
camera. `viewport.set` decouples the measured resolution from the window layout
and dock state.

### Settings

`settings.list` returns every registered setting with type, current/default
value, range or enum labels, category, description and availability. Example:

```json
{
  "name": "renderer.gtao.enabled",
  "category": "Ambient Occlusion",
  "type": "bool",
  "value": true,
  "default": true,
  "available": true
}
```

| Command | Description |
|---|---|
| `settings.list` | Optional `{filter}` matches name/category. |
| `settings.get` | `{names: [...]}` or all values. |
| `settings.set` | `{values: {name: value, ...}}`. |
| `settings.snapshot` | Current values as one object. |
| `settings.restore` | Restores `{values}` or the object itself. |
| `settings.reset` | Restores registered defaults. |

Settings wrap the renderer's existing globals (`Renderer::Get*()`), so the
editor Debug window and automation observe the same state. Unavailable settings
(for example ray tracing on a device without support) report a reason and
cannot be set.

### Benchmark

`benchmark.start` accepts:

```json
{
  "runId": "grass-demo__baseline__r1",
  "label": "grass-demo__baseline__r1",
  "scene": "Scenes/GrassDemo.kerberos",
  "variant": "baseline",
  "repeat": 1,
  "mode": "edit",
  "reloadScene": false,
  "resolution": [1920, 1080],
  "fixedDeltaTime": 0.0166667,
  "settleFrames": 8,
  "warmupFrames": 120,
  "sampleFrames": 600,
  "settings": { "renderer.gtao.enabled": false },
  "camera": { "mode": "auto", "direction": [1, 0.55, 1], "padding": 1.25 },
  "outputCsv": "C:/bench/raw/run.csv",
  "metadata": { "sceneName": "grass-demo", "config": "thesis-baseline" }
}
```

`benchmark.start` applies the scene, camera, settings and mode, waits
`settleFrames`, discards `warmupFrames`, then records `sampleFrames` completed
frames. It restores the previous settings, fixed timestep and viewport override
after the run. Use `benchmark.status` until `running` is false, then
`benchmark.result`. `benchmark.cancel` restores state without producing a
result.

## Metrics

CPU scopes (main thread, measured only during a benchmark):

- `update`, `scene_update`, `editor_camera`, `scene_render_queue`
- `ui_build`, `ui_render`
- `draw`, `vk_wait_fences`, `vk_acquire`, `vk_record`, `vk_submit`, `present`

GPU values come from the renderer's existing timestamp query pool:

- `gpu.frame_ms` plus depth prepass, shadow, omni shadow, light culling, opaque,
  grass, particles simulate/draw, transparent, transparency resolve, bloom,
  ambient occlusion, anti-aliasing, tonemapping, upscaling and game UI.
- `gpu.untimed_ms` is `frame - sum(timed passes)` (skinning and other
  untimestamped work).

Derived metrics:

- `cpu.frame_ms`: wall time between frame starts.
- `cpu.active_ms`: measured main-thread work, excluding the fence wait and swapchain acquire. Prefer this over `cpu.frame_ms` when presentation is throttled.
- `cpu.active_no_ui_ms`: `cpu.active_ms` without the editor ImGui build/render scopes.
- `cpu.unaccounted_ms`: frame time not covered by the measured scopes.
- `fps.1pct_low`: `1000 / p99(cpu.frame_ms)`.

Additional per-sample data: render object/material/vertex/face counts, point
shadow candidates/casters, fragment shader invocations, VRAM usage/budget and
the GPU source frame. Each run also reports process CPU time and an approximate
CPU-core utilisation over the sampling window.

Important details:

- `GPUTimings.FrameMilliseconds` measures the scene render graph. The editor
  ImGui overlay and presentation are not included.
- GPU timestamps resolve with frames in flight; every sample records
  `gpuSourceFrame` and the aggregates are aligned over many frames.
- FIFO presentation can cap CPU frame time. `app.info.present_mode` reports the
  actual mode.
- Debug builds include validation and no optimization; they are rejected by the
  driver unless explicitly allowed for smoke tests.

## Driver and result files

```powershell
.\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\smoke.json
.\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\thesis-baseline.json -Build
.\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\thesis-baseline.json -Compare Benchmarks\baselines\before.csv
```

The driver chooses a free port, launches the Release editor from its executable
directory, waits for the port file, sets the resolution, runs
`scene × variant × repeat`, writes the results, then quits the editor. Set
`"presentMode": "immediate"` in a config for uncapped measurements; otherwise a
display refresh rate can quantize `cpu.frame_ms` even though `cpu.active_ms`
and the GPU timings stay valid.

Output layout:

```
Benchmarks/results/<timestamp>_<name>/
  manifest.json      # git, GPU, driver, host, config, resolution
  config.json
  runs.csv           # one row per run, key metric mean/p95
  summary.csv        # long format: run × metric × statistic
  summary.md         # per-run tables
  thesis-summary.md  # repeat mean/stddev + feature deltas
  comparison.md/.csv # with -Compare
  frames/<run>.csv   # per-frame raw samples
  raw/<run>.json     # full benchmark.result payload
  logs/KerberosRenderer.log
```

The per-frame CSV contains every CPU scope, every GPU pass, render/pipeline
statistics and VRAM. `summary.md` includes CPU/GPU frame times, FPS, 1% low,
untimed GPU time and a per-pass breakdown. `thesis-summary.md` aggregates the
repeats (mean and standard deviation), adds feature deltas relative to the
baseline variant, and can also be regenerated from the raw results:

```powershell
.\Scripts\Benchmark\Summarize-Thesis.ps1 -ResultDirectory Benchmarks\results\<run>
```

## Interactive CLI

```powershell
.\Scripts\Automation\Kbr.ps1 status
.\Scripts\Automation\Kbr.ps1 scenes
.\Scripts\Automation\Kbr.ps1 scene Scenes/GrassDemo.kerberos
.\Scripts\Automation\Kbr.ps1 settings gtao
.\Scripts\Automation\Kbr.ps1 get renderer.upscaling.mode
.\Scripts\Automation\Kbr.ps1 set renderer.gtao.enabled=false
.\Scripts\Automation\Kbr.ps1 camera frame
.\Scripts\Automation\Kbr.ps1 viewport 1920 1080
.\Scripts\Automation\Kbr.ps1 entities Player
.\Scripts\Automation\Kbr.ps1 select Player
.\Scripts\Automation\Kbr.ps1 shot out\shots\editor.png window
.\Scripts\Automation\Kbr.ps1 shot out\shots\viewport.png viewport
.\Scripts\Automation\Kbr.ps1 bench --warmup 120 --frames 600 --out Benchmarks\results\cli.csv
.\Scripts\Automation\Kbr.ps1 quit
```

The default port is `45454`; use `-Port` or `-PortFile` to target another
instance.

## Screenshots

The endpoint can write PNG screenshots without a desktop capture tool. Two
sources are available:

| Command | Description |
|---|---|
| `screenshot.capture` | `{path, source}`; `source` is `viewport` (default) or `window`. |
| `screenshot.status` | Pending/path/error/size of the last window capture. |

`source = "viewport"` reads the display-referred composited output image
including the game UI overlay. It is independent of the editor window, so
`viewport.set` can pin a 2560x1440 or 4K render for crops. The command returns
the written image size.

`source = "window"` captures the next composited swapchain frame including the
whole editor ImGui layout. It is asynchronous: the handler queues the capture
and returns `queued: true`; poll `screenshot.status` until `pending` is false
and check `error` and `width`/`height`. The PNG is written to a temporary file
and renamed, so a watcher never sees a partial image.

Supporting editor commands for reproducible figure layout:

| Command | Description |
|---|---|
| `window.set_size` | `{width, height}`; resizes the client area. |
| `ui.layout` | `{preset}`; `default` or `screenshot` dock layout. |
| `ui.panel` | `{name, visible}`; shows/hides `Debug` or `Console`. |
| `ui.window_rect` | `{title, x, y, width, height}`; places a floating window. |
| `ui.open_material_editor` | `{path}`; opens a `.kbrmat` source in the material editor. |
| `ui.open_ai_editor` | Optional `{path}`; opens the AI state-tree editor. |
| `ui.asset_browser` | `{path}`; sets the asset-browser directory. |
| `scene.entities` | Optional `{filter}`; name, UUID, transform, component tags and parent. |
| `entity.select` | `{name \| uuid}`; selects an entity in the hierarchy. |
| `entity.transform` | `{name \| uuid, translation?, rotation?, scale?}`; recalculates transforms. |

The thesis figure driver uses these commands end to end:

```powershell
.\Scripts\Thesis\Capture-Figures.ps1
.\Scripts\Thesis\Capture-Figures.ps1 -Only editor-overview,material-editor
```

It launches the editor, prepares the screenshot layout, captures the mandatory
and recommended figures, and writes them to the thesis figures folder. Use the
Release build and pass `-EditorExe`, `-ProjectPath` or `-OutputDirectory` when
the defaults do not match the machine.

## Measurement caveats

- Use Release, close other GPU-heavy applications, and keep the editor window
  visible and unfocused (automation blocks camera input while sampling).
- Warmup covers shader/asset uploads, grass bake and temporal history. Keep at
  least 60–120 warmup frames for stable results.
- Run repeats and compare medians/p95 rather than a single frame. Reject results
  whose manifest is dirty if comparing across commits.
- Different GPUs, drivers, present modes, resolutions or window placements are
  not directly comparable.
- Scene content matters: animation, physics and gameplay scripts make a run
  stateful. For renderer comparisons prefer Edit mode, a fixed camera and
  authored static content.

## Validation

1. Build Debug and Release.
2. Run `KerberosEngineTests --gtest_filter=SettingsRegistry*:MetricStats*`.
3. Run the smoke config in Release and confirm `benchmark.result` has valid CPU
   and GPU samples.
4. Toggle a pass (for example `renderer.gtao.enabled`) and verify its GPU timing
   changes while unrelated passes stay stable.
5. Toggle `viewport.set`/`reset` and confirm the reported render size changes.
6. Verify settings and fixed timestep are restored after a run.
7. Check `KerberosRenderer.log` for Vulkan validation errors after a matrix run.
8. Capture `source: viewport` and `source: window` screenshots and verify the
   PNG dimensions match the pinned output size and the swapchain extent.
