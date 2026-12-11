<#
.SYNOPSIS
Fails on a file under src, apps, test or fuzz whose extension is not on the allowlist.
.DESCRIPTION
The allowlist is cmake\cpp_extensions.txt without .ixx, and cmake\other_extensions.txt, compared
case-sensitively. A C++ file with another extension (x.hh, x.CPP) can still be included or
compiled, while clang-format, clang-tidy and the Semgrep rules skip it. Hidden files are
checked too.
.PARAMETER Root
The repository root. Default: the parent of this script's directory.
#>
[CmdletBinding()]
param([string] $Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$other = Join-Path $repo 'cmake\other_extensions.txt'
$allowed = @(@(Get-QiCppExtensions $repo | Where-Object { $_ -cne '.ixx' }) +
    @(Get-Content -LiteralPath $other | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^\.' }))
$rootItem = Get-Item -LiteralPath $Root -Force
$rootFull = $rootItem.FullName.TrimEnd('\') + '\'
$dirs = @('src', 'apps', 'test', 'fuzz') | ForEach-Object { Join-Path $rootItem.FullName $_ } |
    Where-Object { Test-Path -LiteralPath $_ }
$bad = @($dirs | ForEach-Object { Get-ChildItem -LiteralPath $_ -Recurse -File -Force } |
        Where-Object { $allowed -cnotcontains $_.Extension } |
        ForEach-Object { $_.FullName.Substring($rootFull.Length) -replace '\\', '/' } | Sort-Object)
if ($bad.Count -gt 0) {
    $bad | ForEach-Object { Write-Host "FAIL source extension: $_" }
    exit 1
}
Write-Host "PASS check-source-extensions: $($allowed -join ' ')"
