<#
.SYNOPSIS
The QInternals build gate.
.DESCRIPTION
Runs these steps in order, each timed; the gate stops at the first failure, prints
"FAIL <step> (<detail>) after <n> s: <reason>" and exits 1.

  format      clang-format 22.1.8 check over src, apps, test and fuzz; no nested .clang-format
              or .clang-tidy (check-tool-config.ps1); no file there with an extension outside
              cmake\cpp_extensions.txt and cmake\other_extensions.txt (check-source-extensions.ps1)
  symbol-dlls fetch-symbol-dlls.ps1: the pinned DLLs in build\symbol-dlls, checked against
              their hashes; downloads them when they are not there
  clang-tidy  configure x64 Debug and ARM64 Debug; clang-tidy 22.1.8 over each compile database,
              for its target triple
  build       x64 Debug, x64 Release and ARM64 Release; ARM64 machine check
  test        x64 Debug and Release tests and qi.exe output, except the admin, gui and online
              lanes; on an ARM64 host, the ARM64 Release tests and qi.exe output instead. Prints
              the probe table of the Release build (ctest prints no output of a passing test)
  admin       the admin lane (ctest label admin), x64 Debug and Release; needs an elevated shell
  gui         the GUI lane (ctest label gui), x64 Debug and Release: windows on this session's
              interactive desktop, ModalStackingCheck, theme switches with a modal open, GDI and
              USER counts, no UI task over 100 ms, the UI Automation names. The gate runs it in
              its elevated shell; the standard-user pass is ctest --preset x64-release-gui from a
              non-elevated prompt. It turns the display on and holds it on through the lane:
              display-common.ps1. First it waits, up to 5 minutes, until Defender (MsMpEng) uses
              under 1.5 s of CPU in each of two consecutive 5 s samples, and logs each sample.
              With QI_TRACE_DIR set, a WPR trace in QI_TRACE_DIR\gui records the lane with
              Win32k GDI handle events, and the tests write each stall to a file (QI_GUI_STALLS)
              instead of failing on it, and each GDI count that moved. A failing GUI test fails
              the gate after both presets and gui-stalls have run
  gui-stalls  with that trace, gui-trace.ps1 Check: no stall over 100 ms once its left-out first
              show time and the UI thread's GPU waits are subtracted; for each GDI count that
              moved, the objects whose ownership by the process changed between the guard and
              the reading, and the trace's dropped-event count. A pass with no drift, and no
              stall passing only through waits counted by their readier, deletes the trace
  mvc         check-mvc.ps1: imports of qi.exe and every core test executable, all three builds
  semgrep     the rules' tests, then the scan (Semgrep 1.188.0 under build\tools)
  planted     check-planted.ps1: every planted violation fails its check
  asan        x64 ASan build and tests
  fuzz        x64 fuzz build; each fuzz target runs for -FuzzSeconds from its committed seeds and
              those the tests generated in every build directory. Prints each target's seed count
              and fails when a generated seed is not in the target's corpus. As the CI part fuzz,
              which has no test build, it first builds qi_capture_test (x64 Debug) and runs the
              tests that generate the seeds
  binskim     BinSkim on qi.exe and qinternals.exe, x64 and ARM64 Release: no error or warning

Every preset builds from an empty build\<preset> directory. Compiling steps run in the Visual
Studio developer environment captured from vcvarsall.bat: with the Spectre-mitigated libraries
for the product builds and planted, without them for asan and fuzz, whose sanitizer runtimes
the Spectre library directory lacks.

A unit is a step, or a step and one build (build:x64-release, test:arm64-release). $units lists
them all and $parts groups them into the CI parts -Part selects. Every run first checks the
table: each unit in exactly one part, except symbol-dlls, which every part runs, and the GUI
lane's two, which no part runs. A step with no unit in the table fails.

On an ARM64 host, clang-tidy, admin, gui, gui-stalls, asan and fuzz print "x64 host only" and do
not run: they run x64 test executables, which an ARM64 host runs emulated, and clang-tidy names its
target triple, so an x64 host gives the same result. The gate there tests the ARM64 build natively.
.PARAMETER ClangFormat
clang-format 22.1.8. Default: clang-format on PATH in the developer environment.
.PARAMETER ClangTidy
clang-tidy 22.1.8. Default: clang-tidy on PATH in the developer environment.
.PARAMETER Python
x64 Python 3.12 or later for Semgrep and gui-stalls. Default: python on PATH.
.PARAMETER FuzzSeconds
Seconds each fuzz target runs. Default, and least: 60.
.PARAMETER Skip
Steps to leave out, for local iteration only. The gate then ends with INCOMPLETE instead of PASS.
When every other step but gui is skipped and build\x64-debug and build\x64-release each hold
qi_ui_gui_test.exe, build brings those two up to date without configuring them, prints each GUI
test executable's write time and SHA-256, and the GUI lane runs on them.
.PARAMETER Ci
CI run: every step but the GUI lane, whose stall and count checks need a machine of their own and
its interactive desktop. Refuses -Skip.
.PARAMETER Part
With -Ci: run only the units of one part of $parts, for a CI job of its own. arm64-test runs on
an ARM64 host on the arm64-release part's build, with its symbol DLLs beside the programs, and
configures nothing. The part fails when one of its units did not run on this host.
#>
[CmdletBinding()]
param(
    [string] $ClangFormat = 'clang-format',
    [string] $ClangTidy = 'clang-tidy',
    [string] $Python = 'python',
    [ValidateRange(60, 86400)] [int] $FuzzSeconds = 60,
    [string[]] $Skip = @(),
    [switch] $Ci,
    [string] $Part = '')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')
. (Join-Path $PSScriptRoot 'display-common.ps1')
. (Join-Path $PSScriptRoot 'vs-common.ps1')
. (Join-Path $PSScriptRoot 'fuzz-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$tools = Join-Path $repo 'build\tools'
$skippable = 'format', 'clang-tidy', 'test', 'admin', 'gui', 'mvc', 'semgrep', 'planted', 'asan',
    'fuzz', 'binskim'
$script:Step = 'setup'
$script:Detail = ''
$script:StepWatch = [System.Diagnostics.Stopwatch]::StartNew()
$script:Timings = @()
$script:Skipped = @()
$script:OnX64Host = @()
$armHost = $false
$x64HostSteps = @('clang-tidy', 'admin', 'gui', 'gui-stalls', 'asan', 'fuzz')
$script:SemgrepExe = $null
$script:ClangFormatPath = $null

$units = 'format', 'symbol-dlls', 'clang-tidy:x64-debug', 'clang-tidy:arm64-debug',
    'build:x64-debug', 'build:x64-release', 'build:arm64-release', 'test:x64-debug',
    'test:x64-release', 'test:arm64-release', 'admin:x64-debug', 'admin:x64-release', 'gui',
    'gui-stalls', 'mvc:x64-debug', 'mvc:x64-release', 'mvc:arm64-release', 'semgrep', 'planted',
    'asan', 'fuzz', 'binskim:x64-release', 'binskim:arm64-release'
$sharedUnits = @('symbol-dlls')
$localUnits = @('gui', 'gui-stalls')
$parts = [ordered]@{
    'static'        = @('format', 'clang-tidy:x64-debug', 'clang-tidy:arm64-debug')
    'x64-debug'     = @('build:x64-debug', 'test:x64-debug', 'admin:x64-debug', 'mvc:x64-debug')
    'x64-release'   = @('build:x64-release', 'test:x64-release', 'admin:x64-release',
        'mvc:x64-release', 'binskim:x64-release')
    'arm64-release' = @('build:arm64-release', 'mvc:arm64-release', 'binskim:arm64-release')
    'arm64-test'    = @('test:arm64-release')
    'semgrep'       = @('semgrep', 'planted')
    'asan'          = @('asan')
    'fuzz'          = @('fuzz')
}
$script:UnitsRun = @()

# Each unit but the shared and local ones in exactly one part; each part's units in $units.
$tableErrors = @()
foreach ($unit in $units) {
    $in = @($parts.Keys | Where-Object { $parts[$_] -contains $unit })
    $expected = if ($sharedUnits -contains $unit -or $localUnits -contains $unit) { 0 } else { 1 }
    if ($in.Count -ne $expected) {
        $tableErrors += "$unit is in $($in.Count) parts ($($in -join ', ')), expected $expected"
    }
}
foreach ($name in $parts.Keys) {
    foreach ($unit in $parts[$name]) {
        if ($units -notcontains $unit) { $tableErrors += "part $name lists $unit, not in `$units" }
    }
}
if ($tableErrors.Count -gt 0) {
    $tableErrors | ForEach-Object { Write-Host "FAIL setup: $_" }
    exit 1
}
if ($Part) {
    if (-not $Ci) { Write-Host 'FAIL setup: -Part is for CI and needs -Ci'; exit 1 }
    if (-not $parts.Contains($Part)) {
        Write-Host "FAIL setup: -Part $Part; parts: $($parts.Keys -join ', ')"
        exit 1
    }
}

# powershell -File passes 'asan,fuzz' as one string: split comma lists.
$Skip = @($Skip | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if ($Skip.Count -gt 0) {
    if ($Ci) { Write-Host 'FAIL setup: -Skip is for local iteration; a CI run takes every step but gui'; exit 1 }
    foreach ($name in $Skip) {
        if ($skippable -notcontains $name) {
            Write-Host "FAIL setup: -Skip $name; skippable steps: $($skippable -join ', ')"
            exit 1
        }
    }
}
if ($Ci) { $Skip = @('gui') }

# True when the unit runs in this gate (every unit, or the selected part's), recording it as run.
function Enter-Unit([string] $Unit) {
    if ($units -notcontains $Unit) { throw "unit $Unit is not in the gate's unit table" }
    if ($Part -and $parts[$Part] -notcontains $Unit -and $sharedUnits -notcontains $Unit) {
        return $false
    }
    $script:UnitsRun += $Unit
    $true
}

# Runs one named step and records its time; a skipped step is listed instead.
function Invoke-Step([string] $Name, [scriptblock] $Body) {
    $stepUnits = @($units | Where-Object { $_ -eq $Name -or $_ -like "${Name}:*" })
    if ($stepUnits.Count -eq 0) { throw "step $Name has no unit in the gate's unit table" }
    if ($Skip -contains $Name) {
        Write-Host "== $Name (skipped)"
        $script:Skipped += $Name
        return
    }
    if ($Part -and -not @($stepUnits | Where-Object {
                $parts[$Part] -contains $_ -or $sharedUnits -contains $_ })) {
        Write-Host "== $Name (not in part $Part)"
        return
    }
    if ($armHost -and $x64HostSteps -contains $Name) {
        Write-Host "== $Name (x64 host only)"
        $script:OnX64Host += $Name
        return
    }
    $script:Step = $Name
    $script:Detail = ''
    Write-Host "== $Name"
    $script:StepWatch = [System.Diagnostics.Stopwatch]::StartNew()
    if ($stepUnits -contains $Name) { Enter-Unit $Name | Out-Null }
    & $Body
    $script:Timings += [pscustomobject]@{
        Step = $Name; Seconds = [Math]::Round($script:StepWatch.Elapsed.TotalSeconds, 1)
    }
}

# Names the part of the current step that is running, for the failure line.
function Set-Detail([string] $Text) {
    $script:Detail = $Text
    Write-Host "-- $Text"
}

# The checked clang-format path, resolved on first use: the arm64-test part runs no step that
# needs it.
function Get-ClangFormatPath {
    if (-not $script:ClangFormatPath) {
        $script:ClangFormatPath = Resolve-QiClangFormat $ClangFormat
    }
    $script:ClangFormatPath
}

# Configures a preset from an empty binary directory.
function Invoke-Configure([string] $Preset) {
    Set-Detail "configure $Preset"
    $binary = Join-Path $repo "build\$Preset"
    if (Test-Path $binary) { Remove-Item -LiteralPath $binary -Recurse -Force }
    Invoke-QiNative cmake @('--preset', $Preset, "-DQI_CLANG_FORMAT=$(Get-ClangFormatPath)") |
        Out-Host
    Assert-QiExitCode "cmake --preset $Preset"
}

function Invoke-PresetBuild([string] $Preset) {
    Set-Detail "build $Preset"
    Invoke-QiNative cmake @('--build', '--preset', $Preset) | Out-Host
    Assert-QiExitCode "cmake --build --preset $Preset"
}

function Invoke-Tests([string] $Preset) {
    Set-Detail "test $Preset"
    Invoke-QiNative ctest @('--preset', $Preset, '--output-on-failure', '--no-tests=error') |
        Out-Host
    Assert-QiExitCode "ctest --preset $Preset"
}

# Runs a script in this directory as a child process, echoes its output and fails on a nonzero
# exit. Returns the output's last line.
function Invoke-Check([string] $Script, [string[]] $Arguments) {
    $lines = @(Invoke-QiScript $Script $Arguments)
    $code = $LASTEXITCODE
    $lines | Out-Host
    if ($code -ne 0) { throw "$Script exited $code" }
    if ($lines.Count -gt 0) { $lines[-1] } else { '' }
}

# qi --version prints the About title and facts and exits 0; an unknown argument prints nothing
# to stdout, the refusal and the usage line to stderr, and exits 2.
# Prints the native-access probe report of one build: ProbesBuildTest run directly.
function Show-ProbeTable([string] $Preset) {
    Set-Detail "probe table $Preset"
    $test = Join-Path $repo "build\$Preset\bin\qi_native_native_access_test.exe"
    Invoke-QiNative $test @('--gtest_filter=ProbesBuildTest.*') | Out-Host
    Assert-QiExitCode 'probe table'
}

function Test-QiOutput([string] $Preset, [string] $Version, [string] $Arch) {
    Set-Detail "qi output $Preset"
    $qi = Join-Path $repo "build\$Preset\bin\qi.exe"
    $out = @(Invoke-QiNative $qi @('--version'))
    Assert-QiExitCode 'qi --version'
    $machine = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }
    $v = [regex]::Escape($Version)
    $patterns = @("^QInternals $v$", "^Version: $v$",
        '^Windows: .+, build \d+(\.\d+)?, (x64|ARM64)$',
        ("^Process: $machine( on ARM64)?, (elevated|not elevated), " +
            'SeDebugPrivilege (enabled|not enabled|not held)$'),
        '^Settings: .+ \(portable (on|off)\)$',
        '^Symbols: dbghelp\.dll [0-9.]+, msdia140\.dll [0-9.]+ in .+$')
    if ($out.Count -ne $patterns.Count) {
        throw "qi --version printed $($out.Count) lines, expected $($patterns.Count): $($out -join ' | ')"
    }
    for ($i = 0; $i -lt $patterns.Count; $i++) {
        if ($out[$i] -notmatch $patterns[$i]) {
            throw "qi --version line '$($out[$i])' does not match $($patterns[$i])"
        }
    }

    $stdout = [System.IO.Path]::GetTempFileName()
    $stderr = [System.IO.Path]::GetTempFileName()
    try {
        $process = Start-Process -FilePath $qi -ArgumentList '--unknown' -NoNewWindow -Wait `
            -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
        if ($process.ExitCode -ne 2) {
            throw "qi --unknown exited $($process.ExitCode), expected 2"
        }
        if ((Get-Item -LiteralPath $stdout).Length -ne 0) {
            throw "qi --unknown printed '$(Get-Content -Raw $stdout)' to stdout, expected nothing"
        }
        $usage = (Get-Content -Raw $stderr)
        if (-not $usage -or $usage -notmatch '(?m)^qi: unknown argument --unknown\r?\nusage: qi ') {
            throw "qi --unknown printed '$usage' to stderr, expected the refusal and the usage line"
        }
    } finally {
        Remove-Item $stdout, $stderr -ErrorAction SilentlyContinue
    }
}

# The PE header machine field of an executable.
function Get-PeMachine([string] $Path) {
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $peOffset = [BitConverter]::ToInt32($bytes, 0x3C)
    if ([BitConverter]::ToUInt32($bytes, $peOffset) -ne 0x00004550) {
        throw "$Path is not a PE file"
    }
    [BitConverter]::ToUInt16($bytes, $peOffset + 4)
}

function Test-Arm64Machine([string] $Preset) {
    Set-Detail "machine $Preset"
    $exes = @(Get-ChildItem -Path (Join-Path $repo "build\$Preset\bin") -Filter *.exe -File)
    if ($exes.Count -eq 0) { throw "no executables in build\$Preset\bin" }
    foreach ($exe in $exes) {
        $machine = Get-PeMachine $exe.FullName
        if ($machine -ne 0xAA64) {
            throw ('{0} has machine 0x{1:X4}, expected 0xAA64' -f $exe.Name, $machine)
        }
    }
    Write-Host "$($exes.Count) executables are ARM64"
}

# MsMpEng's total CPU time in seconds; null when it is not running or cannot be read.
function Get-DefenderCpuSeconds {
    try {
        $process = @(Get-Process -Name MsMpEng -ErrorAction Stop)[0]
        $process.TotalProcessorTime.TotalSeconds
    } catch {
        $null
    }
}

# Waits until Defender is quiet: MsMpEng under 1.5 s of CPU in each of two consecutive 5 s
# samples, so a lull between scans does not end the wait. After a full build it scans the new
# binaries at about 0.8 s of CPU per second and the GUI lane's UI tasks stall; quiet, it uses under
# 0.2. Gives up after 5 minutes and runs the step anyway, saying so.
function Wait-QuietDefender {
    $sampleSeconds = 5
    $quietCpu = 1.5
    $quietSamples = 2
    $boundSeconds = 300
    Set-Detail 'wait for MsMpEng'
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $sample = 0
    $quiet = 0
    $cpu = 'none'
    while ($watch.Elapsed.TotalSeconds -lt $boundSeconds) {
        $before = Get-DefenderCpuSeconds
        Start-Sleep -Seconds $sampleSeconds
        $after = Get-DefenderCpuSeconds
        if ($null -eq $before -or $null -eq $after) {
            Write-Host 'MsMpEng not running or not readable: no wait'
            return
        }
        $sample++
        $cpu = [Math]::Round($after - $before, 2)
        Write-Host ('MsMpEng sample {0}: {1} s CPU in {2} s' -f $sample, $cpu, $sampleSeconds)
        if ($cpu -lt $quietCpu) { $quiet++ } else { $quiet = 0 }
        if ($quiet -ge $quietSamples) {
            Write-Host ('MsMpEng quiet after {0} s' -f [Math]::Round($watch.Elapsed.TotalSeconds, 1))
            return
        }
    }
    Write-Host (('MsMpEng not quiet after {0} s (last sample {1} s CPU, {2} quiet in a row): ' +
            'running the GUI lane anyway') -f $boundSeconds, $cpu, $quiet)
}

# The pinned Semgrep, installed under build\tools on first use.
function Get-Semgrep {
    if (-not $script:SemgrepExe) {
        Set-Detail 'install Semgrep'
        $script:SemgrepExe = Invoke-Check 'install-semgrep.ps1' @('-ToolsDir', $tools, '-Python', $Python)
    }
    $script:SemgrepExe
}

# Builds qi_capture_test alone and runs its tests that generate fuzz seeds. Fails when a target they
# write seeds for has none.
function Write-FuzzSeeds([string] $Preset) {
    Invoke-Configure $Preset
    Set-Detail "fuzz seeds $Preset"
    Invoke-QiNative cmake @('--build', '--preset', $Preset, '--target', 'qi_capture_test') | Out-Host
    Assert-QiExitCode "cmake --build --preset $Preset --target qi_capture_test"
    $test = Join-Path $repo "build\$Preset\bin\qi_capture_test.exe"
    Invoke-QiNative $test @('--gtest_filter=FuzzCorpusTest.*:QicFuzzTest.*') | Out-Host
    Assert-QiExitCode 'the tests that generate fuzz seeds'
    foreach ($name in 'etw_payload', 'qic_load') {
        $folder = Join-Path $repo "build\$Preset\fuzz-seeds\$name"
        if (-not (Test-Path -LiteralPath $folder) -or
            @(Get-ChildItem -LiteralPath $folder -File -Force).Count -eq 0) {
            throw "no seeds generated in $folder"
        }
    }
}

# Runs every fuzz target in a fuzz build for $FuzzSeconds from its seed corpus (Copy-QiFuzzSeeds);
# a crash, leak or timeout fails the step and leaves the input under artifacts.
function Invoke-FuzzTargets([string] $Preset) {
    $binary = Join-Path $repo "build\$Preset"
    $targets = @(Get-ChildItem -Path (Join-Path $binary 'bin') -Filter 'qi_fuzz_*.exe' -File)
    if ($targets.Count -eq 0) { throw "no fuzz targets in build\$Preset\bin" }
    foreach ($target in $targets) {
        $name = $target.BaseName -replace '^qi_fuzz_', ''
        Set-Detail "fuzz $name"
        $corpus = Join-Path $binary "corpus\$name"
        $artifacts = Join-Path $binary "artifacts\$name"
        New-Item -ItemType Directory -Force -Path $corpus, $artifacts | Out-Null
        $seeds = Copy-QiFuzzSeeds $repo $name $corpus
        Assert-QiFuzzSeeds $repo $name $corpus
        Write-Host ('{0}: {1} committed and {2} generated seed files, {3} in the corpus' -f
            $name, $seeds.Committed, $seeds.Generated, $seeds.Corpus)
        # Forward slashes: PowerShell 5.1 quotes an argument that has a space, and a trailing
        # backslash would escape the closing quote.
        $prefix = ($artifacts -replace '\\', '/') + '/'
        Invoke-QiNative $target.FullName @("-max_total_time=$FuzzSeconds", '-print_final_stats=1',
            "-artifact_prefix=$prefix", $corpus) | Out-Host
        Assert-QiExitCode $target.Name
    }
}

Push-Location $repo
try {
    $versionMatch = Select-String -Path (Join-Path $repo 'CMakeLists.txt') `
        -Pattern 'project\(QInternals VERSION (\S+)'
    if (-not $versionMatch) { throw 'project version not found in CMakeLists.txt' }
    $version = @($versionMatch)[0].Matches[0].Groups[1].Value
    # Win32_Processor.Architecture 12 is ARM64; an emulated x64 shell reports the host's.
    $armHost = @(Get-CimInstance Win32_Processor)[0].Architecture -eq 12

    Set-Detail 'developer environments'
    $vs = Get-VsInstallPath
    $original = @{}
    Get-ChildItem env: | ForEach-Object { $original[$_.Name] = $_.Value }
    $envX64 = Get-DevEnvironment $vs 'x64'
    Set-ProcessEnvironment $original
    $envArm64 = Get-DevEnvironment $vs 'arm64'
    Set-ProcessEnvironment $original
    $envX64Standard = Get-DevEnvironment $vs 'x64' -Standard
    Set-ProcessEnvironment $envX64

    Invoke-Step 'format' {
        Invoke-Check 'check-tool-config.ps1' @('-Root', $repo) | Out-Null
        Invoke-Check 'check-source-extensions.ps1' @('-Root', $repo) | Out-Null
        $files = @(Get-QiCppSources $repo)
        if ($files.Count -gt 0 -and -not (Invoke-QiClangFormat (Get-ClangFormatPath) `
                    @('--dry-run', '--Werror', '--style=file') $files)) {
            throw 'unformatted sources; run scripts\format.ps1'
        }
    }

    # Every configure but the fuzz build's reads the cache this fills.
    Invoke-Step 'symbol-dlls' { Invoke-Check 'fetch-symbol-dlls.ps1' @() | Out-Null }

    # clang-tidy reads the x64 and ARM64 Debug compile databases, so it configures those presets.
    $script:DebugConfigured = $false
    Invoke-Step 'clang-tidy' {
        if (Enter-Unit 'clang-tidy:x64-debug') {
            Invoke-Configure 'x64-debug'
            $script:DebugConfigured = $true
            Set-Detail 'clang-tidy x64-debug'
            Invoke-Check 'clang-tidy.ps1' @('-BuildDir', (Join-Path $repo 'build\x64-debug'),
                '-Arch', 'x64', '-ClangTidy', $ClangTidy) | Out-Null
        }
        if (Enter-Unit 'clang-tidy:arm64-debug') {
            Set-ProcessEnvironment $envArm64
            Invoke-Configure 'arm64-debug'
            Set-Detail 'clang-tidy arm64-debug'
            Invoke-Check 'clang-tidy.ps1' @('-BuildDir', (Join-Path $repo 'build\arm64-debug'),
                '-Arch', 'arm64', '-ClangTidy', $ClangTidy) | Out-Null
            Set-ProcessEnvironment $envX64
        }
    }

    # Every skippable step but gui skipped, and both GUI test executables present: build brings
    # the existing x64 Debug and Release builds up to date without configuring them, and prints
    # each GUI test executable's write time and hash. ARM64 is not built and is listed as skipped.
    $guiOnly = $Skip -notcontains 'gui' -and
        @($skippable | Where-Object { $_ -ne 'gui' -and $Skip -notcontains $_ }).Count -eq 0
    $guiTests = @('x64-debug', 'x64-release' |
            ForEach-Object { Join-Path $repo "build\$_\bin\qi_ui_gui_test.exe" })
    $missing = @($guiTests | Where-Object { -not (Test-Path -LiteralPath $_) })
    if ($guiOnly -and $missing.Count -eq 0) {
        Invoke-Step 'build' {
            Write-Host 'the GUI lane alone: x64 Debug and Release brought up to date'
            foreach ($preset in 'x64-debug', 'x64-release') {
                Invoke-PresetBuild $preset
                $exe = Get-Item -LiteralPath (Join-Path $repo "build\$preset\bin\qi_ui_gui_test.exe")
                $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exe.FullName).Hash.ToLower()
                Write-Host ('{0} qi_ui_gui_test.exe written {1:yyyy-MM-dd HH:mm:ss} UTC, SHA-256 {2}' -f
                    $preset, $exe.LastWriteTimeUtc, $hash)
            }
        }
        $script:Skipped += 'build arm64-release'
    } else {
        Invoke-Step 'build' {
            if (Enter-Unit 'build:x64-debug') {
                if (-not $script:DebugConfigured) { Invoke-Configure 'x64-debug' }
                Invoke-PresetBuild 'x64-debug'
            }
            if (Enter-Unit 'build:x64-release') {
                Invoke-Configure 'x64-release'
                Invoke-PresetBuild 'x64-release'
            }
            if (Enter-Unit 'build:arm64-release') {
                Set-ProcessEnvironment $envArm64
                Invoke-Configure 'arm64-release'
                Invoke-PresetBuild 'arm64-release'
                Test-Arm64Machine 'arm64-release'
                Set-ProcessEnvironment $envX64
            }
        }
    }

    Invoke-Step 'test' {
        $arch = if ($armHost) { 'arm64' } else { 'x64' }
        $presets = if ($armHost) { @('arm64-release') } else { @('x64-debug', 'x64-release') }
        foreach ($preset in $presets) {
            if (Enter-Unit "test:$preset") {
                Invoke-Tests $preset
                Test-QiOutput $preset $version $arch
                if ($preset -like '*-release') { Show-ProbeTable $preset }
            }
        }
    }

    Invoke-Step 'admin' {
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = New-Object Security.Principal.WindowsPrincipal $identity
        if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            throw 'the admin lane needs an elevated shell'
        }
        foreach ($preset in 'x64-debug', 'x64-release') {
            if (Enter-Unit "admin:$preset") { Invoke-Tests "$preset-admin" }
        }
    }

    $script:GuiTrace = $null
    $script:GuiFailure = $null
    Invoke-Step 'gui' {
        if (-not [Environment]::UserInteractive) {
            throw 'the GUI lane needs an interactive desktop'
        }
        Start-QiDisplayHold
        # An inherited stall file would take the stalls of an untraced lane.
        Remove-Item Env:QI_GUI_STALLS -ErrorAction SilentlyContinue
        Wait-QuietDefender
        if ($env:QI_TRACE_DIR) {
            Set-Detail 'start trace'
            $trace = Join-Path $env:QI_TRACE_DIR 'gui'
            Invoke-QiScript 'gui-trace.ps1' @('-Action', 'Start', '-TraceDir', $trace) | Out-Host
            if ($LASTEXITCODE -eq 0) {
                $script:GuiTrace = $trace
                $env:QI_GUI_STALLS = Join-Path $trace 'stalls.txt'
                Remove-Item -LiteralPath $env:QI_GUI_STALLS -ErrorAction SilentlyContinue
            }
        }
        if (-not $script:GuiTrace) { Write-Host 'no trace: a stall fails its GUI test' }
        try {
            foreach ($preset in 'x64-debug', 'x64-release') {
                try {
                    Invoke-Tests "$preset-gui"
                } catch {
                    # Under a trace the first failure is held: the other preset runs under the
                    # same trace, and gui-stalls judges both lanes' stalls and drifts first.
                    if (-not $script:GuiTrace) { throw }
                    if (-not $script:GuiFailure) {
                        $script:GuiFailure = [pscustomobject]@{
                            Error = $_; Detail = $script:Detail; Watch = $script:StepWatch
                        }
                    }
                    Write-Host "gui failed: $($_.Exception.Message); gui-stalls runs first"
                }
            }
            if ($script:GuiFailure) { $script:StepWatch.Stop() }
        } finally {
            Stop-QiDisplayHold
            if ($script:GuiTrace) {
                Remove-Item Env:QI_GUI_STALLS
                Invoke-Check 'gui-trace.ps1' @('-Action', 'Stop', '-TraceDir', $script:GuiTrace) |
                    Out-Null
            }
        }
    }

    if ($Skip -contains 'gui') {
        Write-Host '== gui-stalls (skipped with gui)'
    } else {
        Invoke-Step 'gui-stalls' {
            if (-not $script:GuiTrace) { Write-Host 'no trace: nothing to check'; return }
            Set-Detail "stalls and GDI drifts against $script:GuiTrace\gui.etl"
            $pdbs = @('x64-debug', 'x64-release' |
                    ForEach-Object { Join-Path $repo "build\$_\bin" })
            try {
                Invoke-Check 'gui-trace.ps1' @('-Action', 'Check', '-TraceDir', $script:GuiTrace,
                    '-Python', $Python, '-SymbolPath', ($pdbs -join ';')) | Out-Null
            } catch {
                if (-not $script:GuiFailure) { throw }
                Write-Host "FAIL gui-stalls ($($script:Detail)): $($_.Exception.Message)"
            }
        }
        if ($script:GuiFailure) {
            $script:Step = 'gui'
            $script:Detail = $script:GuiFailure.Detail
            $script:StepWatch = $script:GuiFailure.Watch
            throw $script:GuiFailure.Error
        }
    }

    Invoke-Step 'mvc' {
        foreach ($preset in 'x64-debug', 'x64-release', 'arm64-release') {
            if (-not (Enter-Unit "mvc:$preset")) { continue }
            Set-Detail "imports $preset"
            Invoke-Check 'check-mvc.ps1' @('-BuildDir', (Join-Path $repo "build\$preset")) |
                Out-Null
        }
    }

    Invoke-Step 'semgrep' {
        $semgrep = Get-Semgrep
        Set-Detail 'rule tests and scan'
        Invoke-Check 'check-semgrep.ps1' @('-Semgrep', $semgrep) | Out-Null
    }

    Invoke-Step 'planted' {
        $semgrep = Get-Semgrep
        Set-Detail 'planted violations'
        Invoke-Check 'check-planted.ps1' @('-BuildRoot', (Join-Path $repo 'build\planted'),
            '-Semgrep', $semgrep, '-ToolsDir', $tools) | Out-Null
    }

    Invoke-Step 'asan' {
        Set-ProcessEnvironment $envX64Standard
        Invoke-Configure 'x64-asan'
        Invoke-PresetBuild 'x64-asan'
        Invoke-Tests 'x64-asan'
    }

    Invoke-Step 'fuzz' {
        # A gate without -Part has the seeds its test step generated.
        if ($Part) {
            Set-ProcessEnvironment $envX64
            Write-FuzzSeeds 'x64-debug'
        }
        Set-ProcessEnvironment $envX64Standard
        Invoke-Configure 'x64-fuzz'
        Invoke-PresetBuild 'x64-fuzz'
        Invoke-FuzzTargets 'x64-fuzz'
    }

    Invoke-Step 'binskim' {
        $presets = @('x64-release', 'arm64-release' | Where-Object { Enter-Unit "binskim:$_" })
        $targets = foreach ($preset in $presets) {
            foreach ($exe in 'qi.exe', 'qinternals.exe') { Join-Path $repo "build\$preset\bin\$exe" }
        }
        Set-Detail 'analyze'
        Invoke-Check 'binskim.ps1' (@('-ToolsDir', $tools, '-OutDir',
                (Join-Path $repo 'build\binskim')) + @($targets)) | Out-Null
    }
    if ($Part) {
        $script:Step = 'part'
        $script:Detail = $Part
        $script:StepWatch = [System.Diagnostics.Stopwatch]::StartNew()
        $notRun = @($parts[$Part] | Where-Object { $script:UnitsRun -notcontains $_ })
        if ($notRun.Count -gt 0) {
            throw "$($notRun -join ', ') did not run on this host"
        }
    }
    Set-ProcessEnvironment $original
} catch {
    $seconds = [Math]::Round($script:StepWatch.Elapsed.TotalSeconds, 1)
    $detail = if ($script:Detail) { " ($($script:Detail))" } else { '' }
    Write-Host "FAIL $($script:Step)$detail after $seconds s: $($_.Exception.Message)"
    exit 1
} finally {
    Pop-Location
}
$script:Timings | ForEach-Object { Write-Host ('{0,-12} {1,7} s' -f $_.Step, $_.Seconds) }
if ($script:OnX64Host.Count -gt 0) {
    Write-Host "ARM64 host: $($script:OnX64Host -join ', ') run on an x64 host"
}
if ($Part) {
    Write-Host "PASS gate part $Part ($($parts[$Part] -join ', '))"
    exit 0
}
if ($Ci) {
    Write-Host 'PASS gate, without the GUI lane'
    exit 0
}
if ($script:Skipped.Count -gt 0) {
    Write-Host "INCOMPLETE gate: skipped $($script:Skipped -join ', ')"
    exit 0
}
Write-Host 'PASS gate'
