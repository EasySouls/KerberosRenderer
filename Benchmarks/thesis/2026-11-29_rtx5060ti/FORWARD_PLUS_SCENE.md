# Forward+ stressz-jelenet – 2026-11-29, RTX 5060 Ti

Ez a dokumentum a Forward+ klaszterezett világítás hasznát bizonyító
stressz-jelenetet és a hozzá tartozó mérést írja le. A mérés célja, hogy a
klaszterezés be/ki kapcsolása között a GPU frame-időben egyértelmű, nem a
zajból származó különbség legyen.

- Nyers eredménykönyvtár:
  `Benchmarks/results/20261129_143347_forward-plus-stress`
- Config: `Benchmarks/configs/forward-plus-stress.json`
- Scene: `KerberosEditor/Assets/Scenes/ForwardPlusStress.kerberos`
- Generátor: `Scripts/Benchmark/Generate-ForwardPlusStressScene.py`

## Eredmény összefoglaló

Futtatás: Release build, Edit mód, 1920×1080 kimenet (natív, AA nélkül),
Immediate present, 120 warmup + 600 sample frame, settle 8, 3 repeat,
`reloadScene: true`.

| Variáns | GPU frame mean (ms) | Repeat szórás (ms) | GPU p95 (ms) | Opaque (ms) | Light culling (ms) | CPU active (ms) | FPS |
|---|---:|---:|---:|---:|---:|---:|---:|
| clustered-on | **2,574** | 0,015 | 3,009 | 1,486 | 0,639 | 1,858 | 356,34 |
| clustered-off | **18,260** | 0,628 | 19,694 | 17,640 | ~0,000 | 2,061 | 54,77 |

- **Delta: −85,9% GPU frame** a klaszterezés javára (a clustered-on
  7,09× gyorsabb). Az opaque pass önmagában −91,6%.
- A repeat-ek szórása kicsi (0,015 ms, illetve 0,628 ms), a különbség jóval
  nagyobb, mint a mérési zaj.
- `invalidGpuSamples = 0` mind a hat futásban; nincs Vulkan validation hiba,
  crash vagy timeout.
- Render objects: 41 (42 szerződött statikus kockából a kamera mögötti
  elülső fal kiesik a frustum-culling miatt). Pontfények: **512**.

A cluster grid tényleg fut: a `gpu.light_culling_ms` clustered-on esetben
0,639 ms, clustered-off esetben gyakorlatilag nulla (a pass kimarad).

## Jelenet

### Geometria

Zárt, statikus folyosó/terem, kizárólag a meglévő `Models/cube` hálóból
(`1873187767275561037`) építve. Belméret: 16 m széles (x ∈ [−8, 8]),
8 m magas (y ∈ [0, 8]), 48 m hosszú (z ∈ [−24, 24]).

| Elem | Darab | Megjegyzés |
|---|---:|---|
| Padló, mennyezet, bal/jobb fal, hátsó/elülső fal | 6 | zárt burok |
| Pilér (7 z-pozíció × 2 oldal) | 14 | a kamera előtti térben |
| Mennyezeti gerenda | 12 | 3 m-enként, a látvány tagolása |
| Padlón álló láda | 10 | további takaró geometria |
| **Összes statikus mesh** | **42** | ebből 41 látszik a fix kamerából |

A geometria a teljes képernyőt kitölti: nincs látható égbolt, minden pixel
megvilágított felület. Anyagok: `Materials/ground.kbrmat` (világos fal),
Sponza kő anyagok (padló, mennyezet, pilér), `Materials/rock.kbrmat`
(ládák). Csak textúrázott anyagok szerepelnek, mert a textúra nélküli
`Materials/white.kbrmat` a motor magenta „missing texture” fallbackjét
kapja.

### Fények

- **512 pontfény** = `Renderer::MaxLights`, nem esik ki egyik sem.
- Elrendezés: 8 × 4 × 16-os determinisztikus rács.
  - x: −7 … +7 m (2 m lépés)
  - y: 1 … 7 m (2 m lépés)
  - z: +16 … −22 m (kb. 2,53 m lépés)
- Sugár: **4,0 m**; intenzitás: **800 cd**; a szomszédos fények x, y és z
  irányban is átfednek.
- Színek: 8 elemű, determinisztikusan ismétlődő paletta (meleg fehér, hideg
  fehér, borostyán, cián, magenta, zöld, kék, vörös-narancs). A színek a
  szerzői sRGB térben vannak, a motor a GPU-feltöltéskor konvertálja őket.
- Alap megvilágítás: egy irányított fény (`500 lux`) és egy gyenge
  környezet (`EnvironmentComponent`, `Intensity: 120`, skybox kikapcsolva).
  A terhelést a pontfények adják.

A rács és a sugár úgy van beállítva, hogy a klaszter-index lista ne
teljen meg. A motor `ClusterIndexCapacity = 1 << 22`; a 1920×1080-as,
16×16-os tile-okkal és 32 depth slice-szal a becsült felhasználás a
konfiguráció mellett kb. 50%, az átlagos fény/klaszter ~21 (maximum ~140,
a 256-os per-klaszter cap alatt). Így nincs „üres klaszter” műtermék.

### Kamera

Fix, Edit módban reprodukálható:

| Paraméter | Érték |
|---|---|
| Pozíció | `[0.0, 3.4, 21.0]` |
| Cél | `[0.0, 2.4, -14.0]` |
| FOV | `60°` (vertikális) |
| Near / Far | 0,1 / 10000 m (editor default) |

A kamera a terem belsejében, a hátsó fal felől néz a folyosó végpontja felé.
A nézet a padlót, mennyezetet, oldalfalakat, piléreket, gerendákat és
ládákat is mutatja, tehát a képernyő nagy része sok fényt látó felület.

## Render beállítások

Mindkét variánsban azonos, a klaszterezésen kívül:

| Beállítás | Érték |
|---|---|
| `renderer.clustered_lighting` | `true` / `false` |
| `renderer.point_shadows.enabled` | `false` |
| `renderer.gtao.enabled` | `false` |
| `renderer.ray_query_shadows` | `false` |
| `renderer.ray_query_ao` | `false` |
| `renderer.upscaling.mode` | `native` |
| `renderer.aa_mode` | `none` |
| `renderer.tonemapping` | `aces_fitted` |
| `renderer.exposure.ev100` | `15` |
| `renderer.exposure.compensation` | `0` |
| `renderer.bloom.intensity` | `0` |
| `renderer.debug.skybox` | `false` |
| `renderer.frustum_culling` | `true` |

A pontfény-árnyékok azért vannak kikapcsolva, mert az omni shadow pass és a
16-os caster-keret elfedné a klaszterezés hatását. A natív, AA nélküli út
azért kell, hogy a fragment-oldali fényköltség domináljon, és ne egy
upscaler vagy temporal pass költsége.

## Reprodukálás

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-release --target KerberosEditor
python Scripts/Benchmark/Generate-ForwardPlusStressScene.py
powershell -NoProfile -ExecutionPolicy Bypass -File .\Scripts\Benchmark\Run-Benchmark.ps1 `
  -Config Benchmarks\configs\forward-plus-stress.json
```

A scene kézzel is ellenőrizhető:

```powershell
.\Scripts\Automation\Kbr.ps1 scene Scenes/ForwardPlusStress.kerberos
.\Scripts\Automation\Kbr.ps1 get renderer.clustered_lighting
```

## Design indoklás

A korábbi benchmark-jelenetek (GrassDemo, PrefabTest) túl kevés fényt
tartalmaztak: a klaszterezés fix költsége (light culling, ~0,15–0,6 ms)
nagyobb volt, mint a nyereség. Ebben a jelenetben a fragment shader a
klaszterezés nélkül minden képponton végigiterál a 512 fényen, klaszterezve
viszont csak az adott tile/slice listáján (átlag ~21 fény). A mérés ezt a
különbséget mutatja: az opaque pass 17,6 ms-ról 1,5 ms-ra csökken, miközben
a culling pass csak 0,64 ms.

A jelenet szándékosan statikus: nincs szkript, fizika, animáció, részecske
vagy game UI, így a mért frame-ek állapotmentesek. A fix kamera és a fix
expozíció miatt a két variáns között csak a klaszterezés kapcsolója tér el.

## Korlátok / megjegyzések

1. **Egy GPU, egy driver:** az adatok az NVIDIA GeForce RTX 5060 Ti
   (Vulkan 1.4.357, driver 2605318144) mérésére érvényesek; más GPU-n,
   felbontáson vagy present mode-dal nem hasonlíthatók össze közvetlenül.
2. **Dirty git állapot:** a futtatás előtt a fában már voltak nem ehhez a
   feladathoz tartozó módosítások. Az editor futása újragenerálja a
   `KerberosEditor/Assets/AssetRegistry.kbrar` és
   `KerberosEditor/imgui.ini` fájlokat; ezek a commitolatlan, eszköz
   generálta változások a riport készítése után vissza lettek állítva.
3. **Asset build hibák:** a logban az `armor`, `cerberus` és `sponza`
   `.ktx` forrásokra `Failed to convert KTX to KTX2` hibák szerepelnek
   (a KTX-konvertáló eszköz nem található). Ezek a projekt meglévő,
   a stressz-jelenettől független hibái; a használt anyagok KTX2
   artefaktumai betöltődnek, a jelenet helyesen renderel. Vulkan validation
   hiba nincs.
4. **Klaszter-kapacitás:** a becslés a motor konzervatív cluster assignment
   logikáján alapul (teljes tile-téglalap × a fény depth-sávja). A tényleges
   kapacitás a jelenet módosításakor újra ellenőrizendő; 512 fény és 4 m
   sugár mellett a biztonságos ~50%-on van.
5. **Anyagok:** a textúra nélküli fehér anyag magenta fallbackje miatt a
   jelenet textúrázott anyagokat használ. Ez nem befolyásolja a fényezés
   költségét, csak a megjelenést.
6. **CPU active:** a klaszterezés GPU-oldali nyereség; a CPU active alig
   változik (1,86 vs 2,06 ms), mert a jelenet GPU-bound.

## Fájlok

- `KerberosEditor/Assets/Scenes/ForwardPlusStress.kerberos` – a generált
  jelenet (untracked).
- `KerberosEditor/Assets/Scenes/ForwardPlusStress.kerberos.meta` – az editor
  által generált asset meta (untracked).
- `Scripts/Benchmark/Generate-ForwardPlusStressScene.py` – determinisztikus
  generátor (untracked).
- `Benchmarks/configs/forward-plus-stress.json` – mérési config (untracked).
- `Benchmarks/results/20261129_143347_forward-plus-stress/` – nyers
  eredmények (manifest, runs.csv, summary, raw JSON, log).
