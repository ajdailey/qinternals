<#
.SYNOPSIS
Installs the pinned Semgrep into a virtual environment and prints the semgrep.exe path.
.DESCRIPTION
Installs from scripts\semgrep-requirements.txt, where every file is hash-pinned, with pip
--require-hashes --no-deps --only-binary=:all:. An existing environment with the pinned version
is reused. Semgrep publishes Windows wheels for x64 only, so the Python must be x64 (on an ARM64
host it runs emulated).
.PARAMETER ToolsDir
Directory for the environment, semgrep-<version> inside it.
.PARAMETER Python
Python 3.12 or later. Default: python on PATH.
#>
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $ToolsDir, [string] $Python = 'python')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$SemgrepVersion = '1.188.0'
$requirements = Join-Path $PSScriptRoot 'semgrep-requirements.txt'
$venv = Join-Path $ToolsDir "semgrep-$SemgrepVersion"
$semgrep = Join-Path $venv 'Scripts\semgrep.exe'
Set-QiSemgrepEnvironment

function Test-Semgrep {
    if (-not (Test-Path -LiteralPath $semgrep)) { return $false }
    $text = (Invoke-QiNative $semgrep @('--version', '--metrics=off')) -join ' '
    $LASTEXITCODE -eq 0 -and $text.Trim() -eq $SemgrepVersion
}

if (-not (Test-Semgrep)) {
    if (-not (Select-String -LiteralPath $requirements -SimpleMatch "semgrep==$SemgrepVersion \")) {
        throw "$requirements does not pin semgrep $SemgrepVersion"
    }
    $found = Get-Command $Python -ErrorAction SilentlyContinue
    if (-not $found) { throw "Python not found: $Python" }
    $info = (Invoke-QiNative $found.Source @('-c',
            'import sys, sysconfig; print(sys.version_info[0], sys.version_info[1], sysconfig.get_platform())')) -join ' '
    Assert-QiExitCode $found.Source
    $major, $minor, $platform = $info.Trim() -split ' '
    if ([int] $major -ne 3 -or [int] $minor -lt 12) {
        throw "$($found.Source) is Python $major.$minor; Semgrep $SemgrepVersion needs 3.12 or later"
    }
    # The interpreter's own build: platform.machine() names the host, ARM64 under emulation too.
    if ($platform -ne 'win-amd64') {
        throw "$($found.Source) is a $platform Python; Semgrep publishes Windows wheels for x64 only"
    }
    if (Test-Path -LiteralPath $venv) { Remove-Item -LiteralPath $venv -Recurse -Force }
    Invoke-QiNative $found.Source @('-m', 'venv', $venv) | Out-Host
    Assert-QiExitCode 'python -m venv'
    Invoke-QiNative (Join-Path $venv 'Scripts\python.exe') @('-m', 'pip', 'install', '--quiet',
        '--disable-pip-version-check', '--no-cache-dir', '--require-hashes', '--no-deps',
        '--only-binary=:all:', '-r', $requirements) | Out-Host
    Assert-QiExitCode 'pip install semgrep'
    if (-not (Test-Semgrep)) { throw "semgrep $SemgrepVersion does not run from $semgrep" }
}
$semgrep
