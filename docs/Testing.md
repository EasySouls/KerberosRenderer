# Testing

Tests use GoogleTest, tracked as the
`KerberosEngine/ThirdParty/googletest` submodule and registered with CTest.
After cloning the repository, initialize all submodules:

```powershell
git submodule update --init --recursive
```

Configure and build the test target with the normal Windows preset:

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug --target KerberosEngineTests KerberosIntegrationTests KerberosEditorE2ETests
```

Run all discovered tests from the generated build directory:

```powershell
ctest --test-dir out\build\vs2026 -C Debug --output-on-failure
```

The tests are grouped by lifecycle depth:

- `KerberosEngineTests` validates project deserialization and activation
  without a graphics context.
- `KerberosIntegrationTests` uses `TestApplication` with a hidden GLFW window,
  Vulkan, renderer, scripting, and the real editor asset-manager load path.
- `KerberosEditorE2ETests` additionally deserializes the configured start scene
  and verifies that it contains entities.

The integration and end-to-end tests require a working Vulkan SDK/device and
the generated `KerberosEditor\Resources\Scripts` assembly. They can take
longer than unit tests because the renderer initializes shaders and GPU
resources.

Run an individual level with:

```powershell
ctest --test-dir out\build\vs2026 -C Debug -R KerberosEngineTests --output-on-failure
ctest --test-dir out\build\vs2026 -C Debug -R ProjectIntegrationTest --output-on-failure
ctest --test-dir out\build\vs2026 -C Debug -R EditorEndToEndTest --output-on-failure
```

The project fixture is `KerberosEditor\TestProject.kbrproj`; keep it and its
`KerberosEditor\Assets` directory available.

Set `-DKBR_BUILD_TESTS=OFF` when configuring a build that should not fetch or
build the GoogleTest target.

## Code coverage

`Scripts/Coverage.ps1` builds the test targets and writes coverage artifacts to
`out\coverage`.

```powershell
# MSVC: reuses the normal Visual Studio build and Microsoft.CodeCoverage.Console.
# Writes msvc.cobertura.xml, msvc.deduplicated.cobertura.xml and, when
# reportgenerator is installed, HTML under out\coverage\msvc-html.
.\Scripts\Coverage.ps1 msvc

# clang-cl: configures out\build\clang-coverage with LLVM instrumentation.
# Writes out\coverage\merged.profdata and HTML under out\coverage\html.
.\Scripts\Coverage.ps1 clang
```

Use `-TestFilter` for a CTest `-R` expression, `-Target` to limit the test
executables that are built and reported, and `-SkipBuild` to reuse an existing
build. `-Target` does not change which tests run; use `-TestFilter` for that.
The clang backend deletes its raw `.profraw` files after a successful report;
pass `-KeepProfiles` to retain them. The MSVC backend
requires the Code Coverage component of Visual Studio 18; the clang backend
requires `llvm-profdata` and `llvm-cov` on `PATH` (the LLVM tools installed
with Visual Studio are sufficient). The MSVC backend instruments the test
processes at runtime, so no coverage rebuild is required; its report is limited
to `KerberosEngine/Source`, `KerberosEditor/Source`, and `Tests` by
`Scripts/Coverage.runsettings`. The clang backend instruments all C++ targets
in its coverage build, and the HTML report filters out `ThirdParty` paths.

The raw MSVC Cobertura file contains the same source file once per test
executable, so its own total is not meaningful. The script merges those entries
into `out\coverage\msvc.deduplicated.cobertura.xml`, which is the report to use
for totals, and prints deduplicated line coverage plus method/full-method
coverage. If `reportgenerator` is on `PATH` (or in
`%USERPROFILE%\.dotnet\tools`), the script runs it with
`-reporttypes:"Html_Dark;TextSummary;Badges"` and writes the result to
`out\coverage\msvc-html`. If ReportGenerator is missing, the script logs a
warning and continues; install it with
`dotnet tool install --global dotnet-reportgenerator-globaltool`.
The deduplicated report carries merged method entries, and the console summary
always reports method and full-method coverage. If your ReportGenerator edition
gates method coverage behind PRO, the console summary still provides it.
ReportGenerator recalculates metrics from its own model, so its method totals
can differ slightly from the script's Cobertura-based summary.

The integration and end-to-end tests are significantly slower under coverage.
Use `-TestFilter` to limit a run to the relevant suites, for example
`-TestFilter "AIEditorModelTest|UITest"`.

## Automated benchmarks

Runtime benchmark automation and the PowerShell driver are documented in
`docs/Benchmarking.md`. A quick validation run is:

```powershell
cmake --build --preset vs2026-release --target KerberosEditor
.\Scripts\Benchmark\Run-Benchmark.ps1 -Config Benchmarks\configs\smoke.json
```

Use `KerberosEngineTests --gtest_filter=SettingsRegistry*:MetricStats*` for the
automation unit tests.
