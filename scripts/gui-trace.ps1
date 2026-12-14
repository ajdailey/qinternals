<#
.SYNOPSIS
Records the GUI lane's WPR trace and checks the lane's stalls and GDI drifts against it.
.DESCRIPTION
Start: wpr -start CPU -start GeneralProfile -start DesktopComposition -start
qi-gdi.wprp!QiGdi (Win32k GDI handle events with stacks) -filemode, recording in TraceDir. Exits
1 when wpr does not start (another WPR session runs, or the shell is not elevated); the gate
then runs the lane untraced.

Stop: wpr -stop TraceDir\gui.etl. Writes the dropped-event count wpr reports ("This trace has
dropped N events"; 0 when it reports none) to TraceDir\dropped.txt and prints it.

Check: runs gui_stalls_test.py and gui_stalls_chain_test.py, then gui_stalls.py over
TraceDir\stalls.txt, the file the GUI tests write under QI_GUI_STALLS. gui_stalls.py dumps the
spans of each stall and GDI drift (xperf dumper, symbols from SymbolPath and the Microsoft symbol
server, cached in TraceDir\..\symbols), prints a line per dump, subtracts each stall's GPU waits,
including the parts of other waits counted by their readier (a stall still over 100 ms fails),
lists the GDI objects whose ownership changed in each drift's span and prints the dropped-event
count. A pass with no drift and no stall passing only through readier-counted waits deletes the
trace, the process list and the dumps; otherwise they are kept and their folder printed.
.PARAMETER Action
Start, Stop or Check.
.PARAMETER TraceDir
The trace's folder: the .etl, the stall file and the dumps. Under QI_TRACE_DIR, never the
system drive by default.
.PARAMETER Python
Python 3.12 or later, for Check.
.PARAMETER SymbolPath
The folders holding the GUI test executables' PDBs, separated by ';', for Check.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateSet('Start', 'Stop', 'Check')] [string] $Action,
    [Parameter(Mandatory)] [string] $TraceDir,
    [string] $Python = 'python',
    [string] $SymbolPath = '')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'format-common.ps1')

$etl = Join-Path $TraceDir 'gui.etl'
$stalls = Join-Path $TraceDir 'stalls.txt'

switch ($Action) {
    'Start' {
        New-Item -ItemType Directory -Force -Path $TraceDir | Out-Null
        $gdi = (Join-Path $PSScriptRoot 'qi-gdi.wprp') + '!QiGdi'
        Invoke-QiNative wpr @('-start', 'CPU', '-start', 'GeneralProfile', '-start',
            'DesktopComposition', '-start', $gdi, '-filemode', '-recordtempto', $TraceDir) |
            Out-Host
        if ($LASTEXITCODE -ne 0) {
            Write-Host "wpr -start exited $LASTEXITCODE"
            exit 1
        }
        Write-Host "WPR recording in $TraceDir"
    }
    'Stop' {
        $lines = @(Invoke-QiNative wpr @('-stop', $etl))
        $code = $LASTEXITCODE
        $lines | Out-Host
        if ($code -ne 0) { throw "wpr -stop exited $code" }
        $dropped = 0
        foreach ($line in $lines) {
            if ("$line" -match 'has dropped (\d+) events') { $dropped = [long] $Matches[1] }
        }
        Set-Content -Encoding Ascii -LiteralPath (Join-Path $TraceDir 'dropped.txt') -Value $dropped
        Write-Host "dropped events: $dropped"
        Write-Host ('trace {0}: {1:N0} MB' -f $etl, ((Get-Item -LiteralPath $etl).Length / 1MB))
    }
    'Check' {
        foreach ($test in 'gui_stalls_test.py', 'gui_stalls_chain_test.py') {
            Invoke-QiNative $Python @('-B', (Join-Path $PSScriptRoot $test)) | Out-Host
            Assert-QiExitCode $test
        }
        $xperf = Join-Path ${env:ProgramFiles(x86)} `
            'Windows Kits\10\Windows Performance Toolkit\xperf.exe'
        if (-not (Test-Path -LiteralPath $xperf)) {
            $found = Get-Command xperf -ErrorAction SilentlyContinue
            $xperf = if ($found) { $found.Source } else { 'xperf' }
        }
        $cache = Join-Path (Split-Path -Parent $TraceDir) 'symbols'
        $env:_NT_SYMBOL_PATH = "$SymbolPath;srv*$cache*https://msdl.microsoft.com/download/symbols"
        if (-not (Test-Path -LiteralPath $stalls)) {
            New-Item -ItemType File -Path $stalls | Out-Null
        }
        $arguments = @('-B', (Join-Path $PSScriptRoot 'gui_stalls.py'), '--stalls', $stalls,
            '--etl', $etl, '--xperf', $xperf, '--work', $TraceDir)
        $droppedFile = Join-Path $TraceDir 'dropped.txt'
        if (Test-Path -LiteralPath $droppedFile) {
            $arguments += @('--dropped', (Get-Content -LiteralPath $droppedFile -TotalCount 1).Trim())
        }
        Invoke-QiNative $Python $arguments | Tee-Object -Variable output | Out-Host
        $code = $LASTEXITCODE
        $drift = Select-String -LiteralPath $stalls -Pattern '^gdi\t' -Quiet
        $chained = @($output) -match ', [1-9]\d* only through chained waits;'
        if ($code -ne 0 -or $drift -or $chained) {
            Write-Host "trace, stall file and dumps kept in $TraceDir"
            exit $code
        }
        Get-ChildItem -LiteralPath $TraceDir -File |
            Where-Object {
                $_.Name -in 'gui.etl', 'processes.txt', 'dropped.txt' -or $_.Name -like 'dump_*'
            } |
            Remove-Item -Force
        Write-Host "trace and dumps deleted from $TraceDir"
    }
}
