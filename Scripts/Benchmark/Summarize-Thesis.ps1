[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$ResultDirectory
)

$ErrorActionPreference = 'Stop'
[System.Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture

$ResultDirectory = (Resolve-Path -LiteralPath $ResultDirectory).Path
$runsPath = Join-Path $ResultDirectory 'runs.csv'
$manifestPath = Join-Path $ResultDirectory 'manifest.json'
$rawDirectory = Join-Path $ResultDirectory 'raw'

$rows = @()
if (Test-Path -LiteralPath $rawDirectory) {
    foreach ($rawFile in Get-ChildItem -LiteralPath $rawDirectory -Filter '*.json') {
        $raw = Get-Content -LiteralPath $rawFile.FullName -Raw | ConvertFrom-Json
        $row = [ordered]@{
            run_id = $raw.runId
            scene = $raw.scene
            variant = $raw.variant
            repeat = $raw.repeat
            sampled_frames = $raw.sampledFrames
            invalid_gpu_samples = $raw.invalidGpuSamples
        }
        foreach ($property in $raw.metrics.PSObject.Properties) {
            $column = $property.Name -replace '\.', '_'
            $row["${column}_mean"] = $property.Value.mean
            $row["${column}_p95"] = $property.Value.p95
        }
        $rows += [pscustomobject]$row
    }
}
if ($rows.Count -eq 0) {
    if (-not (Test-Path -LiteralPath $runsPath)) { throw "Missing runs.csv/raw results in $ResultDirectory" }
    $rows = @(Import-Csv -LiteralPath $runsPath)
}
if ($rows.Count -eq 0) { throw "No completed benchmark results in $ResultDirectory" }

$manifest = $null
if (Test-Path -LiteralPath $manifestPath) {
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
}

function Fmt {
    param([object]$Value, [string]$Format = 'F3')
    if ($null -eq $Value -or "$Value" -eq '') { return '' }
    return [string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:$Format}", [double]$Value)
}

function Get-Average {
    param([object[]]$Values)
    $numbers = @($Values | Where-Object { $null -ne $_ -and "$_" -ne '' } | ForEach-Object { [double]$_ })
    if ($numbers.Count -eq 0) { return $null }
    return ($numbers | Measure-Object -Average).Average
}

function Get-StdDev {
    param([object[]]$Values)
    $numbers = @($Values | Where-Object { $null -ne $_ -and "$_" -ne '' } | ForEach-Object { [double]$_ })
    if ($numbers.Count -le 1) { return 0.0 }
    $mean = ($numbers | Measure-Object -Average).Average
    $sum = 0.0
    foreach ($number in $numbers) { $sum += ($number - $mean) * ($number - $mean) }
    return [math]::Sqrt($sum / ($numbers.Count - 1))
}

function Get-GroupAverage {
    param([object[]]$Group, [string]$Property)
    return Get-Average -Values @($Group | ForEach-Object { $_.$Property })
}

function SceneId {
    param([string]$Path)
    return [System.IO.Path]::GetFileNameWithoutExtension($Path)
}

$groups = @{}
foreach ($row in $rows) {
    $key = "$(SceneId $row.scene)|$($row.variant)"
    if (-not $groups.ContainsKey($key)) { $groups[$key] = New-Object System.Collections.ArrayList }
    $null = $groups[$key].Add($row)
}

$orderedKeys = @($groups.Keys | Sort-Object {
    $parts = $_ -split '\|', 2
    "$($parts[0])__$($parts[1])"
})

$md = New-Object System.Text.StringBuilder
$null = $md.AppendLine('# Thesis-ready aggregated benchmark')
$null = $md.AppendLine()
$null = $md.AppendLine("- Source: ``$(Split-Path $ResultDirectory -Leaf)``")
if ($manifest) {
    $null = $md.AppendLine("- Date: $($manifest.startedAt)")
    $null = $md.AppendLine("- GPU: $($manifest.app.device)")
    $null = $md.AppendLine("- Vulkan: $($manifest.app.api_version), driver: $($manifest.app.driver_version), present: $($manifest.app.present_mode)")
    $null = $md.AppendLine("- Resolution: $($manifest.resolution[0])x$($manifest.resolution[1]), mode: $($manifest.mode)")
    $null = $md.AppendLine("- Warmup: $($manifest.warmupFrames), samples: $($manifest.sampleFrames), repeats: $($manifest.repeats)")
    $null = $md.AppendLine("- Git: $($manifest.gitCommit)$(if ($manifest.gitDirty) { ' (dirty)' })")
}
$null = $md.AppendLine()
$null = $md.AppendLine('Results are the mean of the per-run means; the value in parentheses is the sample standard deviation across repeats.')
$null = $md.AppendLine()

$null = $md.AppendLine('## CPU / GPU overview')
$null = $md.AppendLine()
$null = $md.AppendLine('| Scene / variant | CPU frame (ms) | CPU active (ms) | CPU active no-UI (ms) | GPU frame (ms) | GPU p95 (ms) | FPS | 1% low | Objects | Vertices |')
$null = $md.AppendLine('|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|')

foreach ($key in $orderedKeys) {
    $group = @($groups[$key])
    $parts = $key -split '\|', 2
    $scene = $parts[0]
    $variant = $parts[1]
    $cpu = Get-GroupAverage $group 'cpu_frame_ms_mean'
    $cpuStd = Get-StdDev -Values @($group | ForEach-Object { $_.cpu_frame_ms_mean })
    $active = Get-GroupAverage $group 'cpu_active_ms_mean'
    $activeStd = Get-StdDev -Values @($group | ForEach-Object { $_.cpu_active_ms_mean })
    $noUi = Get-GroupAverage $group 'cpu_active_no_ui_ms_mean'
    $noUiStd = Get-StdDev -Values @($group | ForEach-Object { $_.cpu_active_no_ui_ms_mean })
    $gpu = Get-GroupAverage $group 'gpu_frame_ms_mean'
    $gpuStd = Get-StdDev -Values @($group | ForEach-Object { $_.gpu_frame_ms_mean })
    $p95 = Get-GroupAverage $group 'gpu_frame_ms_p95'
    $fps = Get-GroupAverage $group 'cpu_fps_mean'
    $low = Get-GroupAverage $group 'fps_1pct_low_mean'
    $objects = Get-GroupAverage $group 'render_objects_mean'
    $vertices = Get-GroupAverage $group 'render_vertices_mean'

    $null = $md.AppendLine(("| {0} / {1} | {2} ({3}) | {4} ({5}) | {6} ({7}) | {8} ({9}) | {10} | {11} | {12} | {13} | {14} |" -f `
        $scene, $variant, (Fmt $cpu), (Fmt $cpuStd), (Fmt $active), (Fmt $activeStd), (Fmt $noUi), (Fmt $noUiStd),
        (Fmt $gpu), (Fmt $gpuStd), (Fmt $p95), (Fmt $fps 'F2'), (Fmt $low 'F2'), (Fmt $objects 'F1'), (Fmt $vertices 'F0')))
}

$passes = @(
    @('Depth', 'gpu_depth_prepass_ms_mean'),
    @('Shadow', 'gpu_shadow_ms_mean'),
    @('Omni', 'gpu_omni_shadow_ms_mean'),
    @('Culling', 'gpu_light_culling_ms_mean'),
    @('Opaque', 'gpu_opaque_ms_mean'),
    @('Grass', 'gpu_grass_ms_mean'),
    @('Particles', 'gpu_particles_draw_ms_mean'),
    @('Transparent', 'gpu_transparent_ms_mean'),
    @('Resolve', 'gpu_transparency_resolve_ms_mean'),
    @('Bloom', 'gpu_bloom_ms_mean'),
    @('AO', 'gpu_ao_ms_mean'),
    @('AA', 'gpu_aa_ms_mean'),
    @('Tonemap', 'gpu_tonemap_ms_mean'),
    @('Upscale', 'gpu_upscale_ms_mean'),
    @('UI', 'gpu_game_ui_ms_mean')
)

$null = $md.AppendLine()
$null = $md.AppendLine('## GPU pass breakdown (mean ms)')
$null = $md.AppendLine()
$header = '| Scene / variant | Frame | ' + (($passes | ForEach-Object { $_[0] }) -join ' | ') + ' |'
$null = $md.AppendLine($header)
$null = $md.AppendLine(('|---|---:|' + (($passes | ForEach-Object { '---:|' }) -join '')))

foreach ($key in $orderedKeys) {
    $group = @($groups[$key])
    $parts = $key -split '\|', 2
    $frame = Fmt (Get-GroupAverage $group 'gpu_frame_ms_mean')
    $cells = @()
    foreach ($pass in $passes) {
        $cells += Fmt (Get-GroupAverage $group $pass[1])
    }
    $null = $md.AppendLine(("| {0} / {1} | {2} | {3} |" -f $parts[0], $parts[1], $frame, ($cells -join ' | ')))
}

$null = $md.AppendLine()
$null = $md.AppendLine('## Feature deltas relative to baseline (GPU frame mean)')
$null = $md.AppendLine()
$null = $md.AppendLine('| Scene | Baseline (ms) | no-gtao | no-point-shadows | fsr3-quality | native-smaa |')
$null = $md.AppendLine('|---|---:|---:|---:|---:|---:|')

$sceneNames = @($orderedKeys | ForEach-Object { ($_ -split '\|', 2)[0] } | Select-Object -Unique)
$variantNames = @('no-gtao', 'no-point-shadows', 'fsr3-quality', 'native-smaa')
foreach ($scene in $sceneNames) {
    $baseline = Get-GroupAverage @($groups["$scene|baseline"]) 'gpu_frame_ms_mean'
    $cells = @()
    foreach ($variant in $variantNames) {
        $value = Get-GroupAverage @($groups["$scene|$variant"]) 'gpu_frame_ms_mean'
        if ($null -eq $value -or $null -eq $baseline -or $baseline -le 0) {
            $cells += ''
        }
        else {
            $delta = ($value - $baseline) / $baseline * 100.0
            $cells += "$(Fmt $value) ($(Fmt $delta 'F1')%)"
        }
    }
    $null = $md.AppendLine(("| {0} | {1} | {2} | {3} | {4} | {5} |" -f $scene, (Fmt $baseline), $cells[0], $cells[1], $cells[2], $cells[3]))
}

$null = $md.AppendLine()
$null = $md.AppendLine('Notes:')
$null = $md.AppendLine('- `gpu.frame_ms` is the scene render graph only; editor ImGui and presentation are excluded.')
$null = $md.AppendLine('- `cpu.active_ms` excludes the GPU fence wait and swapchain acquire; `cpu.active_no_ui_ms` also excludes the editor ImGui scopes.')
$null = $md.AppendLine('- FSR3 quality renders at a lower internal resolution; compare render sizes in the raw result JSON when relevant.')

$outputPath = Join-Path $ResultDirectory 'thesis-summary.md'
$md.ToString() | Set-Content -LiteralPath $outputPath -Encoding UTF8
Write-Host "Thesis summary written to: $outputPath"
