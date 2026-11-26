[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Config,
    [string]$Preset = 'vs2026-release',
    [string]$ConfigurePreset = 'vs2026',
    [string]$Configuration = 'Release',
    [string]$Executable = '',
    [string]$OutputRoot = '',
    [string]$Compare = '',
    [switch]$Build,
    [switch]$KeepOpen,
    [switch]$AllowDebug
)

$ErrorActionPreference = 'Stop'
[System.Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture
. (Join-Path $PSScriptRoot '..\Automation\AutomationClient.ps1')

function Format-Invariant {
    param([object]$Value, [string]$Format = 'F3')
    if ($null -eq $Value) { return '' }
    return [string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:$Format}", [double]$Value)
}

function Get-ResultMetric {
    param([object]$Result, [string]$Metric, [string]$Stat = 'mean')
    $node = $Result.metrics.PSObject.Properties[$Metric]
    if ($null -eq $node) { return $null }
    $statNode = $node.Value.PSObject.Properties[$Stat]
    if ($null -eq $statNode) { return $null }
    return $statNode.Value
}

function Sanitize-Id {
    param([string]$Text)
    return ($Text -replace '[^A-Za-z0-9_.-]+', '_')
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not [System.IO.Path]::IsPathRooted($Config)) {
    $Config = Join-Path $repoRoot $Config
}
$configData = Get-Content -LiteralPath $Config -Raw | ConvertFrom-Json

$projectPath = $configData.project
if (-not [System.IO.Path]::IsPathRooted($projectPath)) {
    $projectPath = Join-Path $repoRoot $projectPath
}
$projectPath = (Resolve-Path -LiteralPath $projectPath).Path

if (-not $Executable) {
    if ($configData.PSObject.Properties['executable'] -and $configData.executable) {
        $Executable = $configData.executable
    }
    else {
        $Executable = "out/build/vs2026/KerberosEditor/$Configuration/KerberosEditor.exe"
    }
}
if (-not [System.IO.Path]::IsPathRooted($Executable)) {
    $Executable = Join-Path $repoRoot $Executable
}
$Executable = [System.IO.Path]::GetFullPath($Executable)

if ($Build) {
    Push-Location $repoRoot
    try {
        & cmake --preset $ConfigurePreset
        if ($LASTEXITCODE -ne 0) { throw "Configure failed ($ConfigurePreset)." }
        & cmake --build --preset $Preset --target KerberosEditor
        if ($LASTEXITCODE -ne 0) { throw "Build failed ($Preset)." }
    }
    finally {
        Pop-Location
    }
}

if (-not (Test-Path -LiteralPath $Executable)) {
    throw "KerberosEditor executable not found: $Executable"
}
if (-not $AllowDebug -and $Executable -match '\\[Dd]ebug\\') {
    throw "Refusing to benchmark a Debug executable ('$Executable'). Use -AllowDebug only for smoke tests."
}

$resolution = @(1920, 1080)
if ($configData.PSObject.Properties['resolution'] -and $configData.resolution) {
    $resolution = @([int]$configData.resolution[0], [int]$configData.resolution[1])
}

$warmupFrames = 120
$sampleFrames = 600
$settleFrames = 8
$repeats = 3
$mode = 'edit'
$fixedDeltaTime = $null
if ($configData.PSObject.Properties['warmupFrames']) { $warmupFrames = [int]$configData.warmupFrames }
if ($configData.PSObject.Properties['sampleFrames']) { $sampleFrames = [int]$configData.sampleFrames }
if ($configData.PSObject.Properties['settleFrames']) { $settleFrames = [int]$configData.settleFrames }
if ($configData.PSObject.Properties['repeats']) { $repeats = [int]$configData.repeats }
if ($configData.PSObject.Properties['mode']) { $mode = [string]$configData.mode }
if ($configData.PSObject.Properties['fixedDeltaTime']) { $fixedDeltaTime = [double]$configData.fixedDeltaTime }

$variants = @($configData.variants)
if ($variants.Count -eq 0) {
    $variants = @([pscustomobject]@{ name = 'baseline'; settings = @{} })
}
$scenes = @($configData.scenes)
if ($scenes.Count -eq 0) {
    throw "Config must contain at least one scene."
}

$timestamp = Get-Date -Format 'yyyyMMdd_HHmmss'
if (-not $OutputRoot) { $OutputRoot = Join-Path $repoRoot 'Benchmarks\results' }
if (-not [System.IO.Path]::IsPathRooted($OutputRoot)) { $OutputRoot = Join-Path $repoRoot $OutputRoot }
$OutputRoot = [System.IO.Path]::GetFullPath($OutputRoot)
$runName = "$($configData.name)"
if (-not $runName) { $runName = 'benchmark' }
$runRoot = Join-Path $OutputRoot "$($timestamp)_$(Sanitize-Id $runName)"
$framesDir = Join-Path $runRoot 'frames'
$rawDir = Join-Path $runRoot 'raw'
$logsDir = Join-Path $runRoot 'logs'
$runtimeDir = Join-Path $repoRoot 'Benchmarks\runtime'
New-Item -ItemType Directory -Force -Path $framesDir, $rawDir, $logsDir, $runtimeDir | Out-Null

$portFile = Join-Path $runtimeDir ("control_" + [Guid]::NewGuid().ToString('N') + '.json')
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = ([System.Net.IPEndPoint]$listener.LocalEndpoint).Port
$listener.Stop()

$exeDirectory = Split-Path -Parent $Executable
$presentMode = ''
if ($configData.PSObject.Properties['presentMode']) { $presentMode = [string]$configData.presentMode }
$startArguments = "--project `"$projectPath`" --automation-port $port --automation-port-file `"$portFile`""
if ($presentMode) { $startArguments += " --present-mode $presentMode" }
$process = $null
$results = New-Object System.Collections.ArrayList
$startedAt = Get-Date

try {
    $process = Start-Process -FilePath $Executable -WorkingDirectory $exeDirectory -ArgumentList $startArguments -PassThru
    $port = Wait-KbrReady -Process $process -PortFile $portFile
    $appInfo = Send-KbrCommand -Port $port -Command 'app.info'

    if ($appInfo.build -ne 'Release' -and -not $AllowDebug) {
        throw "Automation endpoint reports build '$($appInfo.build)'; benchmarks must run in Release."
    }

    $null = Send-KbrCommand -Port $port -Command 'viewport.set' -Arguments @{ resolution = $resolution }
    $sceneList = Send-KbrCommand -Port $port -Command 'scene.list'

    foreach ($scene in $scenes) {
        $sceneName = [string]$scene.name
        if (-not $sceneName) { $sceneName = [System.IO.Path]::GetFileNameWithoutExtension([string]$scene.path) }
        $sceneId = Sanitize-Id $sceneName

        foreach ($variant in $variants) {
            $variantName = [string]$variant.name
            if (-not $variantName) { $variantName = 'variant' }
            $variantId = Sanitize-Id $variantName
            $variantSettings = @{}
            if ($variant.PSObject.Properties['settings'] -and $variant.settings) {
                foreach ($property in $variant.settings.PSObject.Properties) {
                    $variantSettings[$property.Name] = $property.Value
                }
            }

            for ($repeat = 1; $repeat -le $repeats; $repeat++) {
                $runId = "$($sceneId)__$($variantId)__r$repeat"
                Write-Host "Benchmark run: $runId"
                $csvPath = Join-Path $framesDir "$runId.csv"

                $startArgs = @{
                    runId = $runId
                    label = $runId
                    scene = [string]$scene.path
                    variant = $variantName
                    repeat = $repeat
                    mode = $mode
                    settleFrames = $settleFrames
                    warmupFrames = $warmupFrames
                    sampleFrames = $sampleFrames
                    outputCsv = $csvPath
                    reloadScene = [bool]$configData.reloadScene
                    settings = $variantSettings
                    metadata = @{
                        sceneName = $sceneName
                        config = $configData.name
                        repeat = $repeat
                    }
                }
                if ($null -ne $fixedDeltaTime) { $startArgs.fixedDeltaTime = $fixedDeltaTime }
                if ($scene.PSObject.Properties['camera'] -and $scene.camera) { $startArgs.camera = $scene.camera }

                $result = Invoke-KbrBenchmark -Port $port -StartArguments $startArgs -TimeoutSeconds 900
                $null = $results.Add($result)
                $result | ConvertTo-Json -Depth 64 | Set-Content -LiteralPath (Join-Path $rawDir "$runId.json") -Encoding UTF8
                Write-Host ("  CPU {0} ms, GPU {1} ms, {2} samples" -f `
                    (Format-Invariant (Get-ResultMetric $result 'cpu.frame_ms' 'mean') 'F3'), `
                    (Format-Invariant (Get-ResultMetric $result 'gpu.frame_ms' 'mean') 'F3'), `
                    $result.sampledFrames)
            }
        }
    }

    $null = Send-KbrCommand -Port $port -Command 'viewport.reset'
    if (-not $KeepOpen) {
        try { $null = Send-KbrCommand -Port $port -Command 'app.quit' } catch { }
    }
}
finally {
    if (-not $KeepOpen -and $process -and -not $process.HasExited) {
        try {
            if (-not $process.WaitForExit(15000)) {
                Stop-Process -Id $process.Id -Force
            }
        }
        catch {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
        }
    }

    $engineLog = Join-Path $exeDirectory 'KerberosRenderer.log'
    if (Test-Path -LiteralPath $engineLog) {
        try {
            Copy-Item -LiteralPath $engineLog -Destination (Join-Path $logsDir 'KerberosRenderer.log') -Force
        }
        catch {
            Write-Warning "Could not copy the engine log: $($_.Exception.Message)"
        }
    }
    if (Test-Path -LiteralPath $portFile) {
        Remove-Item -LiteralPath $portFile -Force -ErrorAction SilentlyContinue
    }
}

if ($results.Count -eq 0) {
    throw "No benchmark results were produced."
}

$keyMetrics = @(
    'cpu.frame_ms', 'cpu.active_ms', 'cpu.active_no_ui_ms', 'cpu.fps', 'fps.1pct_low',
    'cpu.present_ms',
    'gpu.frame_ms', 'gpu.depth_prepass_ms', 'gpu.opaque_ms', 'gpu.grass_ms', 'gpu.shadow_ms',
    'gpu.omni_shadow_ms', 'gpu.light_culling_ms', 'gpu.ao_ms', 'gpu.aa_ms', 'gpu.upscale_ms',
    'gpu.transparent_ms', 'gpu.transparency_resolve_ms', 'gpu.particles_simulate_ms',
    'gpu.particles_draw_ms', 'gpu.bloom_ms', 'gpu.tonemap_ms', 'gpu.game_ui_ms',
    'gpu.untimed_ms', 'render.objects', 'render.vertices'
)

$wideRows = New-Object System.Collections.ArrayList
$longRows = New-Object System.Collections.ArrayList
foreach ($result in $results) {
    $wide = [ordered]@{
        run_id = $result.runId
        scene = $result.scene
        variant = $result.variant
        repeat = $result.repeat
        sampled_frames = $result.sampledFrames
        invalid_gpu_samples = $result.invalidGpuSamples
        duration_seconds = Format-Invariant $result.durationSeconds 'F3'
        process_cpu_ms = Format-Invariant $result.processCpuMs 'F1'
    }
    foreach ($metric in $keyMetrics) {
        $wide[($metric -replace '\.', '_') + '_mean'] = Get-ResultMetric $result $metric 'mean'
        $wide[($metric -replace '\.', '_') + '_p95'] = Get-ResultMetric $result $metric 'p95'
    }
    $null = $wideRows.Add([pscustomobject]$wide)

    foreach ($metric in $result.metrics.PSObject.Properties) {
        $null = $longRows.Add([pscustomobject]@{
            run_id = $result.runId
            scene = $result.scene
            variant = $result.variant
            repeat = $result.repeat
            metric = $metric.Name
            count = $metric.Value.count
            mean = $metric.Value.mean
            median = $metric.Value.median
            p95 = $metric.Value.p95
            p99 = $metric.Value.p99
            min = $metric.Value.min
            max = $metric.Value.max
            stddev = $metric.Value.stddev
        })
    }
}

$wideRows | Export-Csv -LiteralPath (Join-Path $runRoot 'runs.csv') -NoTypeInformation -Encoding UTF8
$longRows | Export-Csv -LiteralPath (Join-Path $runRoot 'summary.csv') -NoTypeInformation -Encoding UTF8

$gitCommit = ''
$gitStatus = ''
Push-Location $repoRoot
try {
    $gitCommit = (& git rev-parse HEAD) 2>$null
    $gitStatus = (& git status --porcelain) -join "`n"
}
finally {
    Pop-Location
}

$runWarnings = New-Object System.Collections.ArrayList
foreach ($result in $results) {
    $objects = Get-ResultMetric $result 'render.objects' 'mean'
    if ($null -ne $objects -and [double]$objects -le 0.0) {
        $null = $runWarnings.Add("$($result.runId): zero render objects (the scene may use unsupported model assets or point away from geometry).")
    }
    if ($result.invalidGpuSamples -gt 0) {
        $null = $runWarnings.Add("$($result.runId): $($result.invalidGpuSamples) invalid GPU timing samples.")
    }
    if ($result.warnings.Count -gt 0) {
        foreach ($warning in $result.warnings) {
            $null = $runWarnings.Add("$($result.runId): $warning")
        }
    }
}

try { $cpuName = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name } catch { $cpuName = '' }
try { $gpuNames = @(Get-CimInstance Win32_VideoController | Select-Object -ExpandProperty Name) } catch { $gpuNames = @() }
try { $osName = (Get-CimInstance Win32_OperatingSystem).Caption } catch { $osName = '' }

$manifest = [ordered]@{
    name = $configData.name
    startedAt = $startedAt.ToString('o')
    finishedAt = (Get-Date).ToString('o')
    configPath = (Resolve-Path -LiteralPath $Config).Path
    repoRoot = $repoRoot
    project = $projectPath
    executable = $Executable
    preset = $Preset
    configuration = $Configuration
    gitCommit = "$gitCommit".Trim()
    gitDirty = -not [string]::IsNullOrWhiteSpace($gitStatus)
    host = [ordered]@{
        cpu = $cpuName
        gpu = $gpuNames
        os = $osName
        powershell = $PSVersionTable.PSVersion.ToString()
    }
    app = $appInfo
    resolution = $resolution
    requestedPresentMode = $presentMode
    mode = $mode
    warmupFrames = $warmupFrames
    sampleFrames = $sampleFrames
    settleFrames = $settleFrames
    repeats = $repeats
    sceneCount = $scenes.Count
    variantCount = $variants.Count
    warnings = @($runWarnings)
}
$manifest | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath (Join-Path $runRoot 'manifest.json') -Encoding UTF8
Copy-Item -LiteralPath $Config -Destination (Join-Path $runRoot 'config.json') -Force

if ($runWarnings.Count -gt 0) {
    Write-Warning "Benchmark produced $($runWarnings.Count) warning(s); see manifest.json."
}

$markdown = New-Object System.Text.StringBuilder
$null = $markdown.AppendLine("# Kerberos benchmark - $($configData.name)")
$null = $markdown.AppendLine()
$null = $markdown.AppendLine("- Date: $($startedAt.ToString('yyyy-MM-dd HH:mm:ss'))")
$null = $markdown.AppendLine("- GPU: $($appInfo.device)")
$null = $markdown.AppendLine("- Driver: $($appInfo.driver_version), Vulkan $($appInfo.api_version), present mode: $($appInfo.present_mode)")
$null = $markdown.AppendLine("- Resolution: $($resolution[0])x$($resolution[1]), mode: $mode")
$null = $markdown.AppendLine("- Warmup: $warmupFrames frames, samples: $sampleFrames, repeats: $repeats")
$null = $markdown.AppendLine("- Git: $("$gitCommit".Trim())$(if (-not [string]::IsNullOrWhiteSpace($gitStatus)) { ' (dirty)' })")
if ($runWarnings.Count -gt 0) {
    $null = $markdown.AppendLine("- Warnings: $($runWarnings.Count) (see manifest.json)")
}
$null = $markdown.AppendLine()
$null = $markdown.AppendLine("| Run | CPU frame mean (ms) | CPU active mean (ms) | CPU p95 (ms) | GPU mean (ms) | GPU p95 (ms) | FPS mean | 1% low | Untimed GPU (ms) |")
$null = $markdown.AppendLine("|---|---:|---:|---:|---:|---:|---:|---:|---:|")

foreach ($result in $results) {
    $null = $markdown.AppendLine(("| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} |" -f `
        $result.runId, `
        (Format-Invariant (Get-ResultMetric $result 'cpu.frame_ms' 'mean')), `
        (Format-Invariant (Get-ResultMetric $result 'cpu.active_ms' 'mean')), `
        (Format-Invariant (Get-ResultMetric $result 'cpu.frame_ms' 'p95')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.frame_ms' 'mean')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.frame_ms' 'p95')), `
        (Format-Invariant (Get-ResultMetric $result 'cpu.fps' 'mean') 'F2'), `
        (Format-Invariant (Get-ResultMetric $result 'fps.1pct_low' 'mean') 'F2'), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.untimed_ms' 'mean'))))
}

$null = $markdown.AppendLine()
$null = $markdown.AppendLine("## GPU pass breakdown (mean ms)")
$null = $markdown.AppendLine()
$null = $markdown.AppendLine("| Run | Frame | Opaque | Shadow | Omni | AO | AA | Upscale | Transparent | Grass | Particles | UI |")
$null = $markdown.AppendLine("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
foreach ($result in $results) {
    $null = $markdown.AppendLine(("| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} | {9} | {10} | {11} |" -f `
        $result.runId, `
        (Format-Invariant (Get-ResultMetric $result 'gpu.frame_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.opaque_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.shadow_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.omni_shadow_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.ao_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.aa_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.upscale_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.transparent_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.grass_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.particles_draw_ms')), `
        (Format-Invariant (Get-ResultMetric $result 'gpu.game_ui_ms'))))
}

$markdown.ToString() | Set-Content -LiteralPath (Join-Path $runRoot 'summary.md') -Encoding UTF8

if ($Compare) {
    if (-not [System.IO.Path]::IsPathRooted($Compare)) { $Compare = Join-Path $repoRoot $Compare }
    $baselineRows = Import-Csv -LiteralPath $Compare
    $currentById = @{}
    foreach ($row in $wideRows) { $currentById[$row.run_id] = $row }

    $comparison = New-Object System.Collections.ArrayList
    foreach ($base in $baselineRows) {
        if (-not $currentById.ContainsKey($base.run_id)) { continue }
        $current = $currentById[$base.run_id]
        foreach ($metric in @('cpu_frame_ms_mean', 'gpu_frame_ms_mean', 'gpu_frame_ms_p95', 'gpu_opaque_ms_mean', 'gpu_ao_ms_mean')) {
            $baseValue = [double]$base.$metric
            $currentValue = [double]$current.$metric
            if ($baseValue -le 0) { continue }
            $delta = ($currentValue - $baseValue) / $baseValue * 100.0
            $null = $comparison.Add([pscustomobject]@{
                run_id = $base.run_id
                metric = $metric
                baseline = $baseValue
                current = $currentValue
                delta_percent = $delta
            })
        }
    }

    $comparison | Export-Csv -LiteralPath (Join-Path $runRoot 'comparison.csv') -NoTypeInformation -Encoding UTF8
    $comparisonMd = New-Object System.Text.StringBuilder
    $null = $comparisonMd.AppendLine("# Benchmark comparison")
    $null = $comparisonMd.AppendLine()
    $null = $comparisonMd.AppendLine("| Run | Metric | Baseline | Current | Delta |")
    $null = $comparisonMd.AppendLine("|---|---|---:|---:|---:|")
    foreach ($row in $comparison) {
        $null = $comparisonMd.AppendLine(("| {0} | {1} | {2} | {3} | {4}% |" -f `
            $row.run_id, $row.metric, (Format-Invariant $row.baseline), (Format-Invariant $row.current),
            (Format-Invariant $row.delta_percent 'F2')))
    }
    $comparisonMd.ToString() | Set-Content -LiteralPath (Join-Path $runRoot 'comparison.md') -Encoding UTF8
}

try {
    & (Join-Path $PSScriptRoot 'Summarize-Thesis.ps1') -ResultDirectory $runRoot
}
catch {
    Write-Warning "Could not create the aggregated thesis summary: $($_.Exception.Message)"
}

Write-Host ""
Write-Host "Results written to: $runRoot"
Write-Host "Summary: $(Join-Path $runRoot 'summary.md')"
Write-Host "Thesis:  $(Join-Path $runRoot 'thesis-summary.md')"
Write-Host "Runs:    $(Join-Path $runRoot 'runs.csv')"
