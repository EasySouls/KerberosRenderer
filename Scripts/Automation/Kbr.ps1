[CmdletBinding()]
param(
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Command,
    [int]$Port = 45454,
    [string]$PortFile = '',
    [int]$TimeoutMilliseconds = 120000
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AutomationClient.ps1')

if ($PortFile -and (Test-Path -LiteralPath $PortFile)) {
    $Port = [int]((Get-Content -LiteralPath $PortFile -Raw | ConvertFrom-Json).port)
}

function Convert-SettingValue {
    param([string]$Text)
    if ($Text -eq 'true') { return $true }
    if ($Text -eq 'false') { return $false }
    if ($Text -match '^-?\d+$') { return [int64]$Text }
    if ($Text -match '^-?\d+\.\d+([eE][+-]?\d+)?$') { return [double]$Text }
    return $Text
}

function Show-Json {
    param([object]$Value)
    $Value | ConvertTo-Json -Depth 32
}

if (-not $Command -or $Command.Count -eq 0) {
    $Command = @('status')
}

$verb = $Command[0].ToLowerInvariant()
$rest = @()
if ($Command.Count -gt 1) { $rest = $Command[1..($Command.Count - 1)] }

switch ($verb) {
    'status' {
        Show-Json (Send-KbrCommand -Port $Port -Command 'app.info' -TimeoutMilliseconds $TimeoutMilliseconds)
    }
    'scenes' {
        Show-Json (Send-KbrCommand -Port $Port -Command 'scene.list' -TimeoutMilliseconds $TimeoutMilliseconds)
    }
    'scene' {
        if ($rest.Count -eq 0) { Show-Json (Send-KbrCommand -Port $Port -Command 'scene.info') }
        elseif ($rest[0] -eq 'info') { Show-Json (Send-KbrCommand -Port $Port -Command 'scene.info') }
        elseif ($rest[0] -eq 'bounds') { Show-Json (Send-KbrCommand -Port $Port -Command 'scene.bounds') }
        elseif ($rest[0] -eq 'stop') { Show-Json (Send-KbrCommand -Port $Port -Command 'scene.stop') }
        elseif ($rest[0] -eq 'mode' -and $rest.Count -ge 2) {
            Show-Json (Send-KbrCommand -Port $Port -Command 'scene.mode' -Arguments @{ mode = $rest[1] })
        }
        elseif ($rest[0] -eq 'pause' -and $rest.Count -ge 2) {
            Show-Json (Send-KbrCommand -Port $Port -Command 'scene.pause' -Arguments @{ paused = ($rest[1] -eq 'true') })
        }
        else {
            Show-Json (Send-KbrCommand -Port $Port -Command 'scene.open' -Arguments @{ path = $rest[0] })
        }
    }
    'settings' {
        $filter = ''
        if ($rest.Count -gt 0) { $filter = $rest[0] }
        Show-Json (Send-KbrCommand -Port $Port -Command 'settings.list' -Arguments @{ filter = $filter })
    }
    'get' {
        if ($rest.Count -eq 0) { Show-Json (Send-KbrCommand -Port $Port -Command 'settings.snapshot') }
        else { Show-Json (Send-KbrCommand -Port $Port -Command 'settings.get' -Arguments @{ names = $rest }) }
    }
    'set' {
        if ($rest.Count -eq 0) { throw 'Usage: set name=value [name=value ...]' }
        $values = @{}
        foreach ($assignment in $rest) {
            $parts = $assignment.Split('=', 2)
            if ($parts.Count -ne 2) { throw "Expected name=value, got '$assignment'" }
            $values[$parts[0]] = Convert-SettingValue $parts[1]
        }
        Show-Json (Send-KbrCommand -Port $Port -Command 'settings.set' -Arguments @{ values = $values })
    }
    'camera' {
        if ($rest.Count -eq 0 -or $rest[0] -eq 'get') {
            Show-Json (Send-KbrCommand -Port $Port -Command 'camera.get')
        }
        elseif ($rest[0] -eq 'frame') {
            Show-Json (Send-KbrCommand -Port $Port -Command 'camera.frame')
        }
        else {
            throw 'Usage: camera [get|frame]'
        }
    }
    'viewport' {
        if ($rest.Count -ge 2) {
            Show-Json (Send-KbrCommand -Port $Port -Command 'viewport.set' -Arguments @{ resolution = @([int]$rest[0], [int]$rest[1]) })
        }
        else {
            Show-Json (Send-KbrCommand -Port $Port -Command 'viewport.reset')
        }
    }
    'shot' {
        if ($rest.Count -eq 0) { throw 'Usage: shot <path> [window|viewport]' }
        $path = $rest[0]
        $source = 'viewport'
        if ($rest.Count -ge 2) { $source = $rest[1] }
        if (-not [System.IO.Path]::IsPathRooted($path)) {
            $path = [System.IO.Path]::GetFullPath((Join-Path (Get-Location).Path $path))
        }
        $result = Send-KbrCommand -Port $Port -Command 'screenshot.capture' `
            -Arguments @{ path = $path; source = $source } -TimeoutMilliseconds $TimeoutMilliseconds
        if ($source -eq 'window') {
            for ($i = 0; $i -lt 300; $i++) {
                $status = Send-KbrCommand -Port $Port -Command 'screenshot.status'
                if (-not $status.pending) {
                    if ($status.error) { throw "Screenshot failed: $($status.error)" }
                    break
                }
                Start-Sleep -Milliseconds 100
            }
            Show-Json $status
        }
        else {
            Show-Json $result
        }
    }
    'entities' {
        $entityArguments = @{}
        if ($rest.Count -gt 0) { $entityArguments.filter = $rest[0] }
        Show-Json (Send-KbrCommand -Port $Port -Command 'scene.entities' -Arguments $entityArguments)
    }
    'select' {
        if ($rest.Count -eq 0) { throw 'Usage: select <name>' }
        Show-Json (Send-KbrCommand -Port $Port -Command 'entity.select' -Arguments @{ name = ($rest -join ' ') })
    }
    'bench' {
        $warmup = 120
        $frames = 600
        $out = ''
        $label = 'cli-run'
        for ($i = 0; $i -lt $rest.Count; $i++) {
            switch ($rest[$i]) {
                '--warmup' { $warmup = [int]$rest[++$i] }
                '--frames' { $frames = [int]$rest[++$i] }
                '--out' { $out = $rest[++$i] }
                '--label' { $label = $rest[++$i] }
                default { throw "Unknown bench option '$($rest[$i])'" }
            }
        }
        if (-not $out) {
            $out = Join-Path $PSScriptRoot ("..\..\Benchmarks\results\cli_" + (Get-Date -Format 'yyyyMMdd_HHmmss') + '.csv')
        }
        if (-not [System.IO.Path]::IsPathRooted($out)) {
            $out = Join-Path (Get-Location).Path $out
        }
        $out = [System.IO.Path]::GetFullPath($out)
        $result = Invoke-KbrBenchmark -Port $Port -StartArguments @{
            label = $label
            warmupFrames = $warmup
            sampleFrames = $frames
            outputCsv = $out
        }
        Show-Json $result
    }
    'request' {
        if ($rest.Count -eq 0) { throw 'Usage: request <json-request>' }
        $requestText = $rest -join ' '
        $request = $requestText | ConvertFrom-Json
        Show-Json (Send-KbrCommand -Port $Port -Command $request.cmd -Arguments $request.args)
    }
    'quit' {
        Show-Json (Send-KbrCommand -Port $Port -Command 'app.quit')
    }
    'help' {
        Show-Json (Send-KbrCommand -Port $Port -Command 'help')
    }
    default {
        throw "Unknown command '$verb'. Use status, scenes, scene, settings, get, set, camera, viewport, shot, entities, select, bench, request or quit."
    }
}
