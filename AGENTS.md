# KerberosRenderer repository instructions

## Project shape

KerberosRenderer is a C++23 Windows/Vulkan engine and editor built with CMake.
The engine is in `KerberosEngine/Source`, the editor is in
`KerberosEditor/Source`, and editor-authored assets and shaders are under
`KerberosEditor/Assets`.

Use the subsystem context files when working in their scopes:

- `KerberosEngine/Source/Assets/AGENTS.md` — asset system, project asset
  loading, and the asset browser.
- `KerberosEngine/Source/Renderer/AGENTS.md` — renderer, Vulkan context and
  resources, the render graph, shaders, and the particle system.
- `KerberosEngine/Source/UI/AGENTS.md` — runtime game UI: components, layout,
  interaction, draw data, the UI render pass, and UI fonts.
- `KerberosEngine/Source/AI/AGENTS.md` — AI identifiers, blackboards, state
  trees, node factory/registry, perception, movement, and C# authoring.
- `KerberosEngine/Source/Audio/AGENTS.md` — audio backends, voices, buses,
  3D spatialization, listener selection, and audio scripting.
- `KerberosEditor/AGENTS.md` — editor lifecycle, panels, and project/scene
  flow.

These are directory-scoped instruction files: agents that discover nested
`AGENTS.md` files automatically apply the ones that cover the paths they touch.
If your tooling only reads this root file, read the relevant subsystem file(s)
above before editing files in that subsystem.

## Build and validation

The primary Windows workflow is:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

Use the smallest affected target when possible. Shader changes also require
running `KerberosEditor\Assets\Shaders\compile_shaders.bat` with a configured
Vulkan SDK.

The code uses C++23, Vulkan-Hpp, Vulkan dynamic rendering, Slang shaders,
GLM, ImGui, YAML, and Tracy instrumentation. Preserve existing ownership,
logging, profiling, and error-reporting patterns.

## Automated benchmarks

The editor exposes a runtime automation endpoint (TCP JSON-lines on loopback)
and a PowerShell driver for reproducible CPU/GPU measurements. See
`docs/Benchmarking.md`. Use the Release preset for measurements; Debug builds
include validation and no optimization. The AI-facing workflow is the
`kerberos-benchmark` skill.

## Source of truth and context maintenance

Always treat the source code as the source of truth. Do not rely on assumptions
about the engine or editor behavior. If you are unsure, read the source code and
confirm the current implementation. The subsystem instruction files are
architecture documentation, not static project history. Whenever logic,
ownership, data flow, invariants, supported formats, synchronization, lifecycle,
or validation commands change in the assets, renderer, particles, or editor
systems, update the corresponding context file in the same change:

- assets: `KerberosEngine/Source/Assets/AGENTS.md`
- renderer and particles: `KerberosEngine/Source/Renderer/AGENTS.md`
- AI: `KerberosEngine/Source/AI/AGENTS.md`
- editor: `KerberosEditor/AGENTS.md`

Keep cross-system references synchronized as well, do not allow these files to
describe behavior that the source no longer implements.
