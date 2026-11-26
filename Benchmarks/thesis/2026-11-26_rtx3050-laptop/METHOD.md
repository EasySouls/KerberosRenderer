# Kerberos benchmark – 2026-11-26, RTX 3050 Laptop

Ez a mappa a szakdolgozathoz használt, stabilan megőrzött mérési eredményt
tartalmazza. A nyers futás a `Benchmarks/results/20261126_185957_thesis-baseline`
könyvtárban található; ez a másolat a hivatkozható riport.

## Érvényesség

| Ellenőrzés | Érték |
|---|---|
| Build | Release (`vs2026-release`) |
| GPU timing elérhető | igen |
| Invalid GPU sample | 0 (mind a 30 futásban) |
| Present mode | Immediate |
| Zero render object warning | nincs (GrassDemo: 6, PrefabTest: 55 objektum) |
| Hiba a logban | nincs Vulkan validation error / crash / timeout |
| Repeat-ek szórása | kicsi; a GPU-átlagok szórása 0,008–0,179 ms |
| Git commit | `111b2077597dd9995fd18bbe131b037b74ca4998` |
| Git dirty | **igen** – a mérés nem tiszta commitból készült |
| Release exe | 2026-11-26 15:26, a mérés előttről |

> A Release build a félkész `KerberosScriptCoreLib/Kerberos/Scene/Entities.cs`
> miatt nem állt elő (5 × CS0161), ezért a mérés a meglévő, korábban épített
> Release exe-vel futott. A forrásfájlok közül az `EditorLayer.cpp` és a
> `KerberosEditorApplication.cpp` korábbi, mint az exe, tehát a mérés
> szempontjából releváns automation-kód benne van; a dirty állapot miatt
> azonban a commit-pontos reprodukálhatóság nem garantált.

## Környezet

- GPU: NVIDIA GeForce RTX 3050 Laptop GPU (diszkrét), emellett AMD Radeon(TM)
  Graphics iGPU az eszközlistában.
- Vulkan: 1.4.357, driver: 2605318144.
- CPU: AMD Ryzen 5 5600H.
- OS: Windows 11 Pro.
- VRAM használat a futás alatt: ~1410 MB (budget ~16864 MB).
- A mérés idején Firefox és Edge folyamatok futottak; ezek háttér-GPU-terhelést
  okozhatnak, ezért a számok enyhén konzervatívak lehetnek.

## Workload és protokoll

- Projekt: `KerberosEditor/TestProject.kbrproj`.
- Scene-ek: `Scenes/GrassDemo.kerberos`, `Scenes/PrefabTest.kerberos`.
- Mód: Edit (nincs szkript/fizika a mért frame-ekben).
- Kamera: `auto`, irány `[1, 0.55, 1]`, padding 1.25.
- Display resolution: 1920×1080.
- Present mode: Immediate.
- Warmup: 120 frame; sample: 600 frame; settle: 8 frame; repeat: 3.
- `reloadScene: true` (minden futás előtt újratölti a jelenetet).
- Variánsok: baseline, no-gtao, no-point-shadows, fsr3-quality, native-smaa.

### Belső render felbontás

| Variáns | Upscaling | Belső render |
|---|---|---|
| baseline | FSR3 Balanced | 1129×635 |
| no-gtao | FSR3 Balanced | 1129×635 |
| no-point-shadows | FSR3 Balanced | 1129×635 |
| fsr3-quality | FSR3 Quality | 1280×720 |
| native-smaa | natív + SMAA | 1920×1080 |

> **Fontos:** a baseline nem natív felbontáson fut, hanem FSR3 Balanced
> módban. Ezért a `fsr3-quality` variáns **nagyobb** belső felbontáson fut,
> mint a baseline, és emiatt lassabb – nem arról van szó, hogy a „jobb
> minőség” ugyanazon a költségen jön.

## Metrikák

- `gpu.frame_ms`: a jelenet render gráfjának teljes GPU-ideje. Az editor ImGui
  overlay és a prezentáció nincs benne.
- `cpu.frame_ms`: a frame-kezdések közötti wall-clock idő; Immediate present
  mellett is tartalmazhat present-költséget.
- `cpu.active_ms`: a mért main-thread munka, a fence-várakozás és a swapchain
  acquire nélkül. Ez a hasznos CPU-metrika.
- `cpu.active_no_ui_ms`: `cpu.active_ms` az editor ImGui build/render nélkül.
- `fps` és `1% low`: a CPU frame-időből származtatva, nem a GPU-időből.
- A zárójelben szereplő érték a **repeat-ek közötti minta-szórás**, nem a
  600 frame szórása.

## CPU/GPU áttekintés

| Scene / variáns | CPU frame (ms) | CPU active (ms) | CPU active no-UI (ms) | GPU frame (ms) | GPU p95 (ms) | FPS | 1% low | Objektum | Csúcs |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo / baseline | 4,528 (0,123) | 2,079 (0,038) | 1,450 (0,031) | 4,020 (0,126) | 4,525 | 224,58 | 132,66 | 6 | 714 |
| GrassDemo / fsr3-quality | 4,938 (0,166) | 2,012 (0,037) | 1,398 (0,026) | 4,510 (0,179) | 5,068 | 204,90 | 150,48 | 6 | 714 |
| GrassDemo / native-smaa | 5,307 (0,091) | 1,514 (0,048) | 0,939 (0,032) | 4,932 (0,086) | 5,003 | 189,68 | 151,01 | 6 | 714 |
| GrassDemo / no-gtao | 3,382 (0,010) | 1,982 (0,170) | 1,315 (0,105) | 2,787 (0,009) | 3,021 | 299,58 | 227,18 | 6 | 714 |
| GrassDemo / no-point-shadows | 4,423 (0,014) | 2,060 (0,165) | 1,410 (0,114) | 3,950 (0,012) | 4,024 | 227,71 | 186,29 | 6 | 714 |
| PrefabTest / baseline | 5,893 (0,105) | 2,359 (0,050) | 1,664 (0,044) | 5,526 (0,132) | 5,622 | 170,22 | 150,91 | 55 | 322 559 |
| PrefabTest / fsr3-quality | 6,635 (0,011) | 2,365 (0,038) | 1,651 (0,024) | 6,258 (0,013) | 6,398 | 150,90 | 137,43 | 55 | 322 559 |
| PrefabTest / native-smaa | 7,708 (0,029) | 1,979 (0,069) | 1,265 (0,046) | 7,340 (0,032) | 7,485 | 129,84 | 122,39 | 55 | 322 559 |
| PrefabTest / no-gtao | 5,016 (0,010) | 2,362 (0,083) | 1,666 (0,063) | 4,621 (0,008) | 4,764 | 200,29 | 169,25 | 55 | 322 559 |
| PrefabTest / no-point-shadows | 5,560 (0,013) | 2,359 (0,319) | 1,601 (0,216) | 5,174 (0,014) | 5,339 | 180,46 | 157,30 | 55 | 322 559 |

## GPU-pass bontás – baseline

| Scene | Frame | Depth | Shadow | Omni | Culling | Opaque | Grass | Particles | Transparent | Resolve | Bloom | AO | AA | Tonemap | Upscale | UI |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| GrassDemo | 4,020 | 0,016 | 0,058 | 0,000 | 0,000 | 0,113 | 0,214 | 0,009 | 0,014 | 0,059 | 0,142 | 1,290 | 0,000 | 0,117 | 1,952 | 0,000 |
| PrefabTest | 5,526 | 0,216 | 0,462 | 0,523 | 0,584 | 0,449 | 0,002 | 0,012 | 0,016 | 0,063 | 0,184 | 1,162 | 0,000 | 0,111 | 1,715 | 0,000 |

A teljes, minden variánsra kiterjedő pass-bontás a `thesis-summary.md`-ben
található. Az `AA = 0` a baseline/FSR3 futásokban azért van, mert FSR3 aktív
esetén a spatial élsimítás kimarad; a `native-smaa` futásban az AA ≈ 0,25 ms.
A `UI = 0` az Edit módnak megfelelő (nincs futásidejű game UI jelenet).

## Feature-delták a baseline-hoz (GPU frame)

| Scene | Baseline | no-gtao | no-point-shadows | fsr3-quality | native-smaa |
|---|---:|---:|---:|---:|---:|
| GrassDemo | 4,020 ms | 2,787 ms (−30,7%) | 3,950 ms (−1,7%) | 4,510 ms (+12,2%) | 4,932 ms (+22,7%) |
| PrefabTest | 5,526 ms | 4,621 ms (−16,4%) | 5,174 ms (−6,4%) | 6,258 ms (+13,2%) | 7,340 ms (+32,8%) |

Értelmezés:

- A **GTAO** a legdrágább opcionális effekt a mért jeleneteken: GrassDemo-n
  ~1,29 ms, PrefabTesten ~1,16 ms. Kikapcsolása 16–31%-os GPU-frame
  csökkenést ad.
- A **pontfény-árnyék** GrassDemo-n nem mérhető érdemben, mert nincs
  pontfény-árnyék vető (candidate/caster = 0); a −1,7% a zaj tartományában
  van. PrefabTesten az omni pass 0,523 ms, a delta −6,4%, ez már értelmezhető.
- A **fsr3-quality** lassabb a baseline-nál, mert a baseline FSR3 Balanced
  (1129×635), a quality viszont 1280×720 belső felbontáson renderel.
- A **native-smaa** a legdrágább: natív 1920×1080 + SMAA, +23% / +33%.
  Ez mutatja meg, mennyit ér az FSR3 felbontásnövelés a mért jeleneteken.

## Korlátok / amit a dolgozatban jelezni kell

1. **Dirty commit:** a mérés nem tiszta commitból készült; a számok
   tájékoztatóak, de a végleges dolgozathoz tiszta commitos újrafuttatás
   javasolt.
2. **Háttérterhelés:** Firefox/Edge futott a mérés alatt; zárt böngészőkkel
   kicsit alacsonyabb és stabilabb értékek várhatók.
3. **GPU frame = csak scene render:** az editor ImGui és a prezentáció nincs
   benne; a CPU FPS ezért nem GPU-FPS.
4. **FSR3 belső felbontás:** a baseline 1129×635, a quality 1280×720, a
   native 1920×1080; a variánsok nem azonos belső felbontáson futnak.
5. **GrassDemo point shadows:** nincs caster, ezért a variáns ott nem
   informatív.
6. **Edit mód:** nincs szkript/fizika/animáció a mért frame-ekben; a
   játékmenet-réteg költsége ebből a mérésből nem látszik.
7. **Egy GPU, egy driver:** más GPU/driver/felbontás nem hasonlítható
   közvetlenül.
8. **FPS és 1% low:** a CPU frame-időből származnak, nem a GPU-időből. A
   `native-smaa` 1% low értéke ezért lehet jobb a baseline-nál, miközben a
   GPU-frame drágább; a két metrika nem ugyanazt méri.
9. **Referenciaértékektől való eltérés:** a mért baseline GPU-frame
   (GrassDemo 4,02 ms, PrefabTest 5,53 ms) mintegy 10–15%-kal magasabb a
   megadott ~3,5 / ~5,0 ms-os referenciaértéknél. Ez nem nagyságrendi eltérés;
   valószínűleg a háttérben futó böngészők, a dirty build és a
   megvilágítás/FSR3 preset különbségei okozzák. Tiszta commitos, zárt
   böngészős futással érdemes megerősíteni.

## Következő futás javaslata

- Tiszta commit (vagy legalább a benchmark releváns fájljainak commitja),
  és a `KerberosScriptCoreLib` build hibájának rendezése után új Release build.
- Zárt böngészők mellett, lehetőleg 5 repeat.
- Új variáns: `native-no-aa` (natív, `renderer.aa_mode: none`), hogy az FSR3
  és az SMAA költsége szétváljon.
- Opcionális: `fsr3-balanced` explicit variáns a baseline egyértelmű
  dokumentálásához, és `ray-query` variáns a támogatott GPU-n.

## Fájlok

- `thesis-summary.md` – a dolgozatba illeszthető aggregált táblázatok.
- `summary.md` – futásonkénti részletes táblázatok.
- `runs.csv` – egy sor / futás, minden fő metrikával.
- `manifest.json` – git, GPU, driver, konfiguráció, környezet.
- `config.json` – a használt mérési konfiguráció.
- `KerberosRenderer.log` – az editor naplója a mérésből.
