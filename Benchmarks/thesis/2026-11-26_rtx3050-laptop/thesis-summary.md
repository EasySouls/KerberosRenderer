# Thesis-ready aggregated benchmark

- Source: `20261126_185957_thesis-baseline`
- Date: 2026-11-26T18:59:57.8448411+01:00
- GPU: NVIDIA GeForce RTX 3050 Laptop GPU
- Vulkan: 1.4.357, driver: 2605318144, present: Immediate
- Resolution: 1920x1080, mode: edit
- Warmup: 120, samples: 600, repeats: 3
- Git: 111b2077597dd9995fd18bbe131b037b74ca4998 (dirty)

Results are the mean of the per-run means; the value in parentheses is the sample standard deviation across repeats.

## CPU / GPU overview

| Scene / variant | CPU frame (ms) | CPU active (ms) | CPU active no-UI (ms) | GPU frame (ms) | GPU p95 (ms) | FPS | 1% low | Objects | Vertices |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo / baseline | 4.528 (0.123) | 2.079 (0.038) | 1.450 (0.031) | 4.020 (0.126) | 4.525 | 224.58 | 132.66 | 6.0 | 714 |
| GrassDemo / fsr3-quality | 4.938 (0.166) | 2.012 (0.037) | 1.398 (0.026) | 4.510 (0.179) | 5.068 | 204.90 | 150.48 | 6.0 | 714 |
| GrassDemo / native-smaa | 5.307 (0.091) | 1.514 (0.048) | 0.939 (0.032) | 4.932 (0.086) | 5.003 | 189.68 | 151.01 | 6.0 | 714 |
| GrassDemo / no-gtao | 3.382 (0.010) | 1.982 (0.170) | 1.315 (0.105) | 2.787 (0.009) | 3.021 | 299.58 | 227.18 | 6.0 | 714 |
| GrassDemo / no-point-shadows | 4.423 (0.014) | 2.060 (0.165) | 1.410 (0.114) | 3.950 (0.012) | 4.024 | 227.71 | 186.29 | 6.0 | 714 |
| PrefabTest / baseline | 5.893 (0.105) | 2.359 (0.050) | 1.664 (0.044) | 5.526 (0.132) | 5.622 | 170.22 | 150.91 | 55.0 | 322559 |
| PrefabTest / fsr3-quality | 6.635 (0.011) | 2.365 (0.038) | 1.651 (0.024) | 6.258 (0.013) | 6.398 | 150.90 | 137.43 | 55.0 | 322559 |
| PrefabTest / native-smaa | 7.708 (0.029) | 1.979 (0.069) | 1.265 (0.046) | 7.340 (0.032) | 7.485 | 129.84 | 122.39 | 55.0 | 322559 |
| PrefabTest / no-gtao | 5.016 (0.010) | 2.362 (0.083) | 1.666 (0.063) | 4.621 (0.008) | 4.764 | 200.29 | 169.25 | 55.0 | 322559 |
| PrefabTest / no-point-shadows | 5.560 (0.013) | 2.359 (0.319) | 1.601 (0.216) | 5.174 (0.014) | 5.339 | 180.46 | 157.30 | 55.0 | 322559 |

## GPU pass breakdown (mean ms)

| Scene / variant | Frame | Depth | Shadow | Omni | Culling | Opaque | Grass | Particles | Transparent | Resolve | Bloom | AO | AA | Tonemap | Upscale | UI |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo / baseline | 4.020 | 0.016 | 0.058 | 0.000 | 0.000 | 0.113 | 0.214 | 0.009 | 0.014 | 0.059 | 0.142 | 1.290 | 0.000 | 0.117 | 1.952 | 0.000 |
| GrassDemo / fsr3-quality | 4.510 | 0.016 | 0.047 | 0.000 | 0.000 | 0.119 | 0.191 | 0.010 | 0.021 | 0.071 | 0.206 | 1.592 | 0.000 | 0.114 | 2.095 | 0.000 |
| GrassDemo / native-smaa | 4.932 | 0.025 | 0.049 | 0.000 | 0.000 | 0.253 | 0.199 | 0.012 | 0.024 | 0.143 | 0.343 | 3.399 | 0.254 | 0.109 | 0.094 | 0.000 |
| GrassDemo / no-gtao | 2.787 | 0.016 | 0.049 | 0.000 | 0.000 | 0.140 | 0.255 | 0.009 | 0.013 | 0.057 | 0.178 | 0.015 | 0.000 | 0.133 | 1.886 | 0.000 |
| GrassDemo / no-point-shadows | 3.950 | 0.016 | 0.064 | 0.000 | 0.000 | 0.110 | 0.218 | 0.009 | 0.014 | 0.059 | 0.143 | 1.246 | 0.000 | 0.115 | 1.924 | 0.000 |
| PrefabTest / baseline | 5.526 | 0.216 | 0.462 | 0.523 | 0.584 | 0.449 | 0.002 | 0.012 | 0.016 | 0.063 | 0.184 | 1.162 | 0.000 | 0.111 | 1.715 | 0.000 |
| PrefabTest / fsr3-quality | 6.258 | 0.227 | 0.483 | 0.515 | 0.733 | 0.475 | 0.000 | 0.009 | 0.017 | 0.070 | 0.176 | 1.496 | 0.000 | 0.113 | 1.922 | 0.000 |
| PrefabTest / native-smaa | 7.340 | 0.230 | 0.479 | 0.515 | 1.567 | 0.571 | 0.000 | 0.016 | 0.028 | 0.151 | 0.375 | 2.931 | 0.251 | 0.111 | 0.096 | 0.000 |
| PrefabTest / no-gtao | 4.621 | 0.215 | 0.482 | 0.503 | 0.565 | 0.457 | 0.001 | 0.009 | 0.014 | 0.061 | 0.166 | 0.015 | 0.000 | 0.114 | 1.994 | 0.000 |
| PrefabTest / no-point-shadows | 5.174 | 0.219 | 0.470 | 0.000 | 0.609 | 0.398 | 0.003 | 0.011 | 0.015 | 0.059 | 0.179 | 1.159 | 0.000 | 0.114 | 1.916 | 0.000 |

## Feature deltas relative to baseline (GPU frame mean)

| Scene | Baseline (ms) | no-gtao | no-point-shadows | fsr3-quality | native-smaa |
|---|---:|---:|---:|---:|---:|
| GrassDemo | 4.020 | 2.787 (-30.7%) | 3.950 (-1.7%) | 4.510 (12.2%) | 4.932 (22.7%) |
| PrefabTest | 5.526 | 4.621 (-16.4%) | 5.174 (-6.4%) | 6.258 (13.2%) | 7.340 (32.8%) |

Notes:
- `gpu.frame_ms` is the scene render graph only; editor ImGui and presentation are excluded.
- `cpu.active_ms` excludes the GPU fence wait and swapchain acquire; `cpu.active_no_ui_ms` also excludes the editor ImGui scopes.
- FSR3 quality renders at a lower internal resolution; compare render sizes in the raw result JSON when relevant.

