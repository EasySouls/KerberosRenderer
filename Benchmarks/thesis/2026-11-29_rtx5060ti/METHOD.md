# Kerberos benchmark – 2026-11-29, RTX 5060 Ti

Ez a mappa a szakdolgozathoz használt, stabilan megőrzött mérési eredményt
tartalmazza. A nyers futás:
`Benchmarks/results/20261129_133003_thesis-final`.

## Érvényesség

| Ellenőrzés | Érték |
|---|---|
| Build | Release (`vs2026-release`), sikeres |
| GPU timing elérhető | igen |
| Invalid GPU sample | 0 (mind a 60 futásban) |
| Present mode | Immediate |
| Zero render object warning | nincs (GrassDemo: 6, PrefabTest: 55 objektum) |
| Vulkan validation / crash / timeout | nincs |
| Repeat-ek szórása | kicsi; a GPU-átlagok szórása 0,000–0,004 ms |
| Git commit | `13df3fd9a77b81709297b250c5b4f021ac710f7c` |
| Git dirty | **igen** – lásd a korlátokat |

A futás a `Benchmarks/configs/thesis-final.json` konfigurációval készült:
10 variáns × 2 scene × 3 repeat, 120 warmup + 600 sample frame, Edit mód,
1920×1080 kimenet, Immediate present.

## Környezet

- GPU: **NVIDIA GeForce RTX 5060 Ti**.
- CPU: AMD Ryzen 5 5600X.
- OS: Windows 11 Pro.
- Vulkan: 1.4.357, driver: 2605318144.
- VRAM budget: ~30,9 GB (a driver szerint).

> A korábbi, 2026-11-26-i mérés RTX 3050 Laptopon készült; a két adatsor
> **nem hasonlítható közvetlenül** egymáshoz.

## Workload és protokoll

- Projekt: `KerberosEditor/TestProject.kbrproj`.
- Scene-ek: `Scenes/GrassDemo.kerberos`, `Scenes/PrefabTest.kerberos`.
- Mód: Edit (nincs szkript/fizika a mért frame-ekben).
- Kamera: `auto`, irány `[1, 0.55, 1]`, padding 1.25.
- Display resolution: 1920×1080; present: Immediate.
- Warmup: 120 frame; sample: 600 frame; settle: 8 frame; repeat: 3.
- `reloadScene: true`.

### Belső render felbontás

| Variáns | Upscaling | Belső render | AA |
|---|---|---|---|
| baseline | FSR3 Balanced | 1129×635 | – (FSR3 mellett nincs spatial AA) |
| no-gtao, no-point-shadows, no-clustered-lighting | FSR3 Balanced | 1129×635 | – |
| fsr3-quality | FSR3 Quality | 1280×720 | – |
| fsr3-native-aa | FSR3 NativeAA (1,0×) | 1920×1080 | FSR3 temporális |
| native-no-aa | natív | 1920×1080 | nincs |
| native-fxaa | natív | 1920×1080 | FXAA |
| native-smaa | natív | 1920×1080 | SMAA |
| ray-query-shadows | FSR3 Balanced | 1129×635 | – |

> A **baseline nem natív**: FSR3 Balanced módban fut. A `fsr3-quality` ezért
> nagyobb belső felbontáson dolgozik, és emiatt lassabb; a `native-*`
> variánsok pedig teljes 1920×1080-on renderelnek.

## Metrikák

- `gpu.frame_ms`: a jelenet render gráfjának GPU-ideje; az editor ImGui és a
  prezentáció nincs benne.
- `cpu.active_ms`: main-thread munka a fence-várakozás és a swapchain acquire
  nélkül.
- `cpu.active_no_ui_ms`: ugyanez az editor ImGui build/render nélkül.
- `FPS` / `1% low`: a CPU frame-időből származtatva, nem a GPU-időből.
- A zárójel a **repeat-ek közötti minta-szórás**.

## CPU/GPU áttekintés

| Scene / variáns | CPU active (ms) | GPU frame (ms) | GPU p95 | FPS | 1% low |
|---|---:|---:|---:|---:|---:|
| GrassDemo / baseline | 0,685 (0,008) | 1,139 (0,001) | 1,382 | 613,40 | 495,54 |
| GrassDemo / no-gtao | 0,658 (0,037) | 0,843 (0,002) | 1,106 | 747,82 | 592,21 |
| GrassDemo / no-point-shadows | 0,696 (0,004) | 1,141 (0,002) | 1,386 | 611,43 | 501,61 |
| GrassDemo / no-clustered-lighting | 0,711 (0,020) | 1,141 (0,003) | 1,384 | 611,80 | 497,31 |
| GrassDemo / fsr3-quality | 0,702 (0,011) | 1,257 (0,004) | 1,499 | 570,36 | 474,48 |
| GrassDemo / fsr3-native-aa | 0,775 (0,016) | 1,995 (0,004) | 2,221 | 401,11 | 344,73 |
| GrassDemo / native-no-aa | 0,584 (0,002) | 1,369 (0,003) | 1,610 | 537,57 | 446,01 |
| GrassDemo / native-fxaa | 0,581 (0,002) | 1,369 (0,002) | 1,614 | 537,18 | 444,12 |
| GrassDemo / native-smaa | 0,596 (0,005) | 1,424 (0,002) | 1,668 | 521,96 | 432,66 |
| GrassDemo / ray-query-shadows | 0,690 (0,005) | 1,141 (0,000) | 1,383 | 599,39 | 487,05 |
| PrefabTest / baseline | 0,922 (0,003) | 1,445 (0,001) | 1,695 | 513,12 | 419,73 |
| PrefabTest / no-gtao | 0,884 (0,005) | 1,163 (0,004) | 1,417 | 602,08 | 486,47 |
| PrefabTest / no-point-shadows | 0,832 (0,011) | 1,347 (0,001) | 1,598 | 541,21 | 439,62 |
| PrefabTest / no-clustered-lighting | 0,872 (0,012) | 1,286 (0,002) | 1,537 | 560,07 | 452,21 |
| PrefabTest / fsr3-quality | 0,915 (0,004) | 1,613 (0,004) | 1,855 | 472,39 | 395,57 |
| PrefabTest / fsr3-native-aa | 0,999 (0,022) | 2,625 (0,002) | 2,875 | 319,59 | 285,62 |
| PrefabTest / native-no-aa | 0,816 (0,012) | 1,990 (0,002) | 2,215 | 401,34 | 347,90 |
| PrefabTest / native-fxaa | 0,823 (0,002) | 1,994 (0,002) | 2,221 | 401,07 | 347,59 |
| PrefabTest / native-smaa | 0,837 (0,005) | 2,048 (0,002) | 2,272 | 392,73 | 340,71 |
| PrefabTest / ray-query-shadows | 0,894 (0,003) | 1,364 (0,002) | 1,613 | 512,70 | 421,08 |

## GPU-pass bontás – baseline

| Scene | Frame | Depth | Shadow | Omni | Culling | Opaque | Grass | Particles | Transp. | Resolve | Bloom | AO | AA | Tonemap | Upscale | UI |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo | 1,139 | 0,012 | 0,027 | 0,000 | 0,000 | 0,036 | 0,014 | 0,004 | 0,006 | 0,024 | 0,040 | 0,292 | 0,000 | 0,043 | 0,489 | 0,000 |
| PrefabTest | 1,445 | 0,068 | 0,114 | 0,090 | 0,147 | 0,107 | 0,000 | 0,004 | 0,006 | 0,025 | 0,040 | 0,307 | 0,000 | 0,044 | 0,481 | 0,000 |

A `UI = 0` Edit módban természetes. A baseline `AA = 0`, mert FSR3 aktív
esetén a spatial élsimítás kimarad. A natív `AA` idő a `none` esetben is
tartalmaz egy fix kompozitálási költséget, ezért a FXAA/SMAA **marginális**
költségét a `native-no-aa`-hoz képest kell nézni.

## Feature-delták a baseline-hoz (GPU frame)

| Scene | Baseline | no-gtao | no-point-shadows | no-clustered | fsr3-quality | fsr3-native-aa | native-no-aa | native-fxaa | native-smaa | ray-query |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo | 1,139 ms | 0,843 (−26,0%) | 1,141 (+0,3%) | 1,141 (+0,2%) | 1,257 (+10,4%) | 1,995 (+75,2%) | 1,369 (+20,2%) | 1,369 (+20,3%) | 1,424 (+25,1%) | 1,141 (+0,2%) |
| PrefabTest | 1,445 ms | 1,163 (−19,5%) | 1,347 (−6,8%) | 1,286 (−11,0%) | 1,613 (+11,7%) | 2,625 (+81,7%) | 1,990 (+37,7%) | 1,994 (+38,0%) | 2,048 (+41,8%) | 1,364 (−5,6%) |

Értelmezés:

- **GTAO** a legdrágább opcionális effekt: ~0,29–0,31 ms, 20–26%.
- **FSR3 Balanced vs natív nélkül**: a baseline 1,139 ms, a natív no-AA
  1,369 ms (Grass), illetve 1,445 vs 1,990 ms (Prefab); az FSR3 tehát
  17–27%-ot spórol 1080p-n ezeken a jeleneteken.
- **FSR3 NativeAA** a legdrágább: teljes felbontás + temporális akkumuláció,
  +75% / +82%.
- **SMAA marginális költsége** a natív no-AA-hoz képest ~0,055 ms (Grass) és
  ~0,058 ms (Prefab); a FXAA gyakorlatilag ingyenes (~0,000–0,004 ms).
- **Pontfény-árnyék**: GrassDemo-n nincs caster, ezért a +0,3% nem
  informatív; PrefabTesten az omni pass 0,090 ms, a delta −6,8%.
- **Klaszterezés kikapcsolása**: GrassDemo-n nincs fény, ezért nincs hatás;
  PrefabTesten **gyorsabb** lesz tőle a frame (−11,0%), mert a klaszterezés
  fix költsége (culling pass 0,147 ms) nagyobb, mint a nyereség ilyen kevés
  fény mellett. Ez nem cáfolja a Forward+ hasznát, de a jelenetek nem
  elég fényesek a bemutatásához; külön sok-fényes stressz jelenet kell.
- **Ray-query árnyékok**: PrefabTesten −5,6%, mert kiváltja a CSM + omni
  passokat; GrassDemo-n nincs érdemi különbség. Ez más algoritmus, nem
  közvetlenül összehasonlítható a raszter-árnyékokkal.

## Korlátok / amit a dolgozatban jelezni kell

1. **Dirty git állapot:** a futás előtt a tracked fa tiszta volt, de az
   editor futása újragenerálta a `KerberosEditor/Assets/AssetRegistry.kbrar`
   és `KerberosEditor/imgui.ini` fájlokat, továbbá untracked fájlok vannak
   (a benchmark config, egy dokumentum, IDE-fájlok). A manifest ezért
   `gitDirty = true`. A forráskód commitja `13df3fd`.
2. **Asset build hibák:** a logban több `Failed to convert KTX to KTX2`
   hiba szerepel az `armor`/`cerberus` modelleknél. A fájlok léteznek, tehát
   a konvertáló eszköz/útvonal a hibás, nem a benchmark scene-ek. A mért
   jelenetek objektumszámai normálisak (6 és 55), de a hibát a végleges
   mérés előtt érdemes rendezni.
3. **GPU frame = csak scene render:** az editor ImGui és a prezentáció nincs
   benne; a CPU FPS ezért nem GPU-FPS.
4. **FSR3 belső felbontás:** baseline 1129×635, quality 1280×720, native
   1920×1080. A variánsok nem azonos belső felbontáson futnak.
5. **Egyszerű jelenetek:** 6 és 55 objektum, kevés fény; a kapott 500–750
   FPS nem általánosítható nagy jelenetekre, és a klaszterezés haszna sem
   látszik.
6. **Edit mód:** nincs szkript/fizika/animáció a mért frame-ekben.
7. **Egy GPU/driver:** más GPU/driver/felbontás nem hasonlítható közvetlenül.

## Következő futás javaslata

- A generált `AssetRegistry.kbrar` / `imgui.ini` commitolása vagy ignorálása,
  hogy a manifest tiszta legyen; a KTX-konverziós hiba javítása.
- Sok-fényes stressz jelenet (pl. 100–256 pontfény) a Forward+ tényleges
  hasznának bemutatására; a jelenlegi jeleneteken csak a klaszterezés
  költsége látszik.
- 5 repeat a végleges számokhoz; zárt háttérprogramok mellett.
- Opcionális: `native-no-aa` és `fsr3-balanced` explicit baseline-ként való
  rögzítése a konfigurációban (utóbbi már az).

## Fájlok

- `thesis-summary.md` – a dolgozatba illeszthető aggregált táblázatok.
- `summary.md` – futásonkénti részletes táblázatok.
- `runs.csv` – egy sor / futás.
- `manifest.json` – git, GPU, driver, konfiguráció, környezet.
- `config.json` – a használt mérési konfiguráció.
- `KerberosRenderer.log` – az editor naplója.
