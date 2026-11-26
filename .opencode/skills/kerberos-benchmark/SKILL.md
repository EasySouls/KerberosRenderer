---
name: Kerberos Benchmark
description: Run reproducible CPU/GPU benchmarks on KerberosRenderer scenes, change renderer settings at runtime, and compare results against a baseline. Use after renderer/editor changes or for thesis measurements.
---

# Kerberos benchmark

Use the running editor's automation endpoint and the PowerShell driver. Do not
replace the scene files or run benchmarks in Debug.

## Prerequisites

- Release build exists:
  `cmake --build --preset vs2026-release --target KerberosEditor`
- Work from the repository root.
- Close other GPU-heavy applications. One editor instance at a time.
- Read `docs/Benchmarking.md` for the full protocol, commands and metric
  definitions.

## Standard workflow

1. Decide what changed and what should be compared:
   - renderer feature: use a variant with the feature on/off;
   - scene content: use one scene and a fixed camera;
   - regression check: use the same config and compare to a saved `runs.csv`.
2. Run the smoke config first:

   ```powershell
   .\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\smoke.json -Build
   ```

3. Run the real config:

   ```powershell
   .\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\thesis-baseline.json -Build
   ```

   For a comparison:

   ```powershell
   .\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\thesis-baseline.json `
     -Compare Benchmarks\baselines\before.csv
   ```

4. Read `<result>/thesis-summary.md`, `<result>/summary.md`, `runs.csv` and
   `manifest.json`. `thesis-summary.md` aggregates repeats (mean and standard
   deviation) and feature deltas. Report:
   - CPU frame/active mean and p95, GPU mean/p95, FPS and 1% low;
   - the affected GPU pass timings;
   - the git commit, GPU/driver, resolution and present mode.
   Prefer `cpu.active_ms` or `cpu.active_no_ui_ms` when `cpu.frame_ms` is
   quantized by presentation. Configs should use `"presentMode": "immediate"`
   for uncapped measurements.

5. If a regression is visible, isolate it with a variant that toggles the new
   feature or a related pass. Do not attribute a delta to a feature from a
   single run when the untimed GPU time or CPU active time also changed.

## Adding scenes or variants

Use `Benchmarks/configs/*.json` as a template. Scene paths are relative to the
project's `Assets/` directory. `camera.mode: "auto"` frames the scene bounds;
an explicit `position`/`pitch`/`yaw` or `target` is more reproducible once a
good shot is known.

To discover settings and their allowed values, either read
`settings.list` through the CLI or start the editor manually:

```powershell
.\Scripts\Automation\Kbr.ps1 status
.\Scripts\Automation\Kbr.ps1 settings
.\Scripts\Automation\Kbr.ps1 set renderer.gtao.enabled=false
```

The `--out` CSV from `Kbr.ps1 bench` is per-frame raw data; the driver's
`summary.csv` is the aggregated result.

## Guardrails

- Never benchmark a Debug executable for final numbers. The driver rejects it
  unless `-AllowDebug` is passed for a smoke test.
- Do not edit or save scene assets during a measurement.
- Keep the resolution and camera identical between compared runs.
- Use at least 60–120 warmup frames and preferably 3 repeats.
- Treat `gpu.frame_ms` as scene-render time only; editor ImGui and presentation
  are excluded.
- Check `manifest.gitDirty` before comparing across commits.
- If the endpoint cannot start, check the port file, Windows Firewall prompt and
  the editor log.
