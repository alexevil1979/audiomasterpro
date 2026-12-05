# Automatic installation on every playback device, present and future.
#   auto.ps1 -Action enable -AllowUnsignedApo     register the scheduled task (elevated)
#   auto.ps1 -Action sync [-DryRun]               one pass (what the task runs every minute)
#   auto.ps1 -Action disable                      remove the task and restore every device (elevated)
param(
    [Parameter(Mandatory)][ValidateSet('enable', 'sync', 'disable')][string]$Action,
    [switch]$AllowUnsignedApo,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$Clsid = '{6F1C2A7E-3B94-4E0D-9C51-8A7D2E4B90F3}'
$EfxValue = '{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7'
$TaskName = 'AudioMaster Pro AutoInstall'
$AutoKey = 'SOFTWARE\AudioMasterProAuto'
$OurKey = 'SOFTWARE\AudioMasterPro'
$Render = 'SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render'
$InstallDir = Join-Path $env:ProgramFiles 'AudioMasterPro'
$LogFile = Join-Path $InstallDir 'auto.log'
$MaxPerDay = 3   # stops an endless reinstall / audio restart cycle if something keeps reverting a device
$hklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')

function Assert-Admin {
    $p = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this script from an elevated PowerShell.' }
}

function Write-Log([string]$text) {
    Write-Host $text
    if (-not $DryRun -and (Test-Path $InstallDir)) {
        if ((Test-Path $LogFile) -and (Get-Item $LogFile).Length -gt 1MB) { Remove-Item $LogFile }
        Add-Content $LogFile "$(Get-Date -Format s) $text" -Encoding UTF8
    }
}

function Restart-Audio {
    Write-Log 'Restarting the Windows audio service.'
    Restart-Service -Name Audiosrv -Force
}

function Sync-Devices {
    $device = Join-Path $PSScriptRoot 'device.ps1'
    $unsigned = $hklm.OpenSubKey('SOFTWARE\Microsoft\Windows\CurrentVersion\Audio').GetValue('DisableProtectedAudioDG') -eq 1
    $excluded = $hklm.OpenSubKey("$AutoKey\Excluded")
    $changed = 0
    foreach ($id in $hklm.OpenSubKey($Render).GetSubKeyNames()) {
        $key = $hklm.OpenSubKey("$Render\$id")
        if ($key.GetValue('DeviceState') -ne 1) { continue }
        if ($excluded -and $excluded.GetValueNames() -contains $id) { continue }
        $fx = $key.OpenSubKey('FxProperties')
        if ($unsigned -and $fx -and $fx.GetValue($EfxValue) -eq $Clsid) { continue }
        if ($DryRun) { Write-Host "Would install on $id"; continue }

        $attempts = $hklm.CreateSubKey("$AutoKey\Attempts")
        $today = Get-Date -Format yyyyMMdd
        $record = "$($attempts.GetValue($id))" -split ':'
        $count = if ($record[0] -eq $today) { [int]$record[1] } else { 0 }
        if ($count -ge $MaxPerDay) { continue }
        $attempts.SetValue($id, "${today}:$($count + 1)")
        try {
            & $device -Action install -DeviceId $id -AllowUnsignedApo -Automatic
            Write-Log "Installed on $id"
            $changed++
        } catch { Write-Log "Failed on ${id}: $_" }
    }
    return $changed
}

if ($Action -eq 'sync') {
    if (-not $DryRun) {
        Assert-Admin
        if (-not $hklm.OpenSubKey($AutoKey)) { throw 'Automatic installation is not enabled.' }
    }
    if ((Sync-Devices) -gt 0) { Restart-Audio }
    return
}

if ($Action -eq 'enable') {
    if (-not $AllowUnsignedApo) { throw 'Re-run with -AllowUnsignedApo: this sets DisableProtectedAudioDG=1 and installs the unsigned APO on all playback devices.' }
    if ($DryRun) { "Would copy files to $InstallDir, create the task '$TaskName' (SYSTEM) and install on:"; Sync-Devices | Out-Null; return }
    Assert-Admin
    New-Item -ItemType Directory -Force $InstallDir | Out-Null
    # Re-running "enable" updates an existing installation. The audio engine holds the DLL, so stop it first.
    $installed = Join-Path $InstallDir 'AudioMasterApo.dll'
    $update = (Test-Path $installed) -and (Get-FileHash $installed).Hash -ne (Get-FileHash (Join-Path $PSScriptRoot 'AudioMasterApo.dll')).Hash
    $existing = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    if ($existing) { Disable-ScheduledTask -TaskName $TaskName | Out-Null; Stop-ScheduledTask -TaskName $TaskName }
    if ($update) { Write-Host 'Updating the engine: stopping the audio service.'; Stop-Service -Name Audiosrv -Force }
    try {
    # The task runs as SYSTEM, so it only ever executes copies from the admin-writable folder.
    foreach ($name in 'auto.ps1', 'device.ps1', 'AudioMasterApo.dll') {
        $source = Join-Path $PSScriptRoot $name
        if (-not (Test-Path $source)) { throw "Missing $source : run scripts\build.ps1 and start the script from the build folder." }
        $target = Join-Path $InstallDir $name
        if ($source -ne $target -and (-not (Test-Path $target) -or (Get-FileHash $source).Hash -ne (Get-FileHash $target).Hash)) {
            # audiodg may need a moment to release the file after the service stops.
            for ($try = 1; ; $try++) {
                try { Copy-Item $source $target -Force; break }
                catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 500 }
            }
        }
    }
    } finally { if ($update) { Start-Service -Name Audiosrv } }
    $hklm.CreateSubKey($AutoKey) | Out-Null
    $hklm.DeleteSubKeyTree("$AutoKey\Attempts", $false)
    if (-not $existing) { $hklm.DeleteSubKeyTree("$AutoKey\Excluded", $false) }

    $run = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" `
        -Argument "-NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$InstallDir\auto.ps1`" -Action sync"
    $triggers = @(
        (New-ScheduledTaskTrigger -AtStartup),
        (New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(1) -RepetitionInterval (New-TimeSpan -Minutes 1))
    )
    $settings = New-ScheduledTaskSettingsSet -MultipleInstances IgnoreNew -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -StartWhenAvailable -ExecutionTimeLimit (New-TimeSpan -Minutes 5)
    $principal = New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -RunLevel Highest
    Register-ScheduledTask -TaskName $TaskName -Action $run -Trigger $triggers -Settings $settings -Principal $principal `
        -Description 'Installs the AudioMaster Pro audio effect on new playback devices.' -Force | Out-Null

    & (Join-Path $InstallDir 'auto.ps1') -Action sync
    Write-Host 'Automatic installation is enabled. If a device stays unprocessed, restart Windows.' -ForegroundColor Green
    return
}

# disable
$ids = @()
$backups = $hklm.OpenSubKey("$OurKey\Backup")
if ($backups) { $ids = @($backups.GetSubKeyNames()) }
if ($DryRun) { "Would remove the task '$TaskName' and restore: $($ids -join ', ')"; return }
Assert-Admin
$task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
if ($task) {
    Stop-ScheduledTask -TaskName $TaskName
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
}
$hklm.DeleteSubKeyTree($AutoKey, $false)
$device = Join-Path $PSScriptRoot 'device.ps1'
$failed = 0
foreach ($id in $ids) {
    try { & $device -Action uninstall -DeviceId $id } catch { Write-Warning "Failed on ${id}: $_"; $failed++ }
}
if ($ids.Count) { Restart-Audio }
if ($failed) { throw "$failed device(s) were not restored; run disable again." }
if (Test-Path $InstallDir) {
    try { Remove-Item $InstallDir -Recurse -Force } catch { Write-Warning "Delete $InstallDir after a reboot." }
}
Write-Host 'Automatic installation is disabled and devices are restored. Restart Windows to finish.' -ForegroundColor Green
