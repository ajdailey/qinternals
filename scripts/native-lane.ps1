<#
.SYNOPSIS
The native-access lane: one transient Hyper-V VM of the rotation, the native-access and admin
tests in it, then the VM removed.
.DESCRIPTION
Runs one VM of the rotation qi-w10, qi-s2022, qi-w11 (Windows 10 22H2, Server 2022, Windows 11
LTSC 2024), in these steps:

  media     SHA-256 of -Iso checked against -IsoSha256, and the test executables present in
            -Bin, before an existing VM is removed
  build     Gen 2 VM, Secure Boot, 4 GB static memory, 2 vCPU, 60 GB dynamic VHDX, vTPM for
            qi-w11, no network adapter. qi-s2022 and qi-w11 install unattended from the ISO (an
            answer-file DVD); qi-w10 is applied offline (multi-edition media stop unattended
            Setup without a product key). Ends when PowerShell Direct answers as -Credential
  test      qi_native_native_access_test.exe, qi_native_admin_test.exe and qi_etw_admin_test.exe
            (ClassicLayoutsAdminTest only) copied in over PowerShell Direct and run as
            -Credential (elevated) with --gtest_repeat=3, then
            ProbesBuildTest.* as -StandardCredential over PowerShell Direct; a refused standard
            session fails the run. Each run is killed after -TestMinutes. Each guest call after
            the sessions open, the copy included, has a time limit; on expiry the VM is turned
            off. Not bounded: opening and closing a session, and the PowerShell Direct probe of
            the build step.
            The guest's OS version, build, UBR, product name, the executables' SHA-256 and each
            output go to <Results>\<build>.<UBR>\ (-2, -3 ... appended when the folder exists);
            the elevated outputs are written before the standard-user run starts
  remove    on every exit path after the build starts: the VM stopped and removed, then its
            folder and every disk and checkpoint file Hyper-V reports for it deleted; then
            -VmRoot and its drive's free space listed into the results. When another VM uses
            one of those files or a path under the folder, nothing is removed

A failing test is a result: the script exits 0 when every output holds one GoogleTest summary
per iteration and the VM and its files are gone, 1 otherwise. The run fails on an output without
its summaries (a timeout, a crash, an executable that never started), a failed guest call (the
outputs written before it stay), a non-elevated -Credential session, a logman query whose last
try exits nonzero, a logman listing without its header line, or a QInternals ETW session left
after the tests. Each run that starts a build
appends "<UTC> <vm> <build>.<UBR> <exit> <minutes>" to <Results>\rotation.txt; a refused run
leaves it unchanged. Only the VM named by -Vm is changed.
.PARAMETER Vm
qi-w10, qi-s2022 or qi-w11. Default: the one after the last entry of <Results>\rotation.txt.
.PARAMETER Iso
Installation media for the VM.
.PARAMETER IsoSha256
Expected SHA-256 of -Iso; the run stops before changing anything on a mismatch.
.PARAMETER ImageIndex
Image index in the media's install.wim or install.esd. Default: 6 for qi-w10 (Windows 10 Pro),
2 for qi-s2022 (Standard, Desktop Experience), 1 for qi-w11 (Enterprise LTSC).
.PARAMETER VmRoot
Folder for the VM and its VHDX (<VmRoot>\<vm>).
.PARAMETER Results
Results folder.
.PARAMETER Bin
Folder with the x64 Release test executables.
.PARAMETER Credential
The guest administrator (qiadmin), created by Setup with this password.
.PARAMETER StandardCredential
The guest standard user (qistd), created by Setup with this password.
.PARAMETER TestMinutes
Time limit for each test executable run in the guest. Default: 15.
.PARAMETER Replace
Remove an existing VM of the same name first, with every disk and checkpoint file Hyper-V
reports for it; without it the run refuses to start. Refused when another VM uses one of
those files or a path under <VmRoot>\<vm>.
#>
[CmdletBinding()]
param(
    [ValidateSet('', 'qi-w10', 'qi-s2022', 'qi-w11')] [string] $Vm = '',
    [Parameter(Mandatory)] [string] $Iso,
    [Parameter(Mandatory)] [string] $IsoSha256,
    [int] $ImageIndex = 0,
    [Parameter(Mandatory)] [string] $VmRoot,
    [Parameter(Mandatory)] [string] $Results,
    [Parameter(Mandatory)] [string] $Bin,
    [Parameter(Mandatory)] [PSCredential] $Credential,
    [Parameter(Mandatory)] [PSCredential] $StandardCredential,
    [ValidateRange(1, 600)] [int] $TestMinutes = 15,
    [switch] $Replace)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$rotation = @('qi-w10', 'qi-s2022', 'qi-w11')
$specs = @{
    'qi-w10'   = @{ Offline = $true; Index = 6; Tpm = $false }
    'qi-s2022' = @{ Offline = $false; Index = 2; Tpm = $false }
    'qi-w11'   = @{ Offline = $false; Index = 1; Tpm = $true }
}
$exes = @('qi_native_native_access_test.exe', 'qi_native_admin_test.exe', 'qi_etw_admin_test.exe')
$filters = @{ 'qi_etw_admin_test.exe' = '--gtest_filter=ClassicLayoutsAdminTest.*' }
$installMinutes = 90
$repeat = 3

New-Item -ItemType Directory -Force $Results | Out-Null
$rotationFile = Join-Path $Results 'rotation.txt'
if (-not $Vm) {
    $last = if (Test-Path $rotationFile) {
        @(Get-Content $rotationFile | Where-Object { $_ -match '^\S+ (qi-\S+) ' } |
            ForEach-Object { $Matches[1] }) | Select-Object -Last 1
    }
    $Vm = if ($last) { $rotation[([array]::IndexOf($rotation, $last) + 1) % $rotation.Count] } else { $rotation[0] }
}
$spec = $specs[$Vm]
if ($ImageIndex -gt 0) { $spec.Index = $ImageIndex }
$dir = Join-Path $VmRoot $Vm
$vhdx = Join-Path $dir "$Vm.vhdx"
$work = Join-Path $Results "$Vm.inprogress"
New-Item -ItemType Directory -Force $work | Out-Null
$log = Join-Path $work 'lane.txt'
function Write-Lane([string] $Text) {
    $line = "$((Get-Date).ToUniversalTime().ToString('o')) $Text"
    $line | Add-Content $log -Encoding ascii
    Write-Host $line
}

# <Results>\<Name>, or <Name>-2, -3 ... when an earlier run wrote it.
function New-ResultsFolder([string] $Name) {
    $path = Join-Path $Results $Name
    for ($i = 2; Test-Path -LiteralPath $path; $i++) { $path = Join-Path $Results "$Name-$i" }
    New-Item -ItemType Directory $path | Out-Null
    $path
}

# Deletes a file or folder, retried for 30 s: Hyper-V can release a VHDX after Remove-VM returns.
function Remove-WithRetry([string] $Path) {
    for ($i = 1; Test-Path -LiteralPath $Path; $i++) {
        try { Remove-Item -LiteralPath $Path -Recurse -Force }
        catch {
            if ($i -ge 10) { Write-Lane "cannot delete ${Path}: $($_.Exception.Message)"; return }
            Start-Sleep -Seconds 3
        }
    }
}

# An answer-file ISO (ISO 9660 and Joliet) from a folder, written with IMAPI2.
function New-AnswerIso([string] $Folder, [string] $Path) {
    if (-not ('QiLaneIso' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
public static class QiLaneIso {
  public static void Write(object stream, string path) {
    var s = (IStream)stream; var buf = new byte[1 << 20]; IntPtr read = Marshal.AllocHGlobal(4);
    try {
      using (var f = File.Create(path)) {
        while (true) { s.Read(buf, buf.Length, read); int n = Marshal.ReadInt32(read); if (n <= 0) break; f.Write(buf, 0, n); }
      }
    } finally { Marshal.FreeHGlobal(read); }
  }
}
'@
    }
    $image = New-Object -ComObject IMAPI2FS.MsftFileSystemImage
    $image.FileSystemsToCreate = 3
    $image.VolumeName = 'UNATTEND'
    $image.Root.AddTree($Folder, $false)
    [QiLaneIso]::Write($image.CreateResultImage().ImageStream, $Path)
}

function ConvertTo-XmlText([string] $Text) { [Security.SecurityElement]::Escape($Text) }

# The answer file: disk layout and image (Setup only), computer name, the two local accounts.
function New-Unattend([bool] $WithSetup) {
    $a = 'processorArchitecture="amd64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS" xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State"'
    $admin = $Credential.GetNetworkCredential()
    $std = $StandardCredential.GetNetworkCredential()
    $adminName = ConvertTo-XmlText $admin.UserName
    $adminPassword = ConvertTo-XmlText $admin.Password
    $stdName = ConvertTo-XmlText $std.UserName
    $stdPassword = ConvertTo-XmlText $std.Password
    $pe = if (-not $WithSetup) { '' } else {
        @"
 <settings pass="windowsPE">
  <component name="Microsoft-Windows-International-Core-WinPE" $a>
   <SetupUILanguage><UILanguage>en-US</UILanguage></SetupUILanguage><InputLocale>en-US</InputLocale><SystemLocale>en-US</SystemLocale><UILanguage>en-US</UILanguage><UserLocale>en-US</UserLocale>
  </component>
  <component name="Microsoft-Windows-Setup" $a>
   <DiskConfiguration><Disk wcm:action="add"><DiskID>0</DiskID><WillWipeDisk>true</WillWipeDisk>
    <CreatePartitions>
     <CreatePartition wcm:action="add"><Order>1</Order><Type>EFI</Type><Size>260</Size></CreatePartition>
     <CreatePartition wcm:action="add"><Order>2</Order><Type>MSR</Type><Size>16</Size></CreatePartition>
     <CreatePartition wcm:action="add"><Order>3</Order><Type>Primary</Type><Extend>true</Extend></CreatePartition>
    </CreatePartitions>
    <ModifyPartitions>
     <ModifyPartition wcm:action="add"><Order>1</Order><PartitionID>1</PartitionID><Format>FAT32</Format><Label>System</Label></ModifyPartition>
     <ModifyPartition wcm:action="add"><Order>2</Order><PartitionID>3</PartitionID><Format>NTFS</Format><Label>Windows</Label><Letter>C</Letter></ModifyPartition>
    </ModifyPartitions>
   </Disk></DiskConfiguration>
   <ImageInstall><OSImage><InstallFrom><MetaData wcm:action="add"><Key>/IMAGE/INDEX</Key><Value>$($spec.Index)</Value></MetaData></InstallFrom><InstallTo><DiskID>0</DiskID><PartitionID>3</PartitionID></InstallTo></OSImage></ImageInstall>
   <UserData><AcceptEula>true</AcceptEula><FullName>QInternals</FullName><Organization>QInternals</Organization></UserData>
  </component>
 </settings>
"@
    }
    @"
<?xml version="1.0" encoding="utf-8"?>
<unattend xmlns="urn:schemas-microsoft-com:unattend">
$pe <settings pass="specialize">
  <component name="Microsoft-Windows-Shell-Setup" $a><ComputerName>$Vm</ComputerName></component>
 </settings>
 <settings pass="oobeSystem">
  <component name="Microsoft-Windows-International-Core" $a>
   <InputLocale>en-US</InputLocale><SystemLocale>en-US</SystemLocale><UILanguage>en-US</UILanguage><UserLocale>en-US</UserLocale>
  </component>
  <component name="Microsoft-Windows-Shell-Setup" $a>
   <OOBE><HideEULAPage>true</HideEULAPage><HideOnlineAccountScreens>true</HideOnlineAccountScreens><HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE><HideLocalAccountScreen>true</HideLocalAccountScreen><HideOEMRegistrationScreen>true</HideOEMRegistrationScreen><ProtectYourPC>3</ProtectYourPC></OOBE>
   <UserAccounts>
    <AdministratorPassword><Value>$adminPassword</Value><PlainText>true</PlainText></AdministratorPassword>
    <LocalAccounts>
     <LocalAccount wcm:action="add"><Name>$adminName</Name><Group>Administrators</Group><Password><Value>$adminPassword</Value><PlainText>true</PlainText></Password></LocalAccount>
     <LocalAccount wcm:action="add"><Name>$stdName</Name><Group>Users</Group><Password><Value>$stdPassword</Value><PlainText>true</PlainText></Password></LocalAccount>
    </LocalAccounts>
   </UserAccounts>
  </component>
 </settings>
</unattend>
"@
}

# Offline apply into the VHDX: GPT (EFI, MSR, Windows), the image, the image's own bcdboot, and
# the answer file as Windows\Panther\unattend.xml.
function Install-Offline {
    $letters = @()
    $mounted = $null
    $vhdMounted = $false
    try {
        $vhd = Mount-VHD -Path $vhdx -Passthru
        $vhdMounted = $true
        $disk = $vhd | Get-Disk
        Initialize-Disk -Number $disk.Number -PartitionStyle GPT
        $efi = New-Partition -DiskNumber $disk.Number -Size 260MB -GptType '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}'
        Format-Volume -Partition $efi -FileSystem FAT32 -NewFileSystemLabel System -Confirm:$false | Out-Null
        New-Partition -DiskNumber $disk.Number -Size 16MB -GptType '{e3c9e316-0b5c-4db8-817d-f92df00215ae}' | Out-Null
        $win = New-Partition -DiskNumber $disk.Number -UseMaximumSize -GptType '{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}'
        Format-Volume -Partition $win -FileSystem NTFS -NewFileSystemLabel Windows -Confirm:$false | Out-Null
        $efi | Add-PartitionAccessPath -AssignDriveLetter
        $win | Add-PartitionAccessPath -AssignDriveLetter
        $s = (Get-Partition -DiskNumber $disk.Number -PartitionNumber $efi.PartitionNumber).DriveLetter
        $w = (Get-Partition -DiskNumber $disk.Number -PartitionNumber $win.PartitionNumber).DriveLetter
        $letters = @($s, $w)
        $mounted = Mount-DiskImage -ImagePath $Iso -PassThru
        $src = ($mounted | Get-Volume).DriveLetter
        $wim = if (Test-Path "${src}:\sources\install.wim") { "${src}:\sources\install.wim" } else { "${src}:\sources\install.esd" }
        Write-Lane "applying $wim index $($spec.Index) ($((Get-WindowsImage -ImagePath $wim -Index $spec.Index).ImageName))"
        Expand-WindowsImage -ImagePath $wim -Index $spec.Index -ApplyPath "${w}:\" | Out-Null
        # The image's own bcdboot: a newer host's can fail on an older image.
        $bcd = & "${w}:\Windows\System32\bcdboot.exe" "${w}:\Windows" /s "${s}:" /f UEFI 2>&1
        Write-Lane "bcdboot: $bcd"
        New-Item -ItemType Directory -Force "${w}:\Windows\Panther" | Out-Null
        New-Unattend $false | Set-Content "${w}:\Windows\Panther\unattend.xml" -Encoding utf8
    } finally {
        try {
            if ($mounted) { Dismount-DiskImage -ImagePath $Iso | Out-Null }
            # Flush the volumes before the disk goes away.
            foreach ($letter in $letters | Where-Object { $_ }) { Write-VolumeCache -DriveLetter $letter }
        } finally {
            if ($vhdMounted) { Dismount-VHD -Path $vhdx }
        }
    }
}

# Enter to the VM's keyboard once a second for 40 s: "Press any key to boot from CD or DVD".
function Send-BootKeys {
    $id = (Get-VM -Name $Vm).Id.Guid
    for ($i = 0; $i -lt 40; $i++) {
        Get-CimInstance -Namespace root\virtualization\v2 -ClassName Msvm_Keyboard |
            Where-Object { $_.SystemName -eq $id } |
            ForEach-Object { Invoke-CimMethod -InputObject $_ -MethodName TypeKey -Arguments @{ keyCode = [uint32]0x0D } | Out-Null }
        Start-Sleep -Seconds 1
    }
}

function Wait-PowerShellDirect([int] $Minutes) {
    $end = (Get-Date).AddMinutes($Minutes)
    while ((Get-Date) -lt $end) {
        try {
            if ((Invoke-Command -VMName $Vm -Credential $Credential -ScriptBlock { 'up' } -ErrorAction Stop) -eq 'up') { return $true }
        } catch { }
        Start-Sleep -Seconds 15
    }
    return $false
}

# A VHD and its parents. A disk Get-VHD cannot read ends the chain; its own path is still listed.
function Get-DiskChain([string] $Path) {
    for ($i = 0; $Path -and $i -lt 64; $i++) {
        $Path
        try { $Path = (Get-VHD -Path $Path -ErrorAction Stop).ParentPath }
        catch { Write-Lane "cannot read ${Path}: $($_.Exception.Message)"; $Path = $null }
    }
}

# Full path, lower case, no trailing backslash.
function Get-PathKey([string] $Path) {
    try { $Path = [IO.Path]::GetFullPath($Path) } catch { }
    $Path.TrimEnd('\').ToLowerInvariant()
}

# Stops and removes the VMs named $Vm, then deletes $dir and every disk and checkpoint file
# Hyper-V reports for them. Throws before changing anything when another VM's disk chain,
# checkpoint disk, DVD or floppy image, configuration, checkpoint or smart-paging path is one of
# those files or lies under $dir; paths compare as text, so a junction or 8.3 alias of $dir
# is not matched. Returns $true when no VM named $Vm, no $dir and none of those files remain.
function Remove-LaneVm {
    $vms = @(Get-VM -Name $Vm -ErrorAction SilentlyContinue)
    $files = @()
    foreach ($v in $vms) {
        $files += @(Get-VMHardDiskDrive -VM $v | ForEach-Object { $_.Path })
        foreach ($s in @(Get-VMSnapshot -VM $v)) {
            $files += @(Get-VMHardDiskDrive -VMSnapshot $s | ForEach-Object { $_.Path })
            $folder = Join-Path $v.SnapshotFileLocation 'Snapshots'
            if (Test-Path -LiteralPath $folder) {
                $files += @(Get-ChildItem -LiteralPath $folder -Filter "$($s.Id)*" | ForEach-Object { $_.FullName })
            }
        }
    }
    $files = @($files | Where-Object { $_ } | Sort-Object -Unique)
    $ids = @($vms | ForEach-Object { $_.Id })
    $used = foreach ($o in @(Get-VM | Where-Object { $ids -notcontains $_.Id })) {
        $o.Path; $o.ConfigurationLocation; $o.SnapshotFileLocation; $o.SmartPagingFilePath
        @(Get-VMDvdDrive -VM $o) | ForEach-Object { $_.Path }
        if ($o.Generation -eq 1) { @(Get-VMFloppyDiskDrive -VM $o) | ForEach-Object { $_.Path } }
        $drives = @(Get-VMHardDiskDrive -VM $o) + @(Get-VMSnapshot -VM $o | ForEach-Object { Get-VMHardDiskDrive -VMSnapshot $_ })
        foreach ($d in $drives) { Get-DiskChain $d.Path }
    }
    $fileKeys = @($files | ForEach-Object { Get-PathKey $_ })
    $dirKey = Get-PathKey $dir
    $shared = @($used | Where-Object { $_ } | Sort-Object -Unique | Where-Object {
        $k = Get-PathKey $_
        $fileKeys -contains $k -or $k -eq $dirKey -or $k.StartsWith("$dirKey\")
    })
    if ($shared) { throw "another VM uses $($shared -join ', '); $Vm not removed" }
    foreach ($v in $vms) {
        Write-Lane "removing VM $Vm ($($v.Id), $($v.State))"
        if ($v.State -eq 'Saved') { Remove-VMSavedState -VM $v -Confirm:$false } elseif ($v.State -ne 'Off') { Stop-VM -VM $v -TurnOff -Force }
        Remove-VM -VM $v -Force
    }
    foreach ($f in $files) { Remove-WithRetry $f }
    Remove-WithRetry $dir
    $left = @($files | Where-Object { Test-Path -LiteralPath $_ })
    foreach ($f in $left) { Write-Lane "left: $f" }
    -not (Get-VM -Name $Vm -ErrorAction SilentlyContinue) -and -not (Test-Path -LiteralPath $dir) -and $left.Count -eq 0
}

# Invoke-Command on $Session, a session to the lane VM, as a job. After $Seconds it turns the VM
# off, stops the job and throws.
function Invoke-Guest($Session, [scriptblock] $Block, [object[]] $Arguments, [int] $Seconds) {
    $p = @{ Session = $Session; ScriptBlock = $Block; AsJob = $true }
    if ($null -ne $Arguments -and $Arguments.Count -gt 0) { $p.ArgumentList = $Arguments }
    $job = Invoke-Command @p
    try {
        if (-not (Wait-Job $job -Timeout $Seconds)) {
            # Turning the VM off closes the channel, so Stop-Job and Remove-PSSession return.
            Write-Lane "guest call exceeded $Seconds s; turning $Vm off"
            Stop-VM -Name $Vm -TurnOff -Force
            throw "guest call exceeded $Seconds s"
        }
        Receive-Job $job
    } finally { Stop-Job $job; Remove-Job $job -Force }
}

# Copies a host file into the guest in 4 MB chunks, each a bounded guest call.
function Copy-ToGuest($Session, [string] $Source, [string] $Destination) {
    $data = [IO.File]::ReadAllBytes($Source)
    for ($o = 0; $o -eq 0 -or $o -lt $data.Length; $o += 4MB) {
        $n = [math]::Min(4MB, $data.Length - $o)
        $chunk = New-Object byte[] $n
        [Array]::Copy($data, $o, $chunk, 0, $n)
        Invoke-Guest $Session {
            param($Path, $Chunk, $Append)
            $ErrorActionPreference = 'Stop'
            $f = [IO.File]::Open($Path, $(if ($Append) { 'Append' } else { 'Create' }), 'Write')
            try { $f.Write($Chunk, 0, $Chunk.Length) } finally { $f.Dispose() }
        } @($Destination, $chunk, ($o -gt 0)) 120 | Out-Null
    }
}

# Runs in the guest: one test executable through cmd.exe, its output to $OutFile, killed with its
# process tree after $Seconds.
$runTest = {
    param([string] $Exe, [string] $Arguments, [string] $OutFile, [int] $Seconds)
    $ErrorActionPreference = 'Stop'
    $psi = New-Object Diagnostics.ProcessStartInfo 'cmd.exe', "/d /c $Exe $Arguments > $OutFile 2>&1"
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $p = [Diagnostics.Process]::Start($psi)
    $done = $p.WaitForExit($Seconds * 1000)
    if (-not $done) {
        cmd.exe /d /c "taskkill /t /f /pid $($p.Id) >nul 2>&1"
        $p.WaitForExit(30000) | Out-Null
    }
    [pscustomobject]@{
        Exit = $(if ($done) { $p.ExitCode } else { $null })
        TimedOut = -not $done
        Identity = [Security.Principal.WindowsIdentity]::GetCurrent().Name
        Text = @(Get-Content -LiteralPath $OutFile -ErrorAction SilentlyContinue)
    }
}

# Writes one test output under its header; returns $true when it holds $Iterations GoogleTest
# summaries and did not time out.
function Save-TestOutput($Run, [int] $Iterations, [string] $Path, [string] $Header) {
    $ran = @($Run.Text | Where-Object { $_ -match '^\[==========\] \d+ tests? from \d+ test suites? ran\.' }).Count
    $passed = @($Run.Text | Where-Object { $_ -match '^\[  PASSED  \] \d+ tests?\.' }).Count
    $status = if ($Run.TimedOut) { "timed out after $TestMinutes min" } else { "exit $($Run.Exit)" }
    @("# $Header$status", "# ran as $($Run.Identity); summaries $([math]::Min($ran, $passed)) of $Iterations") + @($Run.Text) |
        Set-Content -LiteralPath $Path -Encoding ascii
    -not $Run.TimedOut -and $ran -eq $Iterations -and $passed -eq $Iterations
}

$t0 = Get-Date
$times = [ordered]@{ build = 0; test = 0; remove = 0 }
$t1 = $null
$collected = $false
$buildUbr = 'unknown'
$out = $null
$owned = $false
$removed = $false
try {
    Write-Lane "native lane: $Vm; media $Iso; VM folder $dir; results $Results"
    $hash = (Get-FileHash -LiteralPath $Iso -Algorithm SHA256).Hash
    if ($hash -ne $IsoSha256.ToUpperInvariant()) { throw "media SHA-256 $hash, expected $IsoSha256" }
    Write-Lane "media SHA-256 matches: $hash"
    foreach ($e in $exes) { if (-not (Test-Path (Join-Path $Bin $e))) { throw "missing $e in $Bin" } }
    if ((Get-VM -Name $Vm -ErrorAction SilentlyContinue) -or (Test-Path $dir)) {
        if (-not $Replace) { throw "a VM named $Vm or $dir exists; run with -Replace to remove it first" }
        Write-Lane "-Replace: removing the existing $Vm"
        if (-not (Remove-LaneVm)) { throw "the existing $Vm or its files remain" }
    }

    $owned = $true
    $tBuild = Get-Date
    New-Item -ItemType Directory -Force $dir | Out-Null
    New-VHD -Path $vhdx -SizeBytes 60GB -Dynamic | Out-Null
    if ($spec.Offline) { Install-Offline }
    New-VM -Name $Vm -Generation 2 -MemoryStartupBytes 4GB -VHDPath $vhdx -Path $VmRoot | Out-Null
    Get-VMNetworkAdapter -VMName $Vm | Remove-VMNetworkAdapter
    Set-VMMemory -VMName $Vm -DynamicMemoryEnabled $false
    Set-VMProcessor -VMName $Vm -Count 2
    Set-VMFirmware -VMName $Vm -EnableSecureBoot On -SecureBootTemplate MicrosoftWindows
    Set-VM -Name $Vm -CheckpointType Disabled -AutomaticCheckpointsEnabled $false
    if ($spec.Tpm) { Set-VMKeyProtector -VMName $Vm -NewLocalKeyProtector; Enable-VMTPM -VMName $Vm }
    if (-not $spec.Offline) {
        New-Item -ItemType Directory -Force (Join-Path $dir 'unattend') | Out-Null
        New-Unattend $true | Set-Content (Join-Path $dir 'unattend\autounattend.xml') -Encoding utf8
        New-AnswerIso (Join-Path $dir 'unattend') (Join-Path $dir 'unattend.iso')
        Remove-Item -LiteralPath (Join-Path $dir 'unattend') -Recurse -Force
        $dvd = Add-VMDvdDrive -VMName $Vm -Path $Iso -Passthru
        Add-VMDvdDrive -VMName $Vm -Path (Join-Path $dir 'unattend.iso')
        Set-VMFirmware -VMName $Vm -FirstBootDevice $dvd
    }
    Start-VM -Name $Vm
    Write-Lane "VM created (offline apply: $($spec.Offline); vTPM: $($spec.Tpm); network adapters: $(@(Get-VMNetworkAdapter -VMName $Vm).Count)); started"
    if (-not $spec.Offline) { Send-BootKeys }
    if (-not (Wait-PowerShellDirect $installMinutes)) { throw "PowerShell Direct did not answer within $installMinutes minutes" }
    $times.build = ((Get-Date) - $tBuild).TotalMinutes
    Write-Lane "PowerShell Direct answers as $($Credential.UserName) after $('{0:N1}' -f $times.build) min"

    $t1 = Get-Date
    $seconds = $TestMinutes * 60
    $bound = $seconds + 120
    $complete = $true
    $stdUser = $StandardCredential.GetNetworkCredential().UserName
    $session = New-PSSession -VMName $Vm -Credential $Credential
    try {
        $info = Invoke-Guest $session {
            param($User)
            $ErrorActionPreference = 'Stop'
            $cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
            New-Item -ItemType Directory -Force C:\QI | Out-Null
            icacls C:\QI /grant "${User}:(OI)(CI)M" | Out-Null
            [pscustomobject]@{
                Build = "$($cv.CurrentBuild).$($cv.UBR)"; Product = $cv.ProductName
                OsVersion = [Environment]::OSVersion.VersionString
                Elevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
            }
        } @($stdUser) 120
        $buildUbr = $info.Build
        foreach ($e in $exes) { Copy-ToGuest $session (Join-Path $Bin $e) "C:\QI\$e" }
        $guestHashes = @(Invoke-Guest $session {
            param($Names)
            $ErrorActionPreference = 'Stop'
            foreach ($n in $Names) { "$n $((Get-FileHash "C:\QI\$n" -Algorithm SHA256).Hash)" }
        } @(, $exes) 120)
        $hostHashes = @($exes | ForEach-Object { "$_ $((Get-FileHash (Join-Path $Bin $_) -Algorithm SHA256).Hash)" })
        if (($hostHashes -join '; ') -ne ($guestHashes -join '; ')) { throw "guest copies differ from $Bin`: $($guestHashes -join '; ')" }
        $out = New-ResultsFolder $buildUbr
        @("vm`t$Vm", "build_ubr`t$buildUbr", "product`t$($info.Product)", "os_version`t$($info.OsVersion)",
          "admin_session_elevated`t$($info.Elevated)", "media_sha256`t$hash") +
          @($guestHashes | ForEach-Object { "sha256`t$_" }) |
            Set-Content (Join-Path $out 'system.txt') -Encoding ascii
        if (-not $info.Elevated) { Write-Lane "the -Credential session is not elevated"; $complete = $false }
        # A guest call that fails (the channel ends, or the time limit) is that executable's
        # output; the outputs already written stay and the test step ends.
        foreach ($e in $exes) {
            $name = $e -replace '\.exe$', ''
            $guestError = $null
            try { $run = Invoke-Guest $session $runTest @("C:\QI\$e", "--gtest_repeat=$repeat $($filters[$e])", "C:\QI\$name.out.txt", $seconds) $bound }
            catch {
                $guestError = $_.Exception.Message.Trim()
                $run = [pscustomobject]@{ Exit = $null; TimedOut = $false; Identity = 'none'; Text = @("# guest call failed: $guestError") }
            }
            $ok = Save-TestOutput $run $repeat (Join-Path $out "$name.txt") ''
            Write-Lane "$e $(if ($guestError) { 'guest call failed' } elseif ($run.TimedOut) { 'timed out' } else { "exit $($run.Exit)" }); summaries complete: $ok"
            $complete = $complete -and $ok
            if ($guestError) { throw "guest call failed during ${e}: $guestError" }
        }
        # logman can fail while listing (0x80071068 measured on 19045): up to five tries 5 s apart,
        # and the verdict comes from the listing of a try that exits 0. A failed try lists no
        # sessions, so a nonzero last try fails the run.
        $logman = Invoke-Guest $session {
            $ErrorActionPreference = 'Stop'
            $codes = @()
            for ($i = 0; $i -lt 5; $i++) {
                if ($i) { Start-Sleep -Seconds 5 }
                $text = @(cmd.exe /d /c "logman query -ets 2>&1" | ForEach-Object { "$_" })
                $codes += $LASTEXITCODE
                if ($LASTEXITCODE -eq 0) { break }
            }
            [pscustomobject]@{ Exit = $codes[-1]; Codes = $codes -join ', '; Text = $text }
        } @() 120
        @("# exit $($logman.Exit); tries $($logman.Codes)") + @($logman.Text) | Set-Content (Join-Path $out 'logman.txt') -Encoding ascii
        if ($logman.Exit -ne 0) { Write-Lane "logman query exits $($logman.Codes): no listing to check"; $complete = $false }
        if (-not (@($logman.Text) -match '^Data Collector Set\s')) { Write-Lane "logman printed no listing header"; $complete = $false }
        $leaked = @(@($logman.Text) -match 'QInternals')
        if ($leaked) { Write-Lane "ETW sessions left: $($leaked -join '; ')"; $complete = $false }

        # The standard user over PowerShell Direct. A refused session or failed call becomes the
        # output, with no summary, so the run fails.
        $std = $null
        $stdArgs = @('C:\QI\qi_native_native_access_test.exe', '--gtest_filter=ProbesBuildTest.*', 'C:\QI\std_probe.txt', $seconds)
        $stdSession = $null
        try { $stdSession = New-PSSession -VMName $Vm -Credential $StandardCredential }
        catch {
            $message = $_.Exception.Message.Trim()
            Write-Lane "PowerShell Direct as $stdUser refused: $message"
            $std = [pscustomobject]@{ Exit = $null; TimedOut = $false; Identity = 'none'; Text = @("# standard user: PowerShell Direct refused: $message") }
        }
        if ($stdSession) {
            try { $std = Invoke-Guest $stdSession $runTest $stdArgs $bound }
            catch {
                $message = $_.Exception.Message.Trim()
                Write-Lane "standard-user run failed: $message"
                $std = [pscustomobject]@{ Exit = $null; TimedOut = $false; Identity = 'none'; Text = @("# standard user: PowerShell Direct failed: $message") }
            } finally { Remove-PSSession $stdSession }
        }
    } finally { Remove-PSSession $session }
    $ok = Save-TestOutput $std 1 (Join-Path $out 'probe_report_standard.txt') ''
    $complete = $complete -and $ok
    $times.test = ((Get-Date) - $t1).TotalMinutes
    $collected = $complete
    Write-Lane "results in $out; standard user $(if ($std.TimedOut) { 'timed out' } else { "exit $($std.Exit)" }); every output complete: $complete"
} catch {
    Write-Lane "FAIL: $($_.Exception.Message.Trim())"
} finally {
    if ($t1 -and -not $times.test) { $times.test = ((Get-Date) - $t1).TotalMinutes }
    $t2 = Get-Date
    # A run that stopped before building leaves an existing VM alone.
    if ($owned) {
        try { $removed = Remove-LaneVm } catch { Write-Lane "removal failed: $($_.Exception.Message)" }
    }
    $times.remove = ((Get-Date) - $t2).TotalMinutes
    Write-Lane "removed: $removed; build $('{0:N1}' -f $times.build) min, test $('{0:N1}' -f $times.test) min, removal $('{0:N1}' -f $times.remove) min"
    try {
        $drive = (Get-Item -LiteralPath $VmRoot).PSDrive
        @("# $VmRoot after removal") + @(Get-ChildItem -LiteralPath $VmRoot -Force | ForEach-Object { "$($_.Mode) $($_.Name)" }) +
            @("free $([math]::Round((Get-PSDrive $drive.Name).Free / 1GB, 1)) GB on $($drive.Name):") |
            Add-Content $log -Encoding ascii
    } catch { Write-Lane "cannot list ${VmRoot}: $($_.Exception.Message)" }
    $final = if ($out) { $out } else { New-ResultsFolder "$Vm.failed" }
    Copy-Item $log (Join-Path $final 'lane.txt') -Force
    Remove-Item -LiteralPath $work -Recurse -Force
    $code = if ($collected -and $removed) { 0 } else { 1 }
    # A refused run builds nothing, so the rotation does not advance.
    if ($owned) {
        "$((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')) $Vm $buildUbr $code $('{0:N1}' -f ((Get-Date) - $t0).TotalMinutes)" |
            Add-Content $rotationFile -Encoding ascii
    }
}
exit $code
