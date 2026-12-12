# Shared by the gate and CI build scripts: the Visual Studio developer environments. Needs
# format-common.ps1.

$vsInstaller = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'

# The installation path of the newest Visual Studio or Build Tools with the x64 and ARM64 C++
# tools and their Spectre-mitigated libraries.
function Get-VsInstallPath {
    $vswhere = Join-Path $vsInstaller 'vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw "vswhere not found at $vswhere" }
    $path = Invoke-QiNative $vswhere @('-latest', '-products', '*', '-property',
        'installationPath', '-requires',
        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
        'Microsoft.VisualStudio.Component.VC.Tools.ARM64',
        'Microsoft.VisualStudio.Component.VC.Runtimes.x86.x64.Spectre',
        'Microsoft.VisualStudio.Component.VC.Runtimes.ARM64.Spectre')
    Assert-QiExitCode 'vswhere'
    if (-not $path) {
        throw 'no Visual Studio installation with the x64 and ARM64 C++ tools and Spectre libraries'
    }
    @($path)[0]
}

# The environment vcvarsall.bat sets for the target architecture (x64 or arm64, x64 host), as a
# name-to-value table; with the Spectre-mitigated libraries unless -Standard.
function Get-DevEnvironment([string] $VsPath, [string] $Arch, [switch] $Standard) {
    $vcvars = Join-Path $VsPath 'VC\Auxiliary\Build\vcvarsall.bat'
    $target = @{ x64 = 'amd64'; arm64 = 'amd64_arm64' }[$Arch]
    $spectre = if ($Standard) { '' } else { ' -vcvars_spectre_libs=spectre' }
    # vcvarsall.bat runs vswhere.exe from PATH.
    $env:PATH = "$vsInstaller;$env:PATH"
    # cmd.exe cannot start in a UNC working directory.
    Push-Location $env:SystemRoot
    try {
        $lines = Invoke-QiNative cmd.exe @('/d', '/c', "`"$vcvars`" $target$spectre >nul && set")
        Assert-QiExitCode 'vcvarsall.bat'
    } finally {
        Pop-Location
    }
    $table = @{}
    foreach ($line in $lines) {
        if ($line -match '^([^=]+)=(.*)$') { $table[$Matches[1]] = $Matches[2] }
    }
    if (-not $table.ContainsKey('VCToolsInstallDir')) {
        throw "vcvarsall.bat $target set no VC tools"
    }
    $table
}

# Replaces the process environment with the given table.
function Set-ProcessEnvironment([hashtable] $Table) {
    foreach ($name in @(Get-ChildItem env: | ForEach-Object { $_.Name })) {
        if (-not $Table.ContainsKey($name)) {
            [Environment]::SetEnvironmentVariable($name, $null, 'Process')
        }
    }
    foreach ($name in $Table.Keys) {
        [Environment]::SetEnvironmentVariable($name, $Table[$name], 'Process')
    }
}
