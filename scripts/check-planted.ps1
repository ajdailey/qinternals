<#
.SYNOPSIS
Proves each build check fires: builds or scans every planted violation under test\planted and
fails unless the check that case targets reports it.
.DESCRIPTION
Each CMake case configures test\planted with -DQI_PLANTED=<case> into its own empty directory
under BuildRoot and must fail at the stage named in $cases with output matching the case's
pattern; every earlier stage must succeed. Stages: configure (qi_check_mvc, its ui
native-access and native_shell link checks, source extensions), build (NOUSER, qi/ui_thread_bans.h,
/we4062), imports (check-mvc.ps1 on each core executable).
Case none must pass every stage. BinSkim must fail case none's Debug test executable on a
warning. check-tool-config.ps1 must fail a tree with nested .clang-tidy and .clang-format files,
and check-source-extensions.ps1 a tree with an unlisted, an uppercase and a hidden extension.
The fuzz step's seed check must fail a corpus without the seeds a build generated, and the copy
must fill it.
The Semgrep cases copy test\planted\semgrep to a temporary directory, so the copies sit at
src\... as product sources would, and scan it with .semgrep and --disable-nosem. Each case names
the lines its rule must report, no more and no fewer, and every finding must belong to a case.
Each case that must stay silent is also copied under control\, where its rule must report those
lines, so a silent result proves the path filter rather than a rule that never ran. Runs in the
x64 developer environment with the Spectre-mitigated libraries.
.PARAMETER BuildRoot
Parent of the per-case build directories, emptied per case.
.PARAMETER Semgrep
semgrep.exe, as install-semgrep.ps1 prints it.
.PARAMETER ToolsDir
The tools directory binskim.ps1 installs BinSkim into.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $BuildRoot,
    [Parameter(Mandatory)] [string] $Semgrep,
    [Parameter(Mandatory)] [string] $ToolsDir)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')
. (Join-Path $PSScriptRoot 'fuzz-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$source = Join-Path $repo 'test\planted'

$cases = @(
    @{ Name = 'none'; Stage = ''; Pattern = '' },
    @{ Name = 'mvc-link-system'; Stage = 'configure'; Pattern = 'qi_planted_core -> user32' },
    @{ Name = 'mvc-link-ui'; Stage = 'configure'
        Pattern = 'qi_planted_core -> planted_bridge -> qi_planted_view' },
    @{ Name = 'mvc-compile'; Stage = 'build'; Pattern = "C(3861|2065): 'MessageBoxW'" },
    @{ Name = 'mvc-import'; Stage = 'imports'; Pattern = 'qi_planted_core_test\.exe imports user32\.dll' },
    @{ Name = 'bans-sleep'; Stage = 'build'; Pattern = "C4995: 'Sleep'" },
    @{ Name = 'bans-sleep-ui'; Stage = 'build'; Pattern = "C4995: 'Sleep'" },
    @{ Name = 'bans-wmacro'; Stage = 'build'; Pattern = "C4995: 'CreateFileW'" },
    @{ Name = 'bans-ui'; Stage = 'build'; Pattern = "C4995: 'WaitForSingleObject'" },
    @{ Name = 'bans-ui-cowait'; Stage = 'build'; Pattern = "C4995: 'CoWaitForMultipleHandles'" },
    @{ Name = 'bans-ui-msgwait'; Stage = 'build'; Pattern = "C4995: 'MsgWaitForMultipleObjects'" },
    @{ Name = 'bans-ui-sendtimeout'; Stage = 'build'; Pattern = "C4995: 'SendMessageTimeoutW'" },
    @{ Name = 'sources-extension'; Stage = 'configure'
        Pattern = 'planted\.c\+\+: not a C\+\+ source extension' },
    @{ Name = 'sources-extension-case'; Stage = 'configure'
        Pattern = 'planted\.CPP: not a C\+\+ source extension' },
    @{ Name = 'bans-account'; Stage = 'build'; Pattern = "C4995: 'LookupAccountSidW'" },
    @{ Name = 'bans-iocp'; Stage = 'build'; Pattern = "C4995: 'GetQueuedCompletionStatus'" },
    @{ Name = 'bans-winsock'; Stage = 'build'; Pattern = "C4995: 'recv'" },
    @{ Name = 'bans-scm'; Stage = 'build'; Pattern = "C4995: 'OpenSCManagerW'" },
    @{ Name = 'bans-reg-legacy'; Stage = 'build'; Pattern = "C4995: 'RegOpenKeyW'" },
    @{ Name = 'bans-trust'; Stage = 'build'; Pattern = "C4995: 'WTHelperProvDataFromStateData'" },
    @{ Name = 'bans-ui-inputidle'; Stage = 'build'; Pattern = "C4995: 'WaitForInputIdle'" },
    @{ Name = 'controller-component-include'; Stage = 'build'
        Pattern = "C1083: Cannot open include file: 'qi/planted/component\.h'" },
    @{ Name = 'ui-native-link'; Stage = 'configure'; Pattern = 'qi_planted_view -> qi_planted_native' },
    @{ Name = 'native-shell-link'; Stage = 'configure'; Pattern = 'qi_planted_model -> qi_planted_shell' },
    @{ Name = 'switch'; Stage = 'build'; Pattern = 'C4062' }
)

# Fires: the rule must report exactly Lines in the file. Silent: the rule excludes the file. Ignored:
# the file sits under a .semgrepignore directory and must not be scanned. For both, the file's copy
# under control/ must report exactly Lines.
$semgrepCases = @(
    @{ Path = 'src/snapshot/planted_thread.cpp'; Rule = 'threads-through-workers'; Expect = 'fires'
        Lines = 9 },
    @{ Path = 'src/snapshot/planted_nosem.cpp'; Rule = 'threads-through-workers'; Expect = 'fires'
        Lines = 8 },
    @{ Path = 'src/snapshot/planted_nosem.cpp'; Rule = 'nolint-only-in-resource-ids'
        Expect = 'fires'; Lines = 8 },
    @{ Path = 'src/snapshot/planted_getproc.cpp'; Rule = 'dynamic-loading-in-native'
        Expect = 'fires'; Lines = 7, 10 },
    @{ Path = 'src/snapshot/planted_undef.cpp'; Rule = 'no-undef-core-definitions'; Expect = 'fires'
        Lines = 4 },
    @{ Path = 'src/snapshot/planted_ntheader.cpp'; Rule = 'nt-headers-in-native'; Expect = 'fires'
        Lines = 4 },
    @{ Path = 'src/snapshot/include/qi/snapshot/planted_public.h'
        Rule = 'public-headers-qinternals-types'; Expect = 'fires'; Lines = 5, 9 },
    @{ Path = 'src/planted/CMakeLists.txt'; Rule = 'targets-through-helpers'; Expect = 'fires'
        Lines = 4, 5 },
    @{ Path = 'src/planted/CMakeLists.txt'; Rule = 'no-warning-overrides'; Expect = 'fires'
        Lines = 6 },
    @{ Path = 'src/planted/CMakePresets.json'; Rule = 'no-warning-overrides'; Expect = 'fires'
        Lines = 6 },
    @{ Path = 'src/ui/planted_block.cpp'; Rule = 'ui-thread-no-blocking'; Expect = 'fires'; Lines = 6 },
    @{ Path = 'src/controllers/planted_pragma.cpp'; Rule = 'no-warning-pragmas'; Expect = 'fires'
        Lines = 5, 7, 11 },
    @{ Path = 'src/controllers/planted_native.cpp'; Rule = 'controllers-no-blocking-calls'
        Expect = 'fires'; Lines = 6, 11, 12, 17, 18, 21, 25, 28, 29 },
    @{ Path = 'src/services/include/qi/services/planted_future.h'; Rule = 'controller-api-no-futures'
        Expect = 'fires'; Lines = 4, 6 },
    @{ Path = 'src/snapshot/model/include/qi/snapshot/planted_model.h'
        Rule = 'public-headers-qinternals-types'; Expect = 'fires'; Lines = 5 },
    @{ Path = 'src/snapshot/model/include/qi/snapshot/planted_model.h'
        Rule = 'controller-api-no-futures'; Expect = 'fires'; Lines = 7, 9 },
    @{ Path = 'apps/qinternals/planted_main.cpp'; Rule = 'ui-thread-no-blocking'; Expect = 'fires'
        Lines = 8 },
    @{ Path = 'apps/qinternals/planted_main.cpp'; Rule = 'send-message-in-ui'; Expect = 'silent'
        Lines = 7 },
    @{ Path = 'src/native/src/planted_native.cpp'; Rule = 'reinterpret-cast-in-native'
        Expect = 'silent'; Lines = 10 },
    @{ Path = 'src/native/src/planted_native.cpp'; Rule = 'nt-calls-in-native'; Expect = 'silent'
        Lines = 7, 12 },
    @{ Path = 'src/native/src/planted_native.cpp'; Rule = 'dynamic-loading-in-native'
        Expect = 'silent'; Lines = 11 },
    @{ Path = 'src/native/src/planted_native.cpp'; Rule = 'nt-headers-in-native'; Expect = 'silent'
        Lines = 5 },
    @{ Path = 'src/native_shell/src/planted_folder.cpp'; Rule = 'dynamic-loading-in-native'
        Expect = 'silent'; Lines = 6, 7 },
    @{ Path = 'src/native_shell/src/planted_folder.cpp'; Rule = 'reinterpret-cast-in-native'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/ui_native/src/planted_dark.cpp'; Rule = 'dynamic-loading-in-native'
        Expect = 'silent'; Lines = 6, 7 },
    @{ Path = 'src/ui_native/src/planted_dark.cpp'; Rule = 'reinterpret-cast-in-native'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/ui/planted_ordinal.cpp'; Rule = 'dynamic-loading-in-native'; Expect = 'fires'
        Lines = 5 },
    @{ Path = 'src/workers/planted_worker.cpp'; Rule = 'threads-through-workers'; Expect = 'silent'
        Lines = 7 },
    @{ Path = 'src/snapshot/planted_forms.cpp'; Rule = 'nt-calls-in-native'
        Expect = 'fires'; Lines = 7, 12 },
    @{ Path = 'src/snapshot/planted_forms.cpp'; Rule = 'send-message-in-ui'
        Expect = 'fires'; Lines = 8, 13 },
    @{ Path = 'src/snapshot/planted_forms.cpp'; Rule = 'reinterpret-cast-in-native'
        Expect = 'fires'; Lines = 9, 14 },
    @{ Path = 'src/ui/planted_forms.cpp'; Rule = 'ui-thread-no-blocking'
        Expect = 'fires'; Lines = 4, 7 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'child-processes-in-named-files'
        Expect = 'fires'; Lines = 9, 10 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'child-process-image-path'
        Expect = 'fires'; Lines = 10 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'process-opens-in-native'
        Expect = 'fires'; Lines = 11 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'no-all-access'
        Expect = 'fires'; Lines = 12 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'process-changes-in-named-files'
        Expect = 'fires'; Lines = 13 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'privileges-in-named-files'
        Expect = 'fires'; Lines = 14 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'write-opens-refuse-links'
        Expect = 'fires'; Lines = 15 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'no-shared-temp-folder'
        Expect = 'fires'; Lines = 16 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'registry-writes-in-named-files'
        Expect = 'fires'; Lines = 17 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'no-message-from-other-programs'
        Expect = 'fires'; Lines = 18 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'no-ignored-certificate-errors'
        Expect = 'fires'; Lines = 19 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'object-access-lists'
        Expect = 'fires'; Lines = 20 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'no-max-path-buffers'
        Expect = 'fires'; Lines = 21 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'folders-and-moves-by-handle'
        Expect = 'fires'; Lines = 22 },
    @{ Path = 'src/snapshot/planted_system.cpp'; Rule = 'network-in-native'
        Expect = 'fires'; Lines = 5 },
    @{ Path = 'src/snapshot/planted_getproc.cpp'; Rule = 'library-load-flags'
        Expect = 'fires'; Lines = 10 },
    @{ Path = 'src/native/src/planted_load.cpp'; Rule = 'library-load-flags'
        Expect = 'fires'; Lines = 6 },
    @{ Path = 'src/native/src/testing/module_fixtures.cpp'; Rule = 'library-load-flags'
        Expect = 'silent'; Lines = 6 },
    @{ Path = 'src/native/src/testing/module_fixtures.cpp'; Rule = 'dynamic-loading-in-native'
        Expect = 'silent'; Lines = 6 },
    @{ Path = 'src/native/src/testing/unlinked_module.cpp'; Rule = 'process-changes-in-named-files'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/ui/src/win32_launcher.cpp'; Rule = 'child-processes-in-named-files'
        Expect = 'silent'; Lines = 6 },
    @{ Path = 'src/ui/src/explorer_launcher.cpp'; Rule = 'child-processes-in-named-files'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/native/src/layouts/wow64_check.cpp'; Rule = 'child-processes-in-named-files'
        Expect = 'silent'; Lines = 9 },
    @{ Path = 'src/native/src/layouts/wow64_check.cpp'; Rule = 'process-changes-in-named-files'
        Expect = 'silent'; Lines = 10 },
    @{ Path = 'src/native/src/layouts/wow64_check.cpp'; Rule = 'child-process-image-path'
        Expect = 'fires'; Lines = 9 },
    @{ Path = 'src/native/src/threads.cpp'; Rule = 'process-opens-in-native'
        Expect = 'silent'; Lines = 8 },
    @{ Path = 'src/native/src/threads.cpp'; Rule = 'process-changes-in-named-files'
        Expect = 'silent'; Lines = 9 },
    @{ Path = 'src/native/src/threads.cpp'; Rule = 'network-in-native'
        Expect = 'silent'; Lines = 5 },
    @{ Path = 'src/native/src/scoped_privilege.cpp'; Rule = 'privileges-in-named-files'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/startup/src/startup.cpp'; Rule = 'privileges-in-named-files'
        Expect = 'silent'; Lines = 7 },
    @{ Path = 'src/native/src/devices.cpp'; Rule = 'no-max-path-buffers'
        Expect = 'silent'; Lines = 5 },
    @{ Path = 'src/ui_thread_bans/include/qi/ui_thread_bans.h'; Rule = 'network-in-native'
        Expect = 'silent'; Lines = 5 },
    @{ Path = 'src/snapshot/test/planted_exempt.cpp'; Rule = 'no-shared-temp-folder'
        Expect = 'fires'; Lines = 16 },
    @{ Path = 'test/support/src/scoped_temp_dir.cpp'; Rule = 'no-shared-temp-folder'
        Expect = 'silent'; Lines = 16 },
    @{ Path = 'test/planted/planted_ignored.cpp'; Rule = 'threads-through-workers'; Expect = 'ignored'
        Lines = 6 }
)

# The rules that exclude tests, over the same calls in a component's test and in test\support.
$testExempt = [ordered]@{
    'network-in-native' = 4; 'child-processes-in-named-files' = 8; 'child-process-image-path' = 8
    'process-opens-in-native' = 9; 'process-changes-in-named-files' = 10
    'privileges-in-named-files' = 11; 'write-opens-refuse-links' = 12
    'registry-writes-in-named-files' = 13; 'object-access-lists' = 14; 'no-max-path-buffers' = 15
    'folders-and-moves-by-handle' = 17
}
foreach ($path in 'src/snapshot/test/planted_exempt.cpp', 'test/support/src/scoped_temp_dir.cpp') {
    foreach ($rule in $testExempt.Keys) {
        $semgrepCases += @{ Path = $path; Rule = $rule; Expect = 'silent'; Lines = $testExempt[$rule] }
    }
}

# Runs a native command and returns its stdout and stderr lines together: CMake writes its
# configure errors, which the configure patterns match, to stderr. Used by Invoke-Stage only.
function Invoke-QiNativeCapture([string] $Command, [string[]] $Arguments) {
    $path = Resolve-QiCommand $Command
    $ErrorActionPreference = 'Continue'
    & $path @Arguments 2>&1 | ForEach-Object {
        if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.ToString() } else { $_ }
    }
}

# Runs one stage; returns its exit code and output text.
function Invoke-Stage([string] $Name, [string] $Stage, [string] $Dir) {
    switch ($Stage) {
        'configure' {
            $lines = Invoke-QiNativeCapture cmake @('-S', $source, '-B', $Dir, '-G', 'Ninja',
                '-DCMAKE_BUILD_TYPE=Debug', '-DCMAKE_C_COMPILER=cl.exe',
                '-DCMAKE_CXX_COMPILER=cl.exe', "-DQI_PLANTED=$Name")
        }
        'build' {
            $lines = Invoke-QiNativeCapture cmake @('--build', $Dir)
        }
        'imports' {
            $list = Join-Path $Dir 'qi_core_executables.txt'
            $lines = @()
            $code = 0
            foreach ($exe in @(Get-Content -LiteralPath $list | Where-Object { $_ })) {
                $lines += Invoke-QiScript 'check-mvc.ps1' @('-Executable', $exe)
                if ($LASTEXITCODE -ne 0) { $code = $LASTEXITCODE }
            }
            return @{ Code = $code; Text = ($lines -join "`n") }
        }
    }
    @{ Code = $LASTEXITCODE; Text = ($lines -join "`n") }
}

# Prints the first lines of Text that match Pattern under a heading.
function Write-Matched([string] $Heading, [string] $Text, [string] $Pattern) {
    Write-Host $Heading
    @($Text -split "`n" | Where-Object { $_ -match $Pattern }) | Select-Object -First 3 |
        ForEach-Object { Write-Host "    $($_.Trim())" }
}

$failures = @()
foreach ($case in $cases) {
    $dir = Join-Path $BuildRoot $case.Name
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
    $result = $null
    $failedAt = ''
    foreach ($stage in 'configure', 'build', 'imports') {
        $result = Invoke-Stage $case.Name $stage $dir
        if ($result.Code -ne 0) {
            $failedAt = $stage
            break
        }
    }
    if ($failedAt -ne $case.Stage) {
        Write-Host $result.Text
        $expected = if ($case.Stage) { "fail at $($case.Stage)" } else { 'pass' }
        $actual = if ($failedAt) { "failed at $failedAt" } else { 'passed' }
        $failures += "$($case.Name): expected to $expected, $actual"
    } elseif ($case.Stage -and $result.Text -notmatch $case.Pattern) {
        Write-Host $result.Text
        # The first error line, so a case that fails for another reason shows why.
        $first = @($result.Text -split "`n" | Where-Object { $_ -match '\berror\b|FAILED|CMake Error' }) | Select-Object -First 1
        $failures += "$($case.Name): failed at $failedAt without '$($case.Pattern)'; first error: $first"
    } elseif ($case.Stage) {
        # The matched diagnostic lines, so the log shows what fired.
        Write-Matched "planted $($case.Name): $failedAt fails as planted; matched:" $result.Text $case.Pattern
    } else {
        Write-Host "planted $($case.Name): clean"
    }
}

# BinSkim fails on a warning: case none's test executable is a Debug build without /LTCG.
$binskimPattern = '^FAIL BinSkim BA\d{4} warning'
$cleanTest = Join-Path $BuildRoot 'none\bin\qi_planted_clean_test.exe'
$lines = @(Invoke-QiScript 'binskim.ps1' @('-ToolsDir', $ToolsDir, '-OutDir',
        (Join-Path $BuildRoot 'binskim'), $cleanTest))
$code = $LASTEXITCODE
$text = $lines -join "`n"
if ($code -eq 0 -or $text -notmatch "(?m)$binskimPattern") {
    Write-Host $text
    $failures += "binskim-warning: expected binskim.ps1 to fail on a warning; exit $code"
} else {
    Write-Matched 'planted binskim-warning: binskim.ps1 fails as planted; matched:' $text $binskimPattern
}

# Nested tool configuration: check-tool-config.ps1 must fail a tree with nested files and pass
# the same tree without them.
$configRoot = Join-Path ([System.IO.Path]::GetTempPath()) "qi-planted-config-$([guid]::NewGuid())"
try {
    foreach ($file in '.clang-format', '.clang-tidy', 'src\planted\.clang-tidy',
        'apps\planted\_clang-format') {
        $path = Join-Path $configRoot $file
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
        Set-Content -LiteralPath $path -Value 'DisableFormat: true'
    }
    $configPattern = 'nested tool configuration: (src/planted/\.clang-tidy|apps/planted/_clang-format)'
    $text = @(Invoke-QiScript 'check-tool-config.ps1' @('-Root', $configRoot)) -join "`n"
    $code = $LASTEXITCODE
    $count = @($text -split "`n" | Where-Object { $_ -match $configPattern }).Count
    if ($code -eq 0 -or $count -ne 2) {
        Write-Host $text
        $failures += "tool-config: expected check-tool-config.ps1 to fail on both nested files; exit $code"
    } else {
        Write-Matched 'planted tool-config: check-tool-config.ps1 fails as planted; matched:' $text $configPattern
    }
    Remove-Item -LiteralPath (Join-Path $configRoot 'src'), (Join-Path $configRoot 'apps') -Recurse -Force
    $text = @(Invoke-QiScript 'check-tool-config.ps1' @('-Root', $configRoot)) -join "`n"
    if ($LASTEXITCODE -ne 0) {
        Write-Host $text
        $failures += "tool-config: check-tool-config.ps1 fails a tree with root files only"
    }
} finally {
    Remove-Item -LiteralPath $configRoot -Recurse -Force -ErrorAction SilentlyContinue
}

# Source extensions: check-source-extensions.ps1 must fail a tree with an unlisted extension, an
# uppercase form of a listed one and a hidden file, and pass the tree without them.
$extensionRoot = Join-Path ([System.IO.Path]::GetTempPath()) "qi-planted-ext-$([guid]::NewGuid())"
try {
    foreach ($file in 'src\planted\CMakeLists.txt', 'src\planted\clean.cpp', 'src\planted\x.hh',
        'apps\planted\x.CPP', 'test\planted\.hidden.hxx') {
        $path = Join-Path $extensionRoot $file
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
        Set-Content -LiteralPath $path -Value '// planted'
    }
    $hidden = Get-Item -LiteralPath (Join-Path $extensionRoot 'test\planted\.hidden.hxx') -Force
    $hidden.Attributes = $hidden.Attributes -bor [System.IO.FileAttributes]::Hidden
    $extensionPattern = 'source extension: (src/planted/x\.hh|apps/planted/x\.CPP|test/planted/\.hidden\.hxx)$'
    $text = @(Invoke-QiScript 'check-source-extensions.ps1' @('-Root', $extensionRoot)) -join "`n"
    $code = $LASTEXITCODE
    $count = @($text -split "`n" | Where-Object { $_ -match $extensionPattern }).Count
    if ($code -eq 0 -or $count -ne 3) {
        Write-Host $text
        $failures += "source-extensions: expected check-source-extensions.ps1 to fail on 3 files; exit $code, $count matched"
    } else {
        Write-Matched 'planted source-extensions: check-source-extensions.ps1 fails as planted; matched:' $text $extensionPattern
    }
    foreach ($file in 'src\planted\x.hh', 'apps\planted\x.CPP', 'test\planted\.hidden.hxx') {
        Remove-Item -LiteralPath (Join-Path $extensionRoot $file) -Force
    }
    $text = @(Invoke-QiScript 'check-source-extensions.ps1' @('-Root', $extensionRoot)) -join "`n"
    if ($LASTEXITCODE -ne 0) {
        Write-Host $text
        $failures += "source-extensions: check-source-extensions.ps1 fails a tree with listed extensions only"
    }
} finally {
    Remove-Item -LiteralPath $extensionRoot -Recurse -Force -ErrorAction SilentlyContinue
}

# Fuzz seeds: Assert-QiFuzzSeeds must fail an empty corpus while two builds hold generated seeds,
# and Copy-QiFuzzSeeds must bring them in beside the committed one, and no other target's.
$seedRoot = Join-Path ([System.IO.Path]::GetTempPath()) "qi-planted-seeds-$([guid]::NewGuid())"
try {
    foreach ($file in 'fuzz\planted\corpus\committed.bin', 'build\one\fuzz-seeds\planted\a.bin',
        'build\two\fuzz-seeds\planted\a.bin', 'build\two\fuzz-seeds\planted\b.bin',
        'build\two\fuzz-seeds\other\c.bin', 'build\three\bin\planted\d.bin') {
        $path = Join-Path $seedRoot $file
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
        Set-Content -LiteralPath $path -Value 'planted'
    }
    $corpus = Join-Path $seedRoot 'corpus'
    New-Item -ItemType Directory -Force -Path $corpus | Out-Null
    $refusal = ''
    try { Assert-QiFuzzSeeds $seedRoot 'planted' $corpus } catch { $refusal = $_.Exception.Message }
    if ($refusal -notmatch '^planted starts without 3 generated seeds: ') {
        $failures += "fuzz-seeds: expected an empty corpus to fail on 3 generated seeds; got '$refusal'"
    } else {
        Write-Host "planted fuzz-seeds: an empty corpus fails as planted; matched: $refusal"
    }
    $seeds = Copy-QiFuzzSeeds $seedRoot 'planted' $corpus
    $names = @(Get-ChildItem -LiteralPath $corpus -File | Sort-Object Name | ForEach-Object { $_.Name }) -join ' '
    if ($names -ne 'a.bin b.bin committed.bin' -or $seeds.Committed -ne 1 -or
        $seeds.Generated -ne 3 -or $seeds.Corpus -ne 3) {
        $failures += "fuzz-seeds: the corpus holds '$names' after the copy, counted as $seeds"
    }
    try {
        Assert-QiFuzzSeeds $seedRoot 'planted' $corpus
    } catch {
        $failures += "fuzz-seeds: the filled corpus fails: $($_.Exception.Message)"
    }
} finally {
    Remove-Item -LiteralPath $seedRoot -Recurse -Force -ErrorAction SilentlyContinue
}

# Semgrep in a temporary directory outside the repository, with the repository's .semgrepignore
# and the same targets check-semgrep.ps1 scans (forward-slash file paths, ignored directories
# dropped), so the planted cases prove the rules' path filters on Windows.
$scan = Join-Path ([System.IO.Path]::GetTempPath()) "qi-planted-$([guid]::NewGuid())"
Copy-Item -LiteralPath (Join-Path $source 'semgrep') -Destination $scan -Recurse -Force
Copy-Item -LiteralPath (Join-Path $repo '.semgrepignore') -Destination $scan -Force
foreach ($case in @($semgrepCases | Where-Object { $_.Expect -ne 'fires' })) {
    $control = Join-Path $scan "control\$($case.Path -replace '/', '\')"
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $control) | Out-Null
    Copy-Item -LiteralPath (Join-Path $scan ($case.Path -replace '/', '\')) -Destination $control -Force
}
Set-QiSemgrepEnvironment
$chunks = Get-QiSemgrepTargets $scan @('src', 'apps', 'test', 'control')
$targets = @($chunks | ForEach-Object { $_ })
$findings = @()
Push-Location $scan
try {
    foreach ($chunk in $chunks) {
        $json = (Invoke-QiNative $Semgrep (@('scan', '--metrics=off', '--quiet', '--json',
                    '--no-git-ignore', '--disable-nosem', '--config', (Join-Path $repo '.semgrep')) +
                $chunk)) -join "`n"
        $log = Assert-QiSemgrepClean $LASTEXITCODE $json 'planted semgrep scan'
        $findings += @($log.results | ForEach-Object {
                "$($_.path -replace '\\', '/')|$(($_.check_id -split '\.')[-1])|$($_.start.line)"
            })
    }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $scan -Recurse -Force
}

# The findings for one path and rule.
function Get-Hits([string] $Path, [string] $Rule) {
    @($findings | Where-Object { $_.StartsWith("$Path|$Rule|") })
}

# Fails unless the hits report exactly the expected lines; returns the check's text.
function Test-Lines([string[]] $Hits, [int[]] $Lines) {
    $actual = (@($Hits | ForEach-Object { [int](($_ -split '\|')[-1]) }) | Sort-Object -Unique) -join ','
    $wanted = (@($Lines) | Sort-Object -Unique) -join ','
    if ($actual -eq $wanted) { return '' }
    "lines '$actual', expected '$wanted'"
}

# Every finding belongs to a case: a pair of path and rule, or the control copy of one.
$known = @($semgrepCases | ForEach-Object { "$($_.Path)|$($_.Rule)|"; "control/$($_.Path)|$($_.Rule)|" })
foreach ($finding in $findings) {
    if (-not ($known | Where-Object { $finding.StartsWith($_) })) {
        $failures += "unexpected Semgrep finding $finding"
    }
}

foreach ($expected in $semgrepCases) {
    $path = $expected.Path
    $rule = $expected.Rule
    $hits = @(Get-Hits $path $rule)
    $controlHits = @(Get-Hits "control/$path" $rule)
    switch ($expected.Expect) {
        'fires' {
            $wrong = Test-Lines $hits $expected.Lines
            if ($wrong) {
                $failures += "${path}: $rule $wrong (findings: $($findings -join ', '))"
            } else {
                Write-Host "planted ${path}: $rule fires; matched: $($hits -join ', ')"
            }
        }
        'silent' {
            $wrong = Test-Lines $controlHits $expected.Lines
            if ($hits.Count -gt 0) {
                $failures += "${path}: $rule fired in a file it excludes: $($hits -join ', ')"
            } elseif ($wrong) {
                $failures += "${path}: $rule silent, but its control copy reports $wrong"
            } else {
                Write-Host "planted ${path}: $rule silent (excluded file); control fires: $($controlHits -join ', ')"
            }
        }
        'ignored' {
            $wrong = Test-Lines $controlHits $expected.Lines
            $all = @($findings | Where-Object { $_.StartsWith("$path|") })
            if (($targets -contains $path) -or $all.Count -gt 0) {
                $failures += "${path}: scanned although under a .semgrepignore directory"
            } elseif ($wrong) {
                $failures += "${path}: not scanned, but its control copy reports $rule $wrong"
            } else {
                Write-Host "planted ${path}: not scanned (.semgrepignore); control fires: $($controlHits -join ', ')"
            }
        }
    }
}

if ($failures.Count -gt 0) {
    $failures | ForEach-Object { Write-Host "FAIL planted $_" }
    exit 1
}
Write-Host "PASS planted: $($cases.Count) build cases, BinSkim, tool configuration, source extensions, fuzz seeds, $($semgrepCases.Count) Semgrep cases"
