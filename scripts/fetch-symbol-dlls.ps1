<#
.SYNOPSIS
Stages dbghelp.dll, symsrv.dll and msdia140.dll, per architecture, for the build.
.DESCRIPTION
Reads third_party\symbol_dlls\pins.txt. When every file it pins is in the cache with its SHA-256,
nothing is downloaded. Otherwise downloads the pinned packages (NuGet, and the DIA SDK
from Visual Studio's download host), checks each package's SHA-256,
then each DLL's SHA-256 and Authenticode signature (valid, signed by Microsoft Corporation), and
moves the DLLs to <CacheDir>\<architecture>. A mismatch fails and stages nothing from that package.
Configure reads the cache at its default place (cmake\QiSymbolDlls.cmake).
.PARAMETER CacheDir
The cache. Default: build\symbol-dlls.
.PARAMETER Pins
The pin file. Default: third_party\symbol_dlls\pins.txt.
#>
[CmdletBinding()]
param([string] $CacheDir, [string] $Pins)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$repo = Split-Path -Parent $PSScriptRoot
if (-not $CacheDir) { $CacheDir = Join-Path $repo 'build\symbol-dlls' }
if (-not $Pins) { $Pins = Join-Path $repo 'third_party\symbol_dlls\pins.txt' }
# A full path: .NET resolves a relative one against the process folder, not the PowerShell location.
$CacheDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CacheDir)

function Get-Sha256([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Assert-Sha256([string] $Path, [string] $Expected, [string] $What) {
    $actual = Get-Sha256 $Path
    if ($actual -ne $Expected) { throw "$What SHA-256 is $actual, expected $Expected" }
}

# Fails unless the file carries a valid Authenticode signature of Microsoft Corporation.
function Assert-MicrosoftSignature([string] $Path, [string] $What) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ("$($signature.Status)" -ne 'Valid') {
        throw "$What signature is $($signature.Status): $($signature.StatusMessage)"
    }
    $subject = $signature.SignerCertificate.Subject
    if ($subject -notmatch '(^|, )O=Microsoft Corporation(,|$)') {
        throw "$What is signed by '$subject', not Microsoft Corporation"
    }
}

$packages = @()
$files = @()
foreach ($line in Get-Content -LiteralPath $Pins) {
    $fields = @($line.Trim() -split '\s+')
    if ($fields[0] -eq 'package') {
        $packages += [pscustomobject]@{ Id = $fields[1]; Version = $fields[2]; Sha256 = $fields[3]; Url = $fields[4] }
    } elseif ($fields[0] -eq 'file') {
        $files += [pscustomobject]@{
            Name = "$($fields[1]) $($fields[2])"; Package = $fields[3]; Entry = $fields[4]
            Sha256 = $fields[5]; Path = Join-Path (Join-Path $CacheDir $fields[1]) $fields[2]
        }
    }
}
if ($files.Count -eq 0) { throw "$Pins pins no file" }

$missing = @($files | Where-Object {
        -not (Test-Path -LiteralPath $_.Path) -or (Get-Sha256 $_.Path) -ne $_.Sha256
    })
if ($missing.Count -eq 0) {
    Write-Host "PASS symbol DLLs: $($files.Count) files in $CacheDir, nothing downloaded"
    exit 0
}

[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
# Invoke-WebRequest in Windows PowerShell 5.1 renders a progress bar per block: slow.
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$staging = Join-Path $CacheDir "staging-$PID"
New-Item -ItemType Directory -Force -Path $staging | Out-Null
try {
    foreach ($package in $packages) {
        $wanted = @($missing | Where-Object { $_.Package -eq $package.Id })
        if ($wanted.Count -eq 0) { continue }
        $name = "$($package.Id).$($package.Version).zip"
        $archive = Join-Path $staging $name
        Invoke-WebRequest -Uri $package.Url -OutFile $archive -UseBasicParsing
        Assert-Sha256 $archive $package.Sha256 $name
        $checked = @()
        $zip = [System.IO.Compression.ZipFile]::OpenRead($archive)
        try {
            foreach ($file in $wanted) {
                $entry = $zip.GetEntry($file.Entry)
                if (-not $entry) { throw "$name has no $($file.Entry)" }
                $staged = Join-Path $staging ($file.Name -replace ' ', '-')
                [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $staged, $true)
                Assert-Sha256 $staged $file.Sha256 $file.Name
                Assert-MicrosoftSignature $staged $file.Name
                $checked += [pscustomobject]@{ From = $staged; To = $file.Path }
            }
        } finally {
            $zip.Dispose()
        }
        foreach ($move in $checked) {
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $move.To) | Out-Null
            Move-Item -LiteralPath $move.From -Destination $move.To -Force
        }
    }
} finally {
    Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
}
foreach ($file in $files) {
    if (-not (Test-Path -LiteralPath $file.Path)) { throw "$($file.Name): $Pins pins no package for it" }
    Assert-Sha256 $file.Path $file.Sha256 $file.Path
}
Write-Host "PASS symbol DLLs: $($missing.Count) of $($files.Count) files downloaded to $CacheDir"
