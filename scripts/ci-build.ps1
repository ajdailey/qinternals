<#
.SYNOPSIS
Configures and builds one x64 preset from an empty build directory, for the CI build and coverage
jobs.
.DESCRIPTION
Runs in the x64 developer environment with the Spectre-mitigated libraries, as the gate builds
the product presets, after fetch-symbol-dlls.ps1. -ListTests then runs ctest -N on the preset, which writes every test
executable's test list (GoogleTest discovery runs at test time) into the build directory, so a
runner given the build as an artifact runs ctest without discovering again.
.PARAMETER Preset
x64-debug or x64-release.
.PARAMETER ClangFormat
clang-format 22.1.8, which configure requires.
.PARAMETER ListTests
Write the test lists after the build.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateSet('x64-debug', 'x64-release')] [string] $Preset,
    [Parameter(Mandatory)] [string] $ClangFormat,
    [switch] $ListTests)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')
. (Join-Path $PSScriptRoot 'vs-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$format = Resolve-QiClangFormat $ClangFormat
Set-ProcessEnvironment (Get-DevEnvironment (Get-VsInstallPath) 'x64')
Push-Location $repo
try {
    Invoke-QiScript 'fetch-symbol-dlls.ps1' @() | Out-Host
    Assert-QiExitCode 'fetch-symbol-dlls.ps1'
    $binary = Join-Path $repo "build\$Preset"
    if (Test-Path $binary) { Remove-Item -LiteralPath $binary -Recurse -Force }
    Invoke-QiNative cmake @('--preset', $Preset, "-DQI_CLANG_FORMAT=$format") | Out-Host
    Assert-QiExitCode "cmake --preset $Preset"
    Invoke-QiNative cmake @('--build', '--preset', $Preset) | Out-Host
    Assert-QiExitCode "cmake --build --preset $Preset"
    if ($ListTests) {
        Invoke-QiNative ctest @('--preset', $Preset, '--show-only') | Out-Host
        Assert-QiExitCode "ctest --preset $Preset --show-only"
    }
} finally {
    Pop-Location
}
