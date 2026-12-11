<#
.SYNOPSIS
Fails on a .clang-format, _clang-format or .clang-tidy file anywhere but the repository root.
.DESCRIPTION
clang-format and clang-tidy read the configuration file nearest to each source, so a nested file
replaces the root's checks for its subtree (DisableFormat: true, Checks: '-*'). The build output
directories build and out are not searched.
.PARAMETER Root
The repository root. Default: the parent of this script's directory.
#>
[CmdletBinding()]
param([string] $Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$names = '.clang-format', '_clang-format', '.clang-tidy'
$rootItem = Get-Item -LiteralPath $Root
$rootFull = $rootItem.FullName.TrimEnd('\') + '\'
$dirs = @(Get-ChildItem -LiteralPath $rootItem.FullName -Directory -Force |
        Where-Object { @('build', 'out', '.git') -notcontains $_.Name })
$nested = @($dirs | ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Recurse -File -Force } |
        Where-Object { $names -contains $_.Name } |
        ForEach-Object { $_.FullName.Substring($rootFull.Length) -replace '\\', '/' } | Sort-Object)
if ($nested.Count -gt 0) {
    $nested | ForEach-Object { Write-Host "FAIL nested tool configuration: $_" }
    exit 1
}
Write-Host 'PASS check-tool-config: clang-format and clang-tidy configuration at the root only'
