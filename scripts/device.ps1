# Installs / removes the AudioMaster Pro endpoint effect on one playback device.
#   device.ps1 -Action list
#   device.ps1 -Action install -DeviceId "{guid}" -AllowUnsignedApo [-DryRun]
#   device.ps1 -Action uninstall -DeviceId "{guid}" [-DryRun]
# The file is saved as UTF-8 with BOM for Windows PowerShell 5.1.
param(
    [Parameter(Mandatory)][ValidateSet('list', 'install', 'uninstall')][string]$Action,
    [string]$DeviceId,
    [switch]$AllowUnsignedApo,
    [switch]$DryRun,
    [switch]$Automatic   # set by auto.ps1
)
$ErrorActionPreference = 'Stop'

$Clsid = '{6F1C2A7E-3B94-4E0D-9C51-8A7D2E4B90F3}'
$Render = 'SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render'
$AudioKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Audio'
$OurKey = 'SOFTWARE\AudioMasterPro'
$EfxValue = '{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7'
$CompositeEfxValue = '{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},15'
$ModesValue = '{d3993a3f-99c2-4402-b5ec-a92a0367664b},7'
$DefaultMode = '{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}'
$InstallDir = Join-Path $env:ProgramFiles 'AudioMasterPro'
$StateDir = Join-Path $env:ProgramData 'AudioMasterPro'
$hklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')

if ($Action -eq 'list') {
    foreach ($id in $hklm.OpenSubKey($Render).GetSubKeyNames()) {
        $key = $hklm.OpenSubKey("$Render\$id")
        if ($key.GetValue('DeviceState') -ne 1) { continue }
        $props = $key.OpenSubKey('Properties')
        $fx = $key.OpenSubKey('FxProperties')
        [pscustomobject]@{
            Id        = $id
            Name      = '{0} - {1}' -f $props.GetValue('{a45c254e-df1c-4efd-8020-67d146a850e0},2'), $props.GetValue('{b3f8fa53-0004-438e-9003-51a46e139bfc},6')
            Installed = [bool]($fx -and $fx.GetValue($EfxValue) -eq $Clsid)
        }
    }
    return
}

if ($DeviceId -notmatch '^\{[0-9a-fA-F-]{36}\}$') { throw 'DeviceId must look like {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}' }
$devicePath = "$Render\$DeviceId"
if ($Action -eq 'install' -and -not $hklm.OpenSubKey($devicePath)) { throw "Playback device not found: $DeviceId" }
$fxPath = "$devicePath\FxProperties"
$backupPath = "$OurKey\Backup\$DeviceId"

if ($Action -eq 'install' -and -not $AllowUnsignedApo) {
    throw 'This APO is not signed by Microsoft. Installing it requires DisableProtectedAudioDG=1, which turns off the Windows protected audio path (some DRM playback may go silent). Re-run with -AllowUnsignedApo to accept.'
}
if ($DryRun) {
    $fx = $hklm.OpenSubKey($fxPath)
    "Device: $DeviceId"
    "Current endpoint effect: $(if ($fx) { $fx.GetValue($EfxValue) })"
    "Current DisableProtectedAudioDG: $($hklm.OpenSubKey($AudioKey).GetValue('DisableProtectedAudioDG'))"
    if ($Action -eq 'install') { "Would copy the APO to $InstallDir, register it, back up and replace the endpoint effect, set DisableProtectedAudioDG=1." }
    else { "Would restore the backed up values$(if (-not $hklm.OpenSubKey($backupPath)) { ' (no backup found for this device)' })." }
    return
}

$identity = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $identity.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this script from an elevated PowerShell.' }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class AmpPrivilege {
    [StructLayout(LayoutKind.Sequential, Pack = 1)] struct TP { public uint Count; public long Luid; public uint Attributes; }
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr p, uint access, out IntPtr token);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool LookupPrivilegeValue(string s, string name, out long luid);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr t, bool all, ref TP state, int len, IntPtr prev, IntPtr ret);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    public static void Enable(string name) {
        IntPtr token; TP tp; tp.Count = 1; tp.Attributes = 2;
        if (!OpenProcessToken(GetCurrentProcess(), 0x28, out token) || !LookupPrivilegeValue(null, name, out tp.Luid) ||
            !AdjustTokenPrivileges(token, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero)) throw new System.ComponentModel.Win32Exception();
    }
}
'@

# Opens a key for writing. Endpoint keys may be owned by TrustedInstaller: take ownership and
# remember the original security descriptor so uninstall can put it back.
function Open-Writable([string]$path) {
    try { $k = $hklm.OpenSubKey($path, $true); if ($k) { return $k } } catch [System.Security.SecurityException] { }
    if (-not $hklm.OpenSubKey($path)) { return $null }
    [AmpPrivilege]::Enable('SeTakeOwnershipPrivilege')
    [AmpPrivilege]::Enable('SeRestorePrivilege')
    $admins = New-Object Security.Principal.SecurityIdentifier 'S-1-5-32-544'
    $original = $hklm.OpenSubKey($path).GetAccessControl('Access,Owner').GetSecurityDescriptorSddlForm('Access,Owner')
    $k = $hklm.OpenSubKey($path, 'ReadWriteSubTree', 'TakeOwnership')
    $acl = New-Object Security.AccessControl.RegistrySecurity
    $acl.SetOwner($admins)
    $k.SetAccessControl($acl)
    $k = $hklm.OpenSubKey($path, 'ReadWriteSubTree', 'ChangePermissions')
    $acl = $k.GetAccessControl()
    $acl.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule($admins, 'FullControl', 'ContainerInherit', 'None', 'Allow')))
    $k.SetAccessControl($acl)
    $hklm.CreateSubKey("$OurKey\Security").SetValue($path, $original)
    return $hklm.OpenSubKey($path, $true)
}

function Backup-Value($source, [string]$name, $backup) {
    if ($backup.GetValueNames() -contains $name -or $backup.GetValueNames() -contains "absent:$name") { return }
    if ($source.GetValueNames() -contains $name) {
        $backup.SetValue($name, $source.GetValue($name, $null, 'DoNotExpandEnvironmentNames'), $source.GetValueKind($name))
    } else { $backup.SetValue("absent:$name", 1) }
}

function Restore-Value($target, [string]$name, $backup) {
    if ($backup.GetValueNames() -contains $name) { $target.SetValue($name, $backup.GetValue($name), $backup.GetValueKind($name)) }
    elseif ($backup.GetValueNames() -contains "absent:$name") { $target.DeleteValue($name, $false) }
}

if ($Action -eq 'install') {
    $dll = Join-Path $PSScriptRoot 'AudioMasterApo.dll'
    if (-not (Test-Path $dll)) { $dll = Join-Path (Split-Path $PSScriptRoot -Parent) 'build\AudioMasterApo.dll' }
    if (-not (Test-Path $dll)) { throw 'AudioMasterApo.dll not found: run scripts\build.ps1 first.' }
    if ([Environment]::OSVersion.Version.Major -lt 10 -or -not [Environment]::Is64BitOperatingSystem) { throw 'Windows 10 x64 is required.' }

    New-Item -ItemType Directory -Force $InstallDir, $StateDir | Out-Null
    & icacls.exe $StateDir /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
    $target = Join-Path $InstallDir 'AudioMasterApo.dll'
    if (-not (Test-Path $target) -or (Get-FileHash $target).Hash -ne (Get-FileHash $dll).Hash) {
        try { Copy-Item $dll $target -Force }
        catch { throw "Cannot replace $target (loaded by the audio engine). Uninstall, reboot, then install again." }
    }
    $r = Start-Process regsvr32.exe -ArgumentList '/s', "`"$target`"" -Wait -PassThru
    if ($r.ExitCode) { throw "regsvr32 failed with code $($r.ExitCode)" }

    $backup = $hklm.CreateSubKey($backupPath)
    if (-not $hklm.OpenSubKey($fxPath)) {
        (Open-Writable $devicePath).CreateSubKey('FxProperties') | Out-Null
        $backup.SetValue('createdFxProperties', 1)
    }
    $fx = Open-Writable $fxPath
    foreach ($name in $EfxValue, $CompositeEfxValue, $ModesValue) { Backup-Value $fx $name $backup }
    $fx.SetValue($EfxValue, $Clsid, 'String')
    $fx.SetValue($ModesValue, [string[]]@($DefaultMode), 'MultiString')
    $fx.DeleteValue($CompositeEfxValue, $false)

    $our = $hklm.CreateSubKey($OurKey)
    $audio = $hklm.OpenSubKey($AudioKey, $true)
    Backup-Value $audio 'DisableProtectedAudioDG' $our
    $audio.SetValue('DisableProtectedAudioDG', 1, 'DWord')
    # A manual install lifts an earlier manual exclusion from automatic installation.
    $excluded = $hklm.OpenSubKey('SOFTWARE\AudioMasterProAuto\Excluded', $true)
    if (-not $Automatic -and $excluded) { $excluded.DeleteValue($DeviceId, $false) }
    Write-Host 'Installed. Restart Windows to activate the processing.' -ForegroundColor Green
    return
}

$backup = $hklm.OpenSubKey($backupPath)
if (-not $backup) { throw 'Nothing to restore: AudioMaster Pro was not installed on this device.' }
$fx = Open-Writable $fxPath
if ($fx) { foreach ($name in $EfxValue, $CompositeEfxValue, $ModesValue) { Restore-Value $fx $name $backup } }
if ($backup.GetValue('createdFxProperties')) { (Open-Writable $devicePath).DeleteSubKeyTree('FxProperties', $false) }
$security = $hklm.OpenSubKey("$OurKey\Security", $true)
if ($security) {
    [AmpPrivilege]::Enable('SeRestorePrivilege')
    [AmpPrivilege]::Enable('SeTakeOwnershipPrivilege')
    foreach ($path in @($security.GetValueNames() | Where-Object { $_.StartsWith($devicePath) })) {
        $k = $hklm.OpenSubKey($path, 'ReadWriteSubTree', 'ChangePermissions,TakeOwnership')
        if ($k) {
            $acl = New-Object Security.AccessControl.RegistrySecurity
            $acl.SetSecurityDescriptorSddlForm($security.GetValue($path), 'Access,Owner')
            $k.SetAccessControl($acl)
        }
        $security.DeleteValue($path)
    }
}
$hklm.DeleteSubKeyTree($backupPath)
# While automatic installation is on, a device removed by hand must stay removed.
$auto = [bool]$hklm.OpenSubKey('SOFTWARE\AudioMasterProAuto')
if ($auto) { $hklm.CreateSubKey('SOFTWARE\AudioMasterProAuto\Excluded').SetValue($DeviceId, 1) }

$remaining = $hklm.OpenSubKey("$OurKey\Backup")
if (-not $remaining -or $remaining.SubKeyCount -eq 0) {
    $our = $hklm.OpenSubKey($OurKey)
    Restore-Value ($hklm.OpenSubKey($AudioKey, $true)) 'DisableProtectedAudioDG' $our
    $target = Join-Path $InstallDir 'AudioMasterApo.dll'
    if (Test-Path $target) {
        Start-Process regsvr32.exe -ArgumentList '/s', '/u', "`"$target`"" -Wait
        try { if (-not $auto -and $PSScriptRoot -ne $InstallDir) { Remove-Item $InstallDir -Recurse -Force } } catch { Write-Warning "Delete $InstallDir after the reboot (the DLL is still loaded)." }
    }
    $hklm.DeleteSubKeyTree($OurKey, $false)
}
Write-Host 'Removed. Restart Windows to finish. User presets were kept.' -ForegroundColor Green
