# Dot-sourced by gate.ps1: keeps the display on for the GUI lane. With the display off, the GPU
# adapter powers down between paints, and a paint that wakes it holds the UI thread for about half
# a second. No power setting changes; the request ends with the thread that made it at the latest.

$script:QiEsDisplayRequired = [uint32]2
$script:QiEsContinuous = [uint32]2147483648

function Set-QiExecutionState([uint32] $State) {
    if (-not ('QiGate.Power' -as [type])) {
        Add-Type -Namespace 'QiGate' -Name 'Power' -MemberDefinition @'
[DllImport("kernel32.dll")]
public static extern uint SetThreadExecutionState(uint esFlags);
'@
    }
    if ([QiGate.Power]::SetThreadExecutionState($State) -eq 0) {
        throw "SetThreadExecutionState(0x$($State.ToString('x'))) failed"
    }
}

# Turns the display on and holds it on. Call Stop-QiDisplayHold on the same thread.
function Start-QiDisplayHold {
    # The continuous request alone holds a display that is on and does not wake one that is off.
    Set-QiExecutionState $script:QiEsDisplayRequired
    Set-QiExecutionState ($script:QiEsContinuous -bor $script:QiEsDisplayRequired)
}

function Stop-QiDisplayHold {
    Set-QiExecutionState $script:QiEsContinuous
}
