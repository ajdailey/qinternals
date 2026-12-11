<#
.SYNOPSIS
Runs the Semgrep rules' own tests, then scans the sources with them.
.DESCRIPTION
Each rule in .semgrep is tested on its own: the rule and its test file (<rule>.cpp or
<rule>.cmake) are copied to a fresh directory under build\semgrep-tests and semgrep --test runs
there, one rule after another. Semgrep rewrites its settings file whenever it starts, and the
parallel workers of a multi-rule --test run raced on that file on Windows. The check fails
unless every rule has one test file and every run passes. Every regex rule that lists C++ files
in paths.include must list exactly the extensions in cmake\cpp_extensions.txt. The scan covers
the files under src, apps, test, fuzz and cmake (hidden files included), CMakeLists.txt and
CMakePresets.json, given one by one as forward-slash paths, minus the .semgrepignore
directories (third_party, build output, test\planted), with --disable-nosem. Any finding, a
nonzero exit or a Semgrep error (a file it cannot parse) fails the check.
.PARAMETER Semgrep
semgrep.exe, as install-semgrep.ps1 prints it.
#>
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $Semgrep)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$repo = Split-Path -Parent $PSScriptRoot
Set-QiSemgrepEnvironment
$ruleDir = Join-Path $repo '.semgrep'
$rules = @(Get-ChildItem -Path $ruleDir -Filter *.yaml -File -Force | Sort-Object Name)
$testRoot = Join-Path $repo 'build\semgrep-tests'

$passed = 0
foreach ($rule in $rules) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($rule.Name)
    $tests = @(Get-ChildItem -Path $ruleDir -File -Force |
            Where-Object { $_.BaseName -eq $name -and $_.Extension -ne '.yaml' })
    if ($tests.Count -ne 1) { throw "rule $name has $($tests.Count) test files, not 1" }
    $dir = Join-Path $testRoot $name
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Copy-Item -Path $rule.FullName, $tests[0].FullName -Destination $dir
    Push-Location $dir
    try {
        $text = (Invoke-QiNative $Semgrep @('--test', '--metrics=off', '.')) -join "`n"
        $code = $LASTEXITCODE
    } finally {
        Pop-Location
    }
    Write-Host $text
    if ($code -ne 0) { throw "semgrep --test exited $code for rule $name" }
    if ($text -notmatch '1/1: .*All tests passed') { throw "semgrep --test did not pass rule $name" }
    $passed++
}
if ($passed -ne $rules.Count) {
    throw "semgrep --test passed $passed of $($rules.Count) rules"
}

# The include globs of the regex rules that cover C++ files match the shared extension list.
$expected = (@(Get-QiCppExtensions $repo | ForEach-Object { "*$_" }) | Sort-Object) -join ' '
foreach ($rule in $rules) {
    $text = Get-Content -Raw -LiteralPath $rule.FullName
    if ($text -notmatch 'languages:\s*\[regex\]') { continue }
    $globs = @([regex]::Matches($text, '(?m)^\s*-\s*"(\*\.[^"/]+)"\s*$') |
            ForEach-Object { $_.Groups[1].Value } | Where-Object { $_ -ne '*.cmake' })
    if ($globs -notcontains '*.cpp') { continue }
    $actual = ($globs | Sort-Object) -join ' '
    if ($actual -ne $expected) {
        throw "rule $($rule.BaseName) includes '$actual'; cmake\cpp_extensions.txt lists '$expected'"
    }
}

# Explicit forward-slash file targets: only those make the rules' path filters apply on Windows
# (Get-QiSemgrepTargets), in chunks for the command line.
$chunks = Get-QiSemgrepTargets $repo @('src', 'apps', 'test', 'fuzz', 'cmake', 'CMakeLists.txt',
    'CMakePresets.json')
if ($chunks.Count -eq 0) { throw 'no files to scan' }
$log = Join-Path $repo 'build\semgrep\scan.json'
Push-Location $repo
try {
    foreach ($chunk in $chunks) {
        if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
        Invoke-QiNative $Semgrep (@('scan', '--metrics=off', '--config', '.semgrep', '--error',
                '--no-git-ignore', '--disable-nosem', "--json-output=$log") + $chunk) | Out-Host
        $code = $LASTEXITCODE
        if (-not (Test-Path -LiteralPath $log)) { throw "semgrep scan exited $code and wrote no $log" }
        Assert-QiSemgrepClean $code (Get-Content -Raw -LiteralPath $log) 'semgrep scan' | Out-Null
    }
} finally {
    Pop-Location
}
Write-Host "PASS semgrep: $($rules.Count) rules tested one at a time, no findings"
