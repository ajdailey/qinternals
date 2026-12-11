<#
.SYNOPSIS
Fails when qi.exe or a core test executable imports a UI library.
.DESCRIPTION
Reads each executable's imports and delay-load imports with dumpbin /imports and fails on
user32, gdi32, comctl32, uxtheme, dwmapi, comdlg32, win32u, gdiplus, d2d1, dwrite and the
ntuser and gdi API sets. A #pragma comment(lib) in a header reaches no CMake target, so only
this check sees it. Runs in a Visual Studio developer environment (dumpbin on PATH).
.PARAMETER BuildDir
A built build directory: checks every executable listed in its qi_core_executables.txt, which
qi_check_mvc (cmake/QiTargets.cmake) writes at configure time.
.PARAMETER Executable
Executables to check instead of a build directory's list.
#>
[CmdletBinding()]
param([string] $BuildDir, [string[]] $Executable)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$banned = '^(user32|gdi32|comctl32|uxtheme|dwmapi|comdlg32|win32u|gdiplus|d2d1|dwrite)\.dll$|' +
    '^(api|ext)-ms-win-(.*-)?(ntuser|gdi)-'

if ($BuildDir) {
    $list = Join-Path $BuildDir 'qi_core_executables.txt'
    if (-not (Test-Path -LiteralPath $list)) { throw "$list not found: configure $BuildDir first" }
    $Executable = @(Get-Content -LiteralPath $list | Where-Object { $_ })
    if (-not ($Executable | Where-Object { (Split-Path -Leaf $_) -eq 'qi.exe' })) {
        throw "$list does not list qi.exe"
    }
}
if (-not $Executable) { throw 'no executables to check: pass -BuildDir or -Executable' }

$failures = @()
foreach ($exe in $Executable) {
    if (-not (Test-Path -LiteralPath $exe)) { throw "$exe not found: build it first" }
    $lines = Invoke-QiNative dumpbin @('/nologo', '/imports', $exe)
    Assert-QiExitCode "dumpbin /imports $exe"
    $dlls = @($lines | ForEach-Object {
            if ($_ -match '^\s+(\S+\.dll)\s*$') { $Matches[1].ToLowerInvariant() }
        } | Sort-Object -Unique)
    # Every executable imports kernel32: an empty list means the output was not parsed.
    if ($dlls.Count -eq 0) { throw "no imports read from $exe" }
    $name = Split-Path -Leaf $exe
    $hits = @($dlls | Where-Object { $_ -match $banned })
    if ($hits.Count -gt 0) {
        $failures += "$name imports $($hits -join ', ')"
    } else {
        Write-Host "$name imports $($dlls -join ', ')"
    }
}
if ($failures.Count -gt 0) {
    $failures | ForEach-Object { Write-Host "FAIL $_" }
    exit 1
}
Write-Host "PASS check-mvc: $($Executable.Count) executables"
