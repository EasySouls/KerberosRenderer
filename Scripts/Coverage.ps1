#Requires -Version 5.1

<#
.SYNOPSIS
    Builds and runs the KerberosRenderer tests with code coverage.

.DESCRIPTION
    msvc  - uses the existing Visual Studio build and Microsoft.CodeCoverage.Console
            (Cobertura XML). The test binaries do not need a coverage-instrumented
            rebuild, only their PDBs are required. The raw Cobertura output is
            deduplicated by source file, line and method coverage are printed, and
            an HTML report is generated when reportgenerator is installed.

    clang - configures and builds a dedicated Ninja + clang-cl coverage build and
            reports with llvm-profdata/llvm-cov (console table and HTML).

    Reports are written to out\coverage unless -OutputDir is specified.

.PARAMETER Toolchain
    Coverage backend: msvc or clang.

.PARAMETER Configuration
    MSVC build configuration. Defaults to Debug. Ignored for the clang build, which
    uses the RelWithDebInfo settings from the ninja-clang-relwithdebinfo preset.

.PARAMETER OutputDir
    Directory for coverage artifacts. Defaults to out\coverage.

.PARAMETER Target
    Test executables to build. Defaults to all four test targets.

.PARAMETER TestFilter
    Optional CTest -R regular expression used to select tests.

.PARAMETER CodeCoverageConsole
    Explicit path to Microsoft.CodeCoverage.Console.exe. By default the script
    searches the Visual Studio installations reported by vswhere.

.PARAMETER SkipBuild
    Reuse the existing build directory without configuring or building.

.PARAMETER KeepProfiles
    Keep the raw .profraw files after a successful clang report. By default they
    are removed once merged so out\coverage stays small.

.EXAMPLE
    .\Scripts\Coverage.ps1 msvc

.EXAMPLE
    .\Scripts\Coverage.ps1 clang -TestFilter KerberosEngineTests

.EXAMPLE
    .\Scripts\Coverage.ps1 msvc -SkipBuild -TestFilter AITests -Configuration Debug
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateSet('msvc', 'clang')]
    [string]$Toolchain,

    [string]$Configuration = '',

    [string]$OutputDir = '',

    [string[]]$Target = @(
        'KerberosEngineTests',
        'KerberosEditorModelTests',
        'KerberosIntegrationTests',
        'KerberosEditorE2ETests'
    ),

    [string]$TestFilter = '',

    [string]$CodeCoverageConsole = '',

    [switch]$SkipBuild,

    [switch]$KeepProfiles
)

$ErrorActionPreference = 'Stop'

# llvm-cov writes useful warnings to stderr (for example about functions with
# mismatched data). On PowerShell 7 this must not turn a successful command
# into a terminating error.
if (Get-Variable -Name PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue) {
    $PSNativeCommandUseErrorActionPreference = $false
}

function Invoke-Checked {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [string[]]$Arguments = @()
    )

    & $FilePath @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed with exit code ${LASTEXITCODE}: $FilePath $($Arguments -join ' ')"
    }
}

function Resolve-Tool {
    param([Parameter(Mandatory = $true)][string]$Name)

    $command = Get-Command $Name -ErrorAction SilentlyContinue
    if ($null -eq $command) {
        throw "Required tool '$Name' was not found on PATH."
    }
    return $command.Source
}

function Format-InvariantNumber {
    param(
        [double]$Value,
        [string]$Format = 'F6'
    )

    return $Value.ToString($Format, [Globalization.CultureInfo]::InvariantCulture)
}

function ConvertTo-DeduplicatedCobertura {
    param(
        [Parameter(Mandatory = $true)][string]$InputPath,
        [Parameter(Mandatory = $true)][string]$OutputPath,
        [Parameter(Mandatory = $true)][string]$RepoRoot
    )

    [xml]$inputDocument = Get-Content -LiteralPath $InputPath -Raw
    $inputClasses = @($inputDocument.coverage.packages.package.classes.class)

    $fileLines = @{}
    $methodLines = @{}
    $methodMeta = @{}

    $repoPrefix = ($RepoRoot -replace '[\\/]+$', '') + [IO.Path]::DirectorySeparatorChar
    $normalizedPrefix = $repoPrefix -replace '/', '\'

    foreach ($inputClass in $inputClasses) {
        $file = [string]$inputClass.filename
        if (-not $file) {
            continue
        }
        $file = $file -replace '/', '\'
        if (-not $file.StartsWith($normalizedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            continue
        }
        if ($file -match '\\ThirdParty\\') {
            continue
        }

        if (-not $fileLines.ContainsKey($file)) {
            $fileLines[$file] = @{}
        }
        foreach ($line in @($inputClass.lines.line)) {
            if ($null -eq $line) {
                continue
            }
            $number = [int]$line.number
            $hits = [int]$line.hits
            $current = $fileLines[$file][$number]
            if ($null -eq $current -or $hits -gt $current.Hits) {
                $fileLines[$file][$number] = [pscustomobject]@{
                    Hits = $hits
                    Branch = ([string]$line.branch -eq 'true')
                }
            }
        }

        # MSVC emits the same class once per test executable. Method coverage is
        # computed from the union of those entries so it matches the line data.
        foreach ($method in @($inputClass.methods.method)) {
            if ($null -eq $method) {
                continue
            }
            $key = "$file|$($method.name)|$($method.signature)"
            if (-not $methodLines.ContainsKey($key)) {
                $methodLines[$key] = @{}
            }
            $methodMeta[$key] = [pscustomobject]@{
                File = $file
                Name = [string]$method.name
                Signature = [string]$method.signature
            }
            foreach ($line in @($method.lines.line)) {
                if ($null -eq $line) {
                    continue
                }
                $number = [int]$line.number
                $hits = [int]$line.hits
                $currentHits = $methodLines[$key][$number]
                if ($null -eq $currentHits -or $hits -gt $currentHits) {
                    $methodLines[$key][$number] = $hits
                }
            }
        }
    }

    $totalMethods = 0
    $coveredMethods = 0
    $fullyCoveredMethods = 0
    foreach ($lines in $methodLines.Values) {
        if ($lines.Count -eq 0) {
            continue
        }
        $totalMethods++
        $covered = @($lines.Values | Where-Object { $_ -gt 0 }).Count
        if ($covered -gt 0) {
            $coveredMethods++
        }
        if ($covered -eq $lines.Count) {
            $fullyCoveredMethods++
        }
    }

    $totalLines = 0
    $coveredLines = 0
    foreach ($lines in $fileLines.Values) {
        $totalLines += $lines.Count
        $coveredLines += @($lines.Values | Where-Object { $_.Hits -gt 0 }).Count
    }
    $lineRate = if ($totalLines -gt 0) { $coveredLines / $totalLines } else { 0.0 }

    $outputDocument = New-Object System.Xml.XmlDocument
    $outputDocument.AppendChild($outputDocument.CreateXmlDeclaration('1.0', 'utf-8', $null)) | Out-Null

    $coverageElement = $outputDocument.CreateElement('coverage')
    $coverageElement.SetAttribute('line-rate', (Format-InvariantNumber $lineRate))
    $coverageElement.SetAttribute('branch-rate', '0')
    $coverageElement.SetAttribute('complexity', '0')
    $coverageElement.SetAttribute('version', '1.9')
    $coverageElement.SetAttribute('timestamp', [DateTimeOffset]::UtcNow.ToUnixTimeSeconds().ToString(
        [Globalization.CultureInfo]::InvariantCulture))
    $coverageElement.SetAttribute('lines-covered', [string]$coveredLines)
    $coverageElement.SetAttribute('lines-valid', [string]$totalLines)
    $outputDocument.AppendChild($coverageElement) | Out-Null

    $packagesElement = $outputDocument.CreateElement('packages')
    $coverageElement.AppendChild($packagesElement) | Out-Null

    $packageElement = $outputDocument.CreateElement('package')
    $packageElement.SetAttribute('name', 'KerberosRenderer')
    $packageElement.SetAttribute('line-rate', (Format-InvariantNumber $lineRate))
    $packageElement.SetAttribute('branch-rate', '0')
    $packageElement.SetAttribute('complexity', '0')
    $packagesElement.AppendChild($packageElement) | Out-Null

    $classesElement = $outputDocument.CreateElement('classes')
    $packageElement.AppendChild($classesElement) | Out-Null

    $repoPrefix = ($RepoRoot -replace '[\\/]+$', '') + [IO.Path]::DirectorySeparatorChar
    foreach ($file in ($fileLines.Keys | Sort-Object)) {
        $fileLineMap = $fileLines[$file]
        $fileTotal = $fileLineMap.Count
        $fileCovered = @($fileLineMap.Values | Where-Object { $_.Hits -gt 0 }).Count
        $fileRate = if ($fileTotal -gt 0) { $fileCovered / $fileTotal } else { 0.0 }

        $displayName = $file
        if ($displayName.StartsWith($normalizedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            $displayName = $displayName.Substring($normalizedPrefix.Length)
        }
        # Keep backslashes here. ReportGenerator treats '/' in a class name as a
        # namespace separator, which collapses files into directory groups.

        $classElement = $outputDocument.CreateElement('class')
        $classElement.SetAttribute('name', $displayName)
        $classElement.SetAttribute('filename', $file)
        $classElement.SetAttribute('line-rate', (Format-InvariantNumber $fileRate))
        $classElement.SetAttribute('branch-rate', '0')
        $classElement.SetAttribute('complexity', '0')
        $classesElement.AppendChild($classElement) | Out-Null

        $methodsElement = $outputDocument.CreateElement('methods')
        $classElement.AppendChild($methodsElement) | Out-Null
        foreach ($methodKey in ($methodMeta.Keys | Where-Object { $methodMeta[$_].File -eq $file } | Sort-Object)) {
            $methodInfo = $methodMeta[$methodKey]
            $methodLineMap = $methodLines[$methodKey]
            $methodTotal = $methodLineMap.Count
            if ($methodTotal -eq 0) {
                continue
            }

            $methodCovered = @($methodLineMap.Values | Where-Object { $_ -gt 0 }).Count
            $methodElement = $outputDocument.CreateElement('method')
            $methodElement.SetAttribute('name', $methodInfo.Name)
            $methodElement.SetAttribute('signature', $methodInfo.Signature)
            $methodElement.SetAttribute('line-rate', (Format-InvariantNumber ($methodCovered / $methodTotal)))
            $methodElement.SetAttribute('branch-rate', '0')
            $methodElement.SetAttribute('complexity', '0')
            $methodsElement.AppendChild($methodElement) | Out-Null

            $methodLinesElement = $outputDocument.CreateElement('lines')
            $methodElement.AppendChild($methodLinesElement) | Out-Null
            foreach ($number in ($methodLineMap.Keys | Sort-Object)) {
                $lineElement = $outputDocument.CreateElement('line')
                $lineElement.SetAttribute('number', [string]$number)
                $lineElement.SetAttribute('hits', [string]$methodLineMap[$number])
                $lineElement.SetAttribute('branch', 'false')
                $methodLinesElement.AppendChild($lineElement) | Out-Null
            }
        }

        $linesElement = $outputDocument.CreateElement('lines')
        $classElement.AppendChild($linesElement) | Out-Null
        foreach ($number in ($fileLineMap.Keys | Sort-Object)) {
            $lineInfo = $fileLineMap[$number]
            $lineElement = $outputDocument.CreateElement('line')
            $lineElement.SetAttribute('number', [string]$number)
            $lineElement.SetAttribute('hits', [string]$lineInfo.Hits)
            $lineElement.SetAttribute('branch', $(if ($lineInfo.Branch) { 'true' } else { 'false' }))
            $linesElement.AppendChild($lineElement) | Out-Null
        }
    }

    $outputDocument.Save($OutputPath)

    return [pscustomobject]@{
        LinesCovered = $coveredLines
        LinesValid = $totalLines
        LineRate = $lineRate
        TotalMethods = $totalMethods
        CoveredMethods = $coveredMethods
        FullyCoveredMethods = $fullyCoveredMethods
        ReportPath = $OutputPath
    }
}

function Find-ReportGenerator {
    $command = Get-Command 'reportgenerator' -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $globalTool = Join-Path $env:USERPROFILE '.dotnet\tools\reportgenerator.exe'
    if (Test-Path -LiteralPath $globalTool) {
        return (Resolve-Path -LiteralPath $globalTool).Path
    }

    return $null
}

function Invoke-ReportGenerator {
    param(
        [Parameter(Mandatory = $true)][string]$ReportPath,
        [Parameter(Mandatory = $true)][string]$TargetDirectory
    )

    $reportGenerator = Find-ReportGenerator
    if (-not $reportGenerator) {
        Write-Warning "reportgenerator was not found, skipping the HTML report. " +
            "Install it with: dotnet tool install --global dotnet-reportgenerator-globaltool"
        return
    }

    if (Test-Path -LiteralPath $TargetDirectory) {
        Remove-Item -LiteralPath $TargetDirectory -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $TargetDirectory | Out-Null

    $arguments = @(
        "-reports:$ReportPath",
        "-targetdir:$TargetDirectory",
        '-reporttypes:Html_Dark;TextSummary;Badges'
    )

    & $reportGenerator @arguments
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "ReportGenerator failed with exit code $LASTEXITCODE. The deduplicated Cobertura file is still available at $ReportPath."
        return
    }

    Write-Host "MSVC HTML report: $(Join-Path $TargetDirectory 'index.html')"
    Write-Host "MSVC text summary and badges: $TargetDirectory"
}

function Get-TestExecutables {
    param(
        [Parameter(Mandatory = $true)][string]$BuildDir,
        [Parameter(Mandatory = $true)][string[]]$TargetNames
    )

    $executables = @()
    foreach ($targetName in $TargetNames) {
        $exe = Get-ChildItem -LiteralPath $BuildDir -Recurse -File -Filter "$targetName.exe" `
            -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($exe) {
            $executables += $exe.FullName
        }
    }
    return $executables
}

function Find-CodeCoverageConsole {
    param([string]$ExplicitPath)

    if ($ExplicitPath) {
        if (-not (Test-Path -LiteralPath $ExplicitPath)) {
            throw "Microsoft.CodeCoverage.Console.exe was not found at '$ExplicitPath'."
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $searchRoots = @()
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        # -prerelease is required for Visual Studio Insiders installations.
        $searchRoots += @(& $vswhere -all -prerelease -products * -property installationPath)
    }
    $vsRoot = Join-Path $env:ProgramFiles 'Microsoft Visual Studio'
    if (Test-Path -LiteralPath $vsRoot) {
        $searchRoots += @(Get-ChildItem -LiteralPath $vsRoot -Directory -ErrorAction SilentlyContinue |
            ForEach-Object FullName)
    }
    $searchRoots = @($searchRoots | Select-Object -Unique)

    $relativePath = 'Common7\IDE\Extensions\Microsoft\CodeCoverage.Console\Microsoft.CodeCoverage.Console.exe'
    foreach ($root in $searchRoots) {
        $candidate = Join-Path $root $relativePath
        if (Test-Path -LiteralPath $candidate) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    foreach ($root in $searchRoots) {
        $candidate = Get-ChildItem -LiteralPath $root -Recurse -Filter 'Microsoft.CodeCoverage.Console.exe' `
            -File -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($candidate) {
            return $candidate.FullName
        }
    }

    throw "Microsoft.CodeCoverage.Console.exe was not found in any Visual Studio installation. " +
        "Install the Code Coverage component or pass -CodeCoverageConsole <path>."
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

if (-not $OutputDir) {
    $OutputDir = Join-Path $repoRoot 'out\coverage'
}
if (-not [System.IO.Path]::IsPathRooted($OutputDir)) {
    $OutputDir = Join-Path $repoRoot $OutputDir
}
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

if (-not $Configuration) {
    if ($Toolchain -eq 'msvc') {
        $Configuration = 'Debug'
    }
    else {
        $Configuration = 'RelWithDebInfo'
    }
}

if ($Toolchain -eq 'msvc') {
    $buildDir = Join-Path $repoRoot 'out\build\vs2026'
    $ctest = Resolve-Tool 'ctest'
    $coverageConsole = Find-CodeCoverageConsole $CodeCoverageConsole
    $settingsPath = Join-Path $PSScriptRoot 'Coverage.runsettings'
    if (-not (Test-Path -LiteralPath $settingsPath)) {
        throw "Coverage settings file not found: $settingsPath"
    }

    if (-not $SkipBuild) {
        Push-Location $repoRoot
        try {
            if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'CMakeCache.txt'))) {
                Invoke-Checked 'cmake' @('--preset', 'vs2026')
            }

            $buildArgs = @('--build', $buildDir, '--config', $Configuration, '--target') + $Target
            Invoke-Checked 'cmake' $buildArgs
        }
        finally {
            Pop-Location
        }
    }
    elseif (-not (Test-Path -LiteralPath $buildDir)) {
        throw "Build directory not found: $buildDir (omit -SkipBuild to configure and build)."
    }

    $testExes = @(Get-TestExecutables -BuildDir $buildDir -TargetNames $Target)
    if ($testExes.Count -eq 0) {
        throw "No test executables were found under '$buildDir'."
    }

    # Only instrument the test executables. Without this the collector also
    # instruments loaded third-party and system modules, which bloats the report.
    $includeArgs = @()
    foreach ($exe in $testExes) {
        $includeArgs += @('-if', $exe)
    }

    $report = Join-Path $OutputDir 'msvc.cobertura.xml'
    Remove-Item -LiteralPath $report -Force -ErrorAction SilentlyContinue

    $ctestArgs = @('--test-dir', $buildDir, '-C', $Configuration, '--output-on-failure')
    if ($TestFilter) {
        $ctestArgs += @('-R', $TestFilter)
    }

    $collectArgs = @('collect', '-s', $settingsPath) + $includeArgs +
        @('-o', $report, '-f', 'cobertura', '--', $ctest) + $ctestArgs
    & $coverageConsole @collectArgs
    $testExitCode = $LASTEXITCODE

    if ($testExitCode -ne 0) {
        Write-Warning "Tests reported failures (exit code $testExitCode). The coverage report was still written."
    }
    if (-not (Test-Path -LiteralPath $report)) {
        throw "Code coverage did not produce a report at '$report'."
    }

    $deduplicatedReport = Join-Path $OutputDir 'msvc.deduplicated.cobertura.xml'
    Write-Host 'Deduplicating MSVC Cobertura report...'
    $summary = ConvertTo-DeduplicatedCobertura -InputPath $report -OutputPath $deduplicatedReport -RepoRoot $repoRoot

    Write-Host ''
    Write-Host ("MSVC deduplicated line coverage: {0:N0} / {1:N0} ({2:F2}%)" -f $summary.LinesCovered, $summary.LinesValid, (100.0 * $summary.LineRate))
    if ($summary.TotalMethods -gt 0) {
        $coveredPercent = 100.0 * $summary.CoveredMethods / $summary.TotalMethods
        $fullyCoveredPercent = 100.0 * $summary.FullyCoveredMethods / $summary.TotalMethods
        Write-Host ("MSVC method coverage: {0:N0} / {1:N0} ({2:F2}%), fully covered {3:N0} ({4:F2}%)" -f $summary.CoveredMethods, $summary.TotalMethods, $coveredPercent, $summary.FullyCoveredMethods, $fullyCoveredPercent)
    }

    # ReportGenerator is optional. It is used only if found, and a failure to
    # run it does not invalidate the coverage data.
    Invoke-ReportGenerator -ReportPath $deduplicatedReport -TargetDirectory (Join-Path $OutputDir 'msvc-html')

    Write-Host ''
    Write-Host "MSVC raw report: $report"
    Write-Host "MSVC deduplicated report: $deduplicatedReport"
    exit $testExitCode
}

$buildDir = Join-Path $repoRoot 'out\build\clang-coverage'
$ctest = Resolve-Tool 'ctest'
$llvmProfdata = Resolve-Tool 'llvm-profdata'
$llvmCov = Resolve-Tool 'llvm-cov'

$cxxFlags = '-fprofile-instr-generate -fcoverage-mapping'
$linkFlags = '-fprofile-instr-generate'

if (-not $SkipBuild) {
    Push-Location $repoRoot
    try {
        $configureArgs = @(
            '--preset', 'ninja-clang-relwithdebinfo',
            '-B', $buildDir,
            "-DCMAKE_CXX_FLAGS=$cxxFlags",
            "-DCMAKE_EXE_LINKER_FLAGS=$linkFlags",
            "-DCMAKE_SHARED_LINKER_FLAGS=$linkFlags"
        )
        Invoke-Checked 'cmake' $configureArgs

        $buildArgs = @('--build', $buildDir, '--target') + $Target
        Invoke-Checked 'cmake' $buildArgs
    }
    finally {
        Pop-Location
    }
}
elseif (-not (Test-Path -LiteralPath $buildDir)) {
    throw "Build directory not found: $buildDir (omit -SkipBuild to configure and build)."
}

# Remove profiles from earlier runs so this report reflects only the current run.
Remove-Item -Path (Join-Path $OutputDir '*.profraw') -Force -ErrorAction SilentlyContinue

# %m enables LLVM's online profile merging: all processes for the same binary
# share one lock-protected file. Do not add %p here. Windows reuses process IDs,
# and a reused PID makes processes append to the existing file instead of
# merging, which corrupts the raw profile and grows it by megabytes per run.
$env:LLVM_PROFILE_FILE = Join-Path $OutputDir 'coverage-%m.profraw'

$ctestArgs = @('--test-dir', $buildDir, '--output-on-failure')
if ($TestFilter) {
    $ctestArgs += @('-R', $TestFilter)
}

& $ctest @ctestArgs
$testExitCode = $LASTEXITCODE

if ($testExitCode -ne 0) {
    Write-Warning "Tests reported failures (exit code $testExitCode), coverage will still be generated from the completed run."
}

$profiles = @(Get-ChildItem -LiteralPath $OutputDir -Filter '*.profraw' -File)
if ($profiles.Count -eq 0) {
    throw "No .profraw files were produced. Check that the coverage build uses clang-cl and that ctest ran."
}

$profileData = Join-Path $OutputDir 'merged.profdata'
$profilePaths = @($profiles | ForEach-Object FullName)
$mergeArgs = @('merge', '-sparse') + $profilePaths + @('-o', $profileData)
Invoke-Checked $llvmProfdata $mergeArgs

$testExes = @(Get-TestExecutables -BuildDir $buildDir -TargetNames $Target)
if ($testExes.Count -eq 0) {
    throw "No instrumented test executables were found under '$buildDir'."
}

$objectArgs = @($testExes | ForEach-Object { "--object=$_" })
$ignorePaths = '-ignore-filename-regex=ThirdParty|VulkanSDK'

$reportArgs = @('report') + $objectArgs + @("-instr-profile=$profileData", $ignorePaths)
Invoke-Checked $llvmCov $reportArgs

$htmlDir = Join-Path $OutputDir 'html'
if (Test-Path -LiteralPath $htmlDir) {
    Remove-Item -LiteralPath $htmlDir -Recurse -Force
}
$showArgs = @('show') + $objectArgs + @(
    "-instr-profile=$profileData",
    '-format=html',
    "-output-dir=$htmlDir",
    $ignorePaths
)
Invoke-Checked $llvmCov $showArgs

if (-not $KeepProfiles) {
    Remove-Item -Path (Join-Path $OutputDir '*.profraw') -Force -ErrorAction SilentlyContinue
}

Write-Host ''
Write-Host "clang coverage data: $profileData"
Write-Host "clang coverage HTML: $(Join-Path $htmlDir 'index.html')"
exit $testExitCode
