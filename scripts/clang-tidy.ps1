<#
.SYNOPSIS
Runs clang-tidy over every QInternals C++ source in a build directory's compile database.
.DESCRIPTION
The checks are in .clang-tidy; every finding is an error. Sources under src, apps, test and
fuzz with an extension in cmake\cpp_extensions.txt (exact case) are checked, except
test\planted. Runs in the developer environment of the build directory (clang-tidy reads the
MSVC headers from INCLUDE). The compile commands are copied to
<BuildDir>\clang-tidy with /std:c++23 replaced by /clang:-std=c++23, so clang-tidy parses
C++23 whatever its cl driver accepts.
.PARAMETER BuildDir
A configured build directory with compile_commands.json (CMAKE_EXPORT_COMPILE_COMMANDS).
.PARAMETER ClangTidy
The clang-tidy executable; it must report 22.1.8. Default: clang-tidy on PATH.
#>
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $BuildDir, [string] $ClangTidy = 'clang-tidy')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$exe = Resolve-QiTool $ClangTidy 'clang-tidy' $QiClangTidyVersion
$database = Join-Path $BuildDir 'compile_commands.json'
if (-not (Test-Path -LiteralPath $database)) { throw "$database not found: configure first" }

$root = [System.IO.Path]::GetFullPath($repo).TrimEnd('\') + '\'
$extensions = Get-QiCppExtensions $repo
# Windows PowerShell 5.1 emits a JSON array as one object; assigning it first enumerates it.
$all = Get-Content -Raw -LiteralPath $database | ConvertFrom-Json
$entries = @($all | Where-Object {
        $file = [System.IO.Path]::GetFullPath($_.file)
        if (-not $file.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
            return $false
        }
        $relative = $file.Substring($root.Length)
        $relative -match '^(src|apps|test|fuzz)\\' -and $relative -notmatch '^test\\planted\\' -and
        $extensions -ccontains [System.IO.Path]::GetExtension($relative)
    })
if ($entries.Count -eq 0) { throw "no QInternals sources in $database" }
foreach ($entry in $entries) {
    $entry.command = $entry.command -replace '[/-]std:c\+\+23\b', '/clang:-std=c++23'
    # Flags dropped by name: /analyze and /analyze:* (MSVC code analysis), /Qspectre and
    # /external:anglebrackets (unused argument errors), and /GL (link-time code generation, in a
    # Release database only). Nothing else.
    $entry.command = $entry.command -replace '\s[/-]analyze(:\S*)?(?=\s|$)', ''
    $entry.command = $entry.command -replace '\s[/-](Qspectre|external:anglebrackets|GL)(?=\s|$)', ''
}
$tidyDir = Join-Path $BuildDir 'clang-tidy'
New-Item -ItemType Directory -Force -Path $tidyDir | Out-Null
# UTF-8 without a byte order mark; Set-Content in Windows PowerShell 5.1 adds one.
[System.IO.File]::WriteAllText((Join-Path $tidyDir 'compile_commands.json'),
    (ConvertTo-Json -InputObject $entries -Depth 4), (New-Object System.Text.UTF8Encoding $false))

$failed = @()
foreach ($entry in $entries) {
    $file = [System.IO.Path]::GetFullPath($entry.file)
    Invoke-QiNative $exe @('-p', $tidyDir, '--quiet', $file) | Out-Host
    if ($LASTEXITCODE -ne 0) { $failed += $file.Substring($root.Length) }
}
if ($failed.Count -gt 0) {
    Write-Host "FAIL clang-tidy: findings in $($failed.Count) of $($entries.Count) sources:"
    $failed | ForEach-Object { Write-Host "  $_" }
    exit 1
}
Write-Host "PASS clang-tidy: $($entries.Count) sources"
