<#
.SYNOPSIS
Runs the default x64 Debug tests under OpenCppCoverage and writes a Cobertura report.
.DESCRIPTION
Runs ctest --preset x64-debug without the admin, gui, native-access and online lanes under
OpenCppCoverage, covering the test executables ctest starts. Line coverage counts the sources
under src and apps, except the test and testing directories. Needs a built build\x64-debug
(ci-build.ps1).
.PARAMETER OpenCppCoverage
OpenCppCoverage.exe.
.PARAMETER Output
The Cobertura XML report to write.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $OpenCppCoverage,
    [Parameter(Mandatory)] [string] $Output)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = [System.IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$bin = Join-Path $repo 'build\x64-debug\bin'
if (-not (Test-Path -LiteralPath $bin)) { throw "$bin not found: build x64-debug first" }
$ctest = Resolve-QiCommand ctest
$report = [System.IO.Path]::GetFullPath($Output)
# Each source pattern matches a path that contains it, case-insensitively.
$arguments = @('--quiet', '--cover_children', '--working_dir', $repo, '--modules', $bin,
    '--sources', (Join-Path $repo 'src'), '--sources', (Join-Path $repo 'apps'),
    '--excluded_sources', '\test\', '--excluded_sources', '\testing\',
    '--export_type', "cobertura:$report", '--',
    # --label-exclude replaces the preset's exclusion, so it names all four lanes.
    $ctest, '--preset', 'x64-debug', '--label-exclude', '^(admin|gui|native-access|online)$')
Push-Location $repo
# A debugger writes breakpoints into the code it covers: QiCheckModules.cmake then accepts that
# qi.exe's image in memory differs from its file.
$env:QI_UNDER_COVERAGE = '1'
try {
    Invoke-QiNative $OpenCppCoverage $arguments | Out-Host
    Assert-QiExitCode 'OpenCppCoverage'
} finally {
    Remove-Item Env:QI_UNDER_COVERAGE -ErrorAction SilentlyContinue
    Pop-Location
}
if (-not (Test-Path -LiteralPath $report)) { throw "OpenCppCoverage wrote no $report" }
