; Inno Setup script for Wireless Battery (https://jrsoftware.org/isinfo.php).
; The setup launcher forwards the user's choice as /ALLUSERS or /CURRENTUSER.
; The all-users install registers the Windows cleanup service in the system Program Files directory.
; /CURRENTUSER installs only the main app.
; Build the release installer with installer\build-installer.ps1.

#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#define Root ".."
#define CleanupDir "{commonpf}\Wireless Battery Cleanup Service"
#define AppGuid "{7E0B5C2A-3F4D-4C8E-9B61-2D5A8F1C4E93}"

[Setup]
AppId={{#AppGuid}
AppName=Wireless Battery
AppVersion={#AppVersion}
AppVerName=Wireless Battery {#AppVersion}
AppPublisher=Wireless Battery contributors
DefaultDirName={autopf}\Wireless Battery
UsePreviousAppDir=yes
AppendDefaultDirName=no
DisableProgramGroupPage=yes
DisableDirPage=no
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#Root}\dist
OutputBaseFilename=WirelessBattery-Setup-{#AppVersion}
SetupIconFile={#Root}\res\app.ico
UninstallDisplayIcon={app}\WirelessBattery.exe
UninstallDisplayName=Wireless Battery
UninstallFilesDir={code:UninstallDirectory}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=no
SetupMutex=Global\WirelessBatterySetup

[Tasks]
Name: "autostart"; Description: "Start Wireless Battery when I sign in to Windows"

[Files]
Source: "{#Root}\WirelessBatteryCleanup.exe"; DestName: "VerifyWirelessBatteryService.exe"; Flags: dontcopy
Source: "{#Root}\WirelessBattery.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\WirelessBatteryCleanup.exe"; DestDir: "{#CleanupDir}"; Check: IsAdminInstallMode; Flags: ignoreversion sharedfile uninsnosharedfileprompt
Source: "full-install.txt"; DestDir: "{app}"; DestName: "WirelessBattery.full-install"; Check: IsAdminInstallMode; Flags: ignoreversion
Source: "monitor-only.txt"; DestDir: "{app}"; DestName: "WirelessBattery.monitor-only"; Check: not IsAdminInstallMode; Flags: ignoreversion
Source: "{#Root}\third_party\headsetcontrol\headsetcontrol.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "{#Root}\installer\THIRD_PARTY_NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{app}\WirelessBattery.monitor-only"; Check: IsAdminInstallMode
Type: files; Name: "{app}\WirelessBattery.full-install"; Check: not IsAdminInstallMode

[Icons]
Name: "{autoprograms}\Wireless Battery"; Filename: "{app}\WirelessBattery.exe"

[Run]
Filename: "{app}\WirelessBattery.exe"; Description: "Start Wireless Battery now"; Flags: nowait postinstall skipifsilent runasoriginaluser
Filename: "https://ko-fi.com/krisgfx"; Description: "Enjoying Wireless Battery? Support it on Ko-fi"; Flags: shellexec postinstall unchecked skipifsilent nowait runasoriginaluser

[Code]
#include "cleanup-service.iss"

const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#AppGuid}_is1';
  AppWindowClass = 'WirelessBatteryWnd';
  CloseWindowMessage = $0010; { WM_CLOSE }

var
  RestoreServiceOnExit: Boolean;
  CleanupInstallError: Integer;
  PreviousAppDirectory: String;

function UninstallDirectory(Param: String): String;
begin
  { Full-mode uninstall runs as administrator, even when the selected app directory is writable. }
  if IsAdminInstallMode() then
    Result := ExpandConstant('{#CleanupDir}')
  else
    Result := ExpandConstant('{app}');
end;

procedure QuitRunningApp();
var
  Window: HWND;
  Attempt: Integer;
begin
  if not FileExists(ExpandConstant('{app}\WirelessBattery.exe')) then
    Exit;
  Window := FindWindowByClassName(AppWindowClass);
  if Window = 0 then
    Exit;
  if not PostMessage(Window, CloseWindowMessage, 0, 0) then
    Exit;
  for Attempt := 1 to 50 do
  begin
    if FindWindowByClassName(AppWindowClass) = 0 then
      Exit;
    Sleep(100);
  end;
end;

function RunValueForDirectory(Directory: String): String;
begin
  Result := '"' + AddBackslash(Directory) + 'WirelessBattery.exe"';
end;

{ Limit removal to the executable managed by this installation or the previous installation at this scope. }
procedure RemoveOwnAutostart();
var
  Value: String;
begin
  if RegQueryStringValue(HKCU, RunKey, 'WirelessBattery', Value) and
    ((CompareText(Value, RunValueForDirectory(ExpandConstant('{app}'))) = 0) or
    ((PreviousAppDirectory <> '') and (CompareText(Value, RunValueForDirectory(PreviousAppDirectory)) = 0))) then
    RegDeleteValue(HKCU, RunKey, 'WirelessBattery');
end;

{ True if this account can create the chosen folder (or write to it if it already exists).
  Without administrator rights, folders such as D:\Programs or Program Files are often read-only. }
function CanWriteTo(Dir: String): Boolean;
var
  Parent, Probe: String;
begin
  Dir := RemoveBackslashUnlessRoot(Dir);
  if DirExists(Dir) then
  begin
    Probe := AddBackslash(Dir) + '~wirelessbattery-write-test.tmp';
    Result := SaveStringToFile(Probe, '', False);
    DeleteFile(Probe);
    exit;
  end;
  { Find the nearest folder that exists and check that a new folder can be created in it. }
  Parent := Dir;
  while not DirExists(Parent) do
  begin
    if ExtractFileDir(Parent) = Parent then
    begin
      Result := False;  { the drive itself does not exist }
      exit;
    end;
    Parent := ExtractFileDir(Parent);
  end;
  Probe := AddBackslash(Parent) + '~wirelessbattery-write-test';
  Result := CreateDir(Probe);
  if Result then
    RemoveDir(Probe);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  { Not in silent installs: there the wizard would wait on a hidden page forever. }
  if (CurPageID = wpSelectDir) and not WizardSilent() and not IsAdminInstallMode() and
    not CanWriteTo(WizardDirValue()) then
  begin
    MsgBox('Your account cannot create or write to this folder without administrator rights:' + #13#10 +
      WizardDirValue() + #13#10#13#10 +
      'Choose a folder you own, or close Setup and run it again without /CURRENTUSER.', mbError, MB_OK);
    Result := False;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  WasRunning: Boolean;
  ErrorCode: Integer;
begin
  Result := '';
  RegQueryStringValue(HKA, UninstallKey, 'Inno Setup: App Path', PreviousAppDirectory);
  if not IsAdminInstallMode() then
    Exit;
  if not VerifyCleanupServicePath(False) then
  begin
    Result := 'The memory cleanup service requires an administrator-protected Program Files directory.';
    Exit;
  end;
  ErrorCode := StopInstalledCleanupService(False, WasRunning);
  if ErrorCode = 0 then
    RestoreServiceOnExit := RestoreServiceOnExit or WasRunning
  else
    Result := 'Could not stop the memory cleanup service. Windows error ' + IntToStr(ErrorCode) + '.';
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    QuitRunningApp();  { upgrade: close the old version so its files can be replaced }
  if CurStep = ssPostInstall then
  begin
    if IsAdminInstallMode() then
    begin
      CleanupInstallError := ConfigureCleanupService();
      if CleanupInstallError = 0 then
        RestoreServiceOnExit := False
      else
      begin
        Log('Could not install the memory cleanup service. Windows error ' + IntToStr(CleanupInstallError));
        SuppressibleMsgBox('The memory cleanup service could not be installed or started. ' +
          'Run the installer again to repair it. Windows error ' + IntToStr(CleanupInstallError) + '.',
          mbError, MB_OK, IDOK);
      end;
    end;
    { Same value the app's own "Start with Windows" menu item writes, so the two stay in sync. }
    if WizardIsTaskSelected('autostart') then
      RegWriteStringValue(HKCU, RunKey, 'WirelessBattery', RunValueForDirectory(ExpandConstant('{app}')))
    else
      RemoveOwnAutostart();
  end;
end;

procedure DeinitializeSetup();
begin
  if RestoreServiceOnExit then
    RestoreCleanupService();
end;

function GetCustomSetupExitCode(): Integer;
begin
  Result := CleanupInstallError;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ErrorCode: Integer;
  WasRunning: Boolean;
begin
  if CurUninstallStep = usUninstall then
  begin
    if IsAdminInstallMode() then
    begin
      ErrorCode := StopInstalledCleanupService(True, WasRunning);
      if ErrorCode <> 0 then
        RaiseException('Could not remove the memory cleanup service. Windows error ' +
          IntToStr(ErrorCode) + '. Try uninstalling again.');
    end;
    QuitRunningApp();
  end;
  if CurUninstallStep = usPostUninstall then
  begin
    RemoveOwnAutostart();
    RegDeleteKeyIncludingSubkeys(HKCU, 'Software\WirelessBattery');
  end;
end;
