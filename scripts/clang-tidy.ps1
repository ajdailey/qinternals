<#
.SYNOPSIS
Runs clang-tidy over every QInternals C++ source in a build directory's compile database.
.DESCRIPTION
The checks are in .clang-tidy; every finding is an error. Sources under src, apps, test and
fuzz with an extension in cmake\cpp_extensions.txt (exact case) are checked, except
test\planted. Runs in the developer environment of the build directory (clang-tidy reads the
MSVC headers from INCLUDE). The compile commands are copied to
<BuildDir>\clang-tidy with /std:c++23 replaced by /clang:-std=c++23, so clang-tidy parses
C++23 whatever its cl driver accepts. clang-tidy parses for the -Arch target triple, so every
host checks the same _M_X64 or _M_ARM64 code; without one it takes the host's.
.PARAMETER BuildDir
A configured build directory with compile_commands.json (CMAKE_EXPORT_COMPILE_COMMANDS).
.PARAMETER Arch
The build directory's target: x64 or arm64.
.PARAMETER Jobs
The number of clang-tidy processes run at once. Default: the processor count.
.PARAMETER ClangTidy
The clang-tidy executable; it must report 22.1.8. Default: clang-tidy on PATH.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $BuildDir,
    [Parameter(Mandatory)] [ValidateSet('x64', 'arm64')] [string] $Arch,
    [string] $ClangTidy = 'clang-tidy',
    [ValidateRange(1, 256)] [int] $Jobs = [Environment]::ProcessorCount)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
$exe = Resolve-QiTool $ClangTidy 'clang-tidy' $QiClangTidyVersion
$triple = @{ x64 = 'x86_64-pc-windows-msvc'; arm64 = 'aarch64-pc-windows-msvc' }[$Arch]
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

# Background job i of N checks sources i, i+N, i+2N and so on; the output prints in source order once
# every job has ended. A job is a child process, so it inherits the developer environment.
$files = @($entries | ForEach-Object { [System.IO.Path]::GetFullPath($_.file) })
$check = {
    param([string] $Exe, [string] $TidyDir, [string] $Triple, [string[]] $Files)
    $ErrorActionPreference = 'Continue'
    foreach ($file in $Files) {
        $output = @(& $Exe -p $TidyDir "--extra-arg=--target=$Triple" --quiet $file 2>&1 |
                ForEach-Object { "$_" })
        [pscustomobject]@{ File = $file; Code = $LASTEXITCODE; Output = $output }
    }
}
$count = [Math]::Min($Jobs, $files.Count)
$started = for ($i = 0; $i -lt $count; $i++) {
    $share = @(for ($k = $i; $k -lt $files.Count; $k += $count) { $files[$k] })
    Start-Job -ScriptBlock $check -ArgumentList $exe, $tidyDir, $triple, $share
}
$results = @{}
$started | Receive-Job -Wait -AutoRemoveJob | ForEach-Object { $results[$_.File] = $_ }
$failed = @()
foreach ($file in $files) {
    if (-not $results.ContainsKey($file)) { throw "no clang-tidy result for $file" }
    $result = $results[$file]
    $result.Output | Out-Host
    if ($result.Code -ne 0) { $failed += $file.Substring($root.Length) }
}
if ($failed.Count -gt 0) {
    Write-Host "FAIL clang-tidy ${Arch}: findings in $($failed.Count) of $($entries.Count) sources:"
    $failed | ForEach-Object { Write-Host "  $_" }
    exit 1
}
Write-Host "PASS clang-tidy ${Arch}: $($entries.Count) sources"
