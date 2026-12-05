; Windows installer. Built by scripts\package.ps1.
; /DTestBuild makes a per-user variant without engine actions, used to check files and removal without admin rights.
#ifndef AppVersion
  #define AppVersion "0.4.0"
#endif
#define Root ".."

[Setup]
#ifdef TestBuild
AppId=AudioMasterProTestBuild
PrivilegesRequired=lowest
OutputBaseFilename=AudioMasterPro-TestSetup
#else
AppId={{B7C2E0B4-5D1A-4F0E-9A57-2C6C1E8D4A10}
PrivilegesRequired=admin
OutputBaseFilename=AudioMasterPro-Setup-{#AppVersion}
#endif
AppName=AudioMaster Pro
AppVersion={#AppVersion}
AppPublisher=AudioMaster Pro
; Not "AudioMasterPro": that folder belongs to the engine and auto.ps1 deletes it on disable.
DefaultDirName={autopf}\AudioMaster Pro
DefaultGroupName=AudioMaster Pro
DisableProgramGroupPage=yes
OutputDir={#Root}\build\dist
SetupIconFile={#Root}\ui\app.ico
UninstallDisplayIcon={app}\AudioMasterPro.exe
UninstallDisplayName=AudioMaster Pro
InfoBeforeFile=warning.txt
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
#ifndef TestBuild
AppMutex=AudioMasterPro.UI
#endif

[Languages]
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

[Tasks]
Name: "desktopicon"; Description: "Значок на рабочем столе"; Flags: unchecked
Name: "engine"; Description: "Включить обработку звука на всех устройствах (неподписанный движок: часть DRM-сервисов может перестать выводить звук; служба звука перезапустится)"; GroupDescription: "Обработка звука:"; Flags: unchecked

[Files]
Source: "{#Root}\build\package\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\AudioMaster Pro"; Filename: "{app}\AudioMasterPro.exe"
Name: "{group}\Удалить AudioMaster Pro"; Filename: "{uninstallexe}"
Name: "{autodesktop}\AudioMaster Pro"; Filename: "{app}\AudioMasterPro.exe"; Tasks: desktopicon

#ifndef TestBuild
[Registry]
; the "start with Windows" switch of the application
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "AudioMasterPro"; ValueType: none; Flags: dontcreatekey uninsdeletevalue
#endif

[Run]
Filename: "{app}\AudioMasterPro.exe"; Description: "Запустить AudioMaster Pro"; Flags: nowait postinstall skipifsilent runasoriginaluser

#ifndef TestBuild
[Code]
function RunAuto(const Arguments: String): Boolean;
var
  Code: Integer;
begin
  Result := Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\auto.ps1') + '" ' + Arguments,
    '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  // An engine that is already enabled has to be updated together with the application.
  if (CurStep = ssPostInstall) and (WizardIsTaskSelected('engine') or RegKeyExists(HKLM64, 'SOFTWARE\AudioMasterProAuto')) then
  begin
    WizardForm.StatusLabel.Caption := 'Включение обработки звука...';
    if not RunAuto('-Action enable -AllowUnsignedApo') then
      SuppressibleMsgBox('Программа установлена, но обработку звука включить не удалось. Откройте AudioMaster Pro, раздел «Устройства», и нажмите «Включить автоустановку…»: там будет видна причина.', mbError, MB_OK, IDOK);
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  // Devices must get their previous effects back while the scripts still exist.
  if CurUninstallStep = usUninstall then
    if not RunAuto('-Action disable') then
    begin
      SuppressibleMsgBox('Не удалось снять обработку со всех устройств, поэтому удаление остановлено. Перезагрузите компьютер и повторите.', mbError, MB_OK, IDOK);
      Abort;
    end;
end;
#endif
