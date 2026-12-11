<#
.SYNOPSIS
Runs BinSkim on the given executables and fails on any error or warning.
.DESCRIPTION
Fetches the pinned Microsoft.CodeAnalysis.BinSkim NuGet package into ToolsDir once, checks its
SHA-256 and extracts tools\win-x64 only. BinSkim reads each executable's PDB from beside it
and runs with telemetry off. The SARIF log goes to OutDir\binskim.sarif. Error and warning
results, and error and warning tool execution and configuration notifications (a rule that could
not run, such as a missing PDB, or one the configuration turned off), fail the check.
.PARAMETER ToolsDir
Directory for the package, binskim-<version> inside it.
.PARAMETER Target
The executables to analyze: every argument after the named ones.
.PARAMETER OutDir
Directory for the SARIF log.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $ToolsDir,
    [Parameter(Mandatory)] [string] $OutDir,
    [Parameter(Mandatory, ValueFromRemainingArguments)] [string[]] $Target)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$BinSkimVersion = '4.4.9.14'
$BinSkimSha256 = 'EA2F48ED02E6D7FF569614D0895B80C2669FBC261C8B386639DE551AF049BCF4'
$id = 'microsoft.codeanalysis.binskim'
$url = "https://api.nuget.org/v3-flatcontainer/$id/$BinSkimVersion/$id.$BinSkimVersion.nupkg"

$binskimDir = Join-Path $ToolsDir "binskim-$BinSkimVersion"
$exe = Join-Path $binskimDir 'tools\win-x64\BinSkim.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    if (Test-Path -LiteralPath $binskimDir) { Remove-Item -LiteralPath $binskimDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $binskimDir | Out-Null
    $package = Join-Path $binskimDir 'binskim.nupkg'
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    # Invoke-WebRequest in Windows PowerShell 5.1 renders a progress bar per block: slow.
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -Uri $url -OutFile $package -UseBasicParsing
    $actual = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash
    if ($actual -ne $BinSkimSha256) {
        Remove-Item -LiteralPath $package -Force
        throw "BinSkim $BinSkimVersion package SHA-256 is $actual, expected $BinSkimSha256"
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($package)
    try {
        foreach ($entry in $zip.Entries) {
            if (-not $entry.FullName.StartsWith('tools/win-x64/') -or $entry.Name -eq '') { continue }
            $path = Join-Path $binskimDir ($entry.FullName -replace '/', '\')
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $path, $true)
        }
    } finally {
        $zip.Dispose()
    }
    Remove-Item -LiteralPath $package -Force
    if (-not (Test-Path -LiteralPath $exe)) { throw "the BinSkim package has no tools\win-x64\BinSkim.exe" }
}

foreach ($file in $Target) {
    if (-not (Test-Path -LiteralPath $file)) { throw "$file not found: build it first" }
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$sarif = Join-Path $OutDir 'binskim.sarif'
# Symbols from the executables' own directories only: no symbol server.
$symbols = (@($Target | ForEach-Object { Split-Path -Parent ([System.IO.Path]::GetFullPath($_)) }) |
        Sort-Object -Unique) -join ';'
$arguments = @('analyze') + @($Target) + @('--output', $sarif, '--log', 'ForceOverwrite',
    '--level', 'Error;Warning', '--kind', 'Fail', '--sympath', $symbols,
    '--local-symbol-directories', $symbols, '--disable-telemetry')
Invoke-QiNative $exe $arguments | Out-Host
$code = $LASTEXITCODE
if (-not (Test-Path -LiteralPath $sarif)) { throw "BinSkim exited $code and wrote no $sarif" }

# A SARIF property, or $null when absent (StrictMode throws on a missing property).
function Get-Property($Object, [string] $Name) {
    if ($null -eq $Object) { return $null }
    $property = $Object.PSObject.Properties[$Name]
    if ($property) { $property.Value } else { $null }
}

$log = Get-Content -Raw -LiteralPath $sarif | ConvertFrom-Json
$failing = 'error', 'warning'
$errors = @()
foreach ($run in @(Get-Property $log 'runs')) {
    foreach ($result in @(Get-Property $run 'results')) {
        if ($null -eq $result) { continue }
        $level = Get-Property $result 'level'
        if (-not $level) { $level = 'warning' }
        $where = @(@(Get-Property $result 'locations') | Where-Object { $_ } | ForEach-Object {
                Get-Property (Get-Property (Get-Property $_ 'physicalLocation') 'artifactLocation') 'uri'
            }) -join ', '
        $message = Get-Property $result 'message'
        $text = Get-Property $message 'text'
        if (-not $text) {
            $text = "$(Get-Property $message 'id') $(@(Get-Property $message 'arguments') -join ', ')"
        }
        $line = "$(Get-Property $result 'ruleId') $level $where`: $text"
        if ($failing -contains $level) { $errors += $line } else { Write-Host "BinSkim $line" }
    }
    foreach ($invocation in @(Get-Property $run 'invocations')) {
        foreach ($kind in 'toolExecutionNotifications', 'toolConfigurationNotifications') {
            foreach ($note in @(Get-Property $invocation $kind)) {
                $level = Get-Property $note 'level'
                if ($null -ne $note -and $failing -contains $level) {
                    $errors += "$kind $level`: $(Get-Property (Get-Property $note 'message') 'text')"
                }
            }
        }
    }
}
if ($errors.Count -gt 0) {
    $errors | ForEach-Object { Write-Host "FAIL BinSkim $_" }
    exit 1
}
if ($code -ne 0) { throw "BinSkim exited $code with no error or warning result; read $sarif" }
Write-Host "PASS BinSkim $BinSkimVersion`: $($Target.Count) executables, no errors or warnings"
