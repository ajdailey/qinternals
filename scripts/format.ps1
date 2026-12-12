<#
.SYNOPSIS
Formats every C++ source under src, apps, test and fuzz in place with clang-format 22.1.8.
.PARAMETER ClangFormat
The clang-format executable. Default: clang-format on PATH.
#>
[CmdletBinding()]
param([string] $ClangFormat = 'clang-format')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$exe = Resolve-QiClangFormat $ClangFormat
$files = @(Get-QiCppSources $repo)
if ($files.Count -eq 0) { exit 0 }
if (-not (Invoke-QiClangFormat $exe @('-i', '--style=file') $files)) { exit 1 }
"formatted $($files.Count) files"
