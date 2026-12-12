# Shared by the build and gate scripts: the native command runner, tool version checks and the
# C++ sources clang-format covers.

$QiClangFormatVersion = '22.1.8'
$QiClangTidyVersion = '22.1.8'

# The path of a native command; throws when it is not found. Under ErrorActionPreference
# 'Continue' a missing command only writes an error, and $LASTEXITCODE keeps the previous command's
# value, so the runners resolve the command first.
function Resolve-QiCommand([string] $Command) {
    $found = @(Get-Command $Command -CommandType Application -ErrorAction SilentlyContinue)
    if ($found.Count -eq 0) { throw "command not found: $Command" }
    $found[0].Source
}

# Runs a native command and returns its stdout lines; stderr lines go to the host as text. The
# command runs under ErrorActionPreference 'Continue': under 'Stop', PowerShell 5.1 turns
# redirected native stderr into a terminating error. The caller checks $LASTEXITCODE.
function Invoke-QiNative([string] $Command, [string[]] $Arguments) {
    $path = Resolve-QiCommand $Command
    $ErrorActionPreference = 'Continue'
    & $path @Arguments 2>&1 | ForEach-Object {
        if ($_ -is [System.Management.Automation.ErrorRecord]) {
            Write-Host $_.ToString()
        } else {
            $_
        }
    }
}

# Throws unless the last native command exited 0.
function Assert-QiExitCode([string] $What = 'command') {
    if ($LASTEXITCODE -ne 0) { throw "$What exited $LASTEXITCODE" }
}

# The C++ source extensions in cmake\cpp_extensions.txt, such as '.cpp'. The format and clang-tidy
# checks, the target helpers and the Semgrep regex rules use this one list.
function Get-QiCppExtensions([string] $Repo) {
    $list = Join-Path $Repo 'cmake\cpp_extensions.txt'
    $extensions = @(Get-Content -LiteralPath $list | ForEach-Object { $_.Trim() } |
            Where-Object { $_ -match '^\.' })
    if ($extensions.Count -eq 0) { throw "no extensions in $list" }
    $extensions
}

# Every C++ source under src, apps, test and fuzz, hidden files included, except the byte-exact
# test\fixtures. Extensions compare case-sensitively, as the target helpers and the Semgrep
# include globs do.
function Get-QiCppSources([string] $Repo) {
    $dirs = @('src', 'apps', 'test', 'fuzz') | ForEach-Object { Join-Path $Repo $_ } |
        Where-Object { Test-Path $_ }
    if (-not $dirs) { return @() }
    $extensions = Get-QiCppExtensions $Repo
    @(Get-ChildItem -Path $dirs -Recurse -File -Force |
        Where-Object { $extensions -ccontains $_.Extension } |
        Where-Object { $_.FullName -notmatch '[\\/]test[\\/]fixtures[\\/]' } |
        ForEach-Object { $_.FullName })
}

# Returns the path of an LLVM tool; throws unless its --version reports $Version.
function Resolve-QiTool([string] $Command, [string] $Name, [string] $Version) {
    $found = Get-Command $Command -ErrorAction SilentlyContinue
    if (-not $found) { throw "$Name not found: $Command" }
    $text = (Invoke-QiNative $found.Source @('--version')) -join ' '
    if ($text -notmatch 'version (\d+\.\d+\.\d+)') {
        throw "cannot read the $Name version from: $text"
    }
    if ($Matches[1] -ne $Version) {
        throw "$Name $($Matches[1]) at $($found.Source); $Version is required"
    }
    $found.Source
}

# Returns the clang-format command path; throws unless it reports $QiClangFormatVersion.
function Resolve-QiClangFormat([string] $ClangFormat) {
    Resolve-QiTool $ClangFormat 'clang-format' $QiClangFormatVersion
}

# Runs clang-format with the given options over the files in batches that fit a command line.
# Returns $true when every run exits 0.
function Invoke-QiClangFormat([string] $Exe, [string[]] $Options, [string[]] $Files) {
    $ok = $true
    for ($i = 0; $i -lt $Files.Count; $i += 50) {
        $last = [Math]::Min($i + 49, $Files.Count - 1)
        Invoke-QiNative $Exe (@($Options) + @($Files[$i..$last])) | Out-Host
        if ($LASTEXITCODE -ne 0) { $ok = $false }
    }
    $ok
}

# Runs another script in this directory in a child PowerShell and returns its output lines; the
# caller checks $LASTEXITCODE. A script's exit, StrictMode and variables stay in the child.
function Invoke-QiScript([string] $Script, [string[]] $Arguments) {
    $shell = (Get-Process -Id $PID).Path
    $path = Join-Path $PSScriptRoot $Script
    Invoke-QiNative $shell (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $path) +
        @($Arguments))
}

# Semgrep makes no network connection: no version check and no metrics. UTF-8 output, which
# Windows code pages cannot always encode.
function Set-QiSemgrepEnvironment {
    $env:SEMGREP_ENABLE_VERSION_CHECK = '0'
    $env:SEMGREP_SEND_METRICS = 'off'
    # Semgrep rewrites its settings file at every start: keep it in the build tree, not the user
    # profile.
    $settings = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\semgrep\settings.yml'
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $settings) | Out-Null
    $env:SEMGREP_SETTINGS_FILE = $settings
    $env:PYTHONUTF8 = '1'
    $env:PYTHONIOENCODING = 'utf-8'
}

# Semgrep on Windows matches rule paths (include and exclude) only against explicit file targets
# given as forward-slash relative paths; with directory targets the rules' directory filters do
# not apply (b2/raw/semgrep_paths.txt). Explicit targets bypass .semgrepignore, so its directory
# entries are applied here. Hidden files are targets too: a file copied from a share can be hidden,
# and CMake still compiles it. Returns the targets in chunks that keep each command line short.
function Get-QiSemgrepTargets([string] $Root, [string[]] $Entries) {
    $ignoreFile = Join-Path $Root '.semgrepignore'
    $ignored = @()
    if (Test-Path -LiteralPath $ignoreFile) {
        foreach ($line in Get-Content -LiteralPath $ignoreFile) {
            $entry = $line.Trim()
            if (-not $entry -or $entry.StartsWith('#')) { continue }
            if ($entry -notmatch '^[A-Za-z0-9_.\-]+(/[A-Za-z0-9_.\-]+)*/$') {
                throw ".semgrepignore pattern '$entry' is not a directory entry this script applies"
            }
            $ignored += $entry
        }
    }
    # The root's FullName from the same enumeration as the files, so a short (8.3) path segment
    # stays in the same form in both.
    $rootItem = Get-Item -LiteralPath $Root -Force
    $rootFull = $rootItem.FullName.TrimEnd('\') + '\'
    $files = foreach ($name in $Entries) {
        $path = Join-Path $rootItem.FullName $name
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            Get-Item -LiteralPath $path -Force
        } elseif (Test-Path -LiteralPath $path -PathType Container) {
            Get-ChildItem -LiteralPath $path -Recurse -File -Force
        }
    }
    $targets = @($files | ForEach-Object { $_.FullName.Substring($rootFull.Length) -replace '\\', '/' } |
            Where-Object {
                $relative = $_
                -not ($ignored | Where-Object { $relative.StartsWith($_, [System.StringComparison]::OrdinalIgnoreCase) })
            } | Sort-Object)
    $chunks = @()
    $chunk = @()
    $length = 0
    foreach ($target in $targets) {
        if ($chunk.Count -gt 0 -and $length + $target.Length + 3 -gt 8000) {
            $chunks += , $chunk
            $chunk = @()
            $length = 0
        }
        $chunk += $target
        $length += $target.Length + 3
    }
    if ($chunk.Count -gt 0) { $chunks += , $chunk }
    , $chunks
}

# Throws when Semgrep exited nonzero or its JSON log lists an error. A target Semgrep cannot
# parse is a warning-level error with exit code 0, and the rules then miss that file.
function Assert-QiSemgrepClean([int] $ExitCode, [string] $JsonText, [string] $What) {
    if ($ExitCode -ne 0) { throw "$What`: semgrep exited $ExitCode" }
    $log = $JsonText | ConvertFrom-Json
    $errors = @($log.errors)
    if ($errors.Count -gt 0) {
        $text = @($errors | ForEach-Object {
                $path = if ($_.PSObject.Properties['path']) { $_.path } else { '' }
                # A parse error's type is an array: its name, then the spans the message lists.
                "$($_.level) $(@($_.type)[0]) $path`: $($_.message)"
            }) -join "`n  "
        throw "$What`: semgrep reported $($errors.Count) errors:`n  $text"
    }
    $log
}
