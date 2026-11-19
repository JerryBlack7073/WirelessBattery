const
  CleanupServiceName = 'WirelessBatteryCleanup';
  CleanupServiceKey = 'SYSTEM\CurrentControlSet\Services\WirelessBatteryCleanup';
  CleanupServiceExe = '{#CleanupDir}\WirelessBatteryCleanup.exe';
  CleanupVerifier = 'VerifyWirelessBatteryService.exe';
  ManagerConnect = $0001;
  ManagerCreateService = $0002;
  ServiceChangeConfig = $0002;
  ServiceQueryStatus = $0004;
  ServiceStart = $0010;
  ServiceStop = $0020;
  ServiceDelete = $10000;
  ServiceOwnProcess = $0010;
  ServiceAutoStart = 2;
  ServiceErrorNormal = 1;
  ServiceNoChange = $FFFFFFFF;
  ServiceStopped = 1;
  ServiceRunning = 4;
  ServicePaused = 7;
  ErrorServiceAlreadyRunning = 1056;
  ErrorServiceMissing = 1060;
  ErrorServiceNotActive = 1062;
  ErrorAccessDenied = 5;
  ErrorTimeout = 1460;
  ErrorInstallFailure = 1603;

type
  TCleanupServiceStatus = record
    ServiceType, CurrentState, ControlsAccepted, Win32ExitCode,
      ServiceSpecificExitCode, CheckPoint, WaitHint: Cardinal;
  end;

function ScOpenManager(Machine, Database: THandle; DesiredAccess: Cardinal): THandle;
  external 'OpenSCManagerW@advapi32.dll stdcall';
function ScOpen(Manager: THandle; Name: String; DesiredAccess: Cardinal): THandle;
  external 'OpenServiceW@advapi32.dll stdcall';
function ScCreate(Manager: THandle; Name, DisplayName: String;
  DesiredAccess, ServiceType, StartType, ErrorControl: Cardinal; ImagePath: String;
  Group, Tag, Dependencies, Account, Password: THandle): THandle;
  external 'CreateServiceW@advapi32.dll stdcall';
function ScChange(Service: THandle; ServiceType, StartType, ErrorControl: Cardinal;
  ImagePath, Group, Tag, Dependencies, Account, Password, DisplayName: THandle): Boolean;
  external 'ChangeServiceConfigW@advapi32.dll stdcall';
function ScQuery(Service: THandle; var Status: TCleanupServiceStatus): Boolean;
  external 'QueryServiceStatus@advapi32.dll stdcall';
function ScControl(Service: THandle; Control: Cardinal; var Status: TCleanupServiceStatus): Boolean;
  external 'ControlService@advapi32.dll stdcall';
function ScStart(Service: THandle; Count: Cardinal; Arguments: THandle): Boolean;
  external 'StartServiceW@advapi32.dll stdcall';
function ScDelete(Service: THandle): Boolean;
  external 'DeleteService@advapi32.dll stdcall';
function ScClose(Handle: THandle): Boolean;
  external 'CloseServiceHandle@advapi32.dll stdcall';

function QuotedCleanupServicePath(): String;
begin
  Result := '"' + ExpandConstant(CleanupServiceExe) + '"';
end;

function IsOurCleanupService(): Boolean;
var
  ImagePath: String;
begin
  Result := RegQueryStringValue(HKLM, CleanupServiceKey, 'ImagePath', ImagePath) and
    (CompareText(ImagePath, QuotedCleanupServicePath()) = 0);
end;

function OpenCleanupService(Access: Cardinal; var Service: THandle): Integer;
var
  Manager: THandle;
begin
  Result := 0;
  Service := 0;
  Manager := ScOpenManager(0, 0, ManagerConnect);
  if Manager = 0 then
  begin
    Result := DLLGetLastError();
    Exit;
  end;
  Service := ScOpen(Manager, CleanupServiceName, Access);
  if Service = 0 then
    Result := DLLGetLastError();
  ScClose(Manager);
end;

function StopCleanupService(Service: THandle; var WasRunning: Boolean): Integer;
var
  Attempt: Integer;
  Status: TCleanupServiceStatus;
begin
  WasRunning := False;
  for Attempt := 1 to 450 do
  begin
    if not ScQuery(Service, Status) then
    begin
      Result := DLLGetLastError();
      Exit;
    end;
    if Status.CurrentState = ServiceStopped then
    begin
      Result := 0;
      Exit;
    end;
    WasRunning := True;
    if (Status.CurrentState = ServiceRunning) or (Status.CurrentState = ServicePaused) then
    begin
      if not ScControl(Service, 1, Status) then
      begin
        Result := DLLGetLastError();
        if Result <> ErrorServiceNotActive then
          Exit;
      end;
    end;
    Sleep(100);
  end;
  Result := ErrorTimeout;
end;

function WaitForCleanupService(Service: THandle): Integer;
var
  Attempt: Integer;
  Status: TCleanupServiceStatus;
begin
  for Attempt := 1 to 300 do
  begin
    if not ScQuery(Service, Status) then
    begin
      Result := DLLGetLastError();
      Exit;
    end;
    if Status.CurrentState = ServiceRunning then
    begin
      Result := 0;
      Exit;
    end;
    if Status.CurrentState = ServiceStopped then
    begin
      Result := Status.Win32ExitCode;
      if Result = 0 then
        Result := ErrorServiceNotActive;
      Exit;
    end;
    Sleep(100);
  end;
  Result := ErrorTimeout;
end;

function StartCleanupService(Service: THandle): Integer;
begin
  if not ScStart(Service, 0, 0) then
  begin
    Result := DLLGetLastError();
    if Result <> ErrorServiceAlreadyRunning then
      Exit;
  end;
  Result := WaitForCleanupService(Service);
end;

function StopInstalledCleanupService(Remove: Boolean; var WasRunning: Boolean): Integer;
var
  Service: THandle;
  Access: Cardinal;
begin
  WasRunning := False;
  Access := ServiceQueryStatus or ServiceStop;
  if Remove then
    Access := Access or ServiceDelete;
  Result := OpenCleanupService(Access, Service);
  if Result = ErrorServiceMissing then
    Result := 0;
  if Service = 0 then
    Exit;
  try
    if not IsOurCleanupService() then
    begin
      Result := ErrorAccessDenied;
      Exit;
    end;
    Result := StopCleanupService(Service, WasRunning);
    if (Result = 0) and Remove then
      if not ScDelete(Service) then
        Result := DLLGetLastError();
  finally
    ScClose(Service);
  end;
end;

function VerifyCleanupServicePath(RequireBinary: Boolean): Boolean;
var
  Verifier, Arguments: String;
  ExitCode: Integer;
begin
  Verifier := ExpandConstant('{tmp}\' + CleanupVerifier);
  if not FileExists(Verifier) then
    ExtractTemporaryFile(CleanupVerifier);
  Arguments := '--check-install-path';
  if RequireBinary then
    Arguments := '--check-installed-binary';
  Result := Exec(Verifier, Arguments, '', SW_HIDE, ewWaitUntilTerminated, ExitCode) and (ExitCode = 0);
end;

function ConfigureCleanupService(): Integer;
var
  Manager, Service: THandle;
  Access: Cardinal;
  Created, WasRunning: Boolean;
begin
  if not VerifyCleanupServicePath(True) then
  begin
    Result := ErrorAccessDenied;
    Exit;
  end;
  Access := ServiceChangeConfig or ServiceQueryStatus or ServiceStart or ServiceStop or ServiceDelete;
  Created := False;
  Result := OpenCleanupService(Access, Service);
  if Result = ErrorServiceMissing then
  begin
    Manager := ScOpenManager(0, 0, ManagerCreateService);
    if Manager = 0 then
    begin
      Result := DLLGetLastError();
      Exit;
    end;
    Service := ScCreate(Manager, CleanupServiceName, 'Wireless Battery Memory Cleanup',
      Access, ServiceOwnProcess, ServiceAutoStart, ServiceErrorNormal,
      QuotedCleanupServicePath(), 0, 0, 0, 0, 0);
    Result := 0;
    if Service = 0 then
      Result := DLLGetLastError();
    ScClose(Manager);
    Created := Service <> 0;
  end;
  if Service = 0 then
    Exit;
  try
    if not IsOurCleanupService() then
      Result := ErrorAccessDenied
    else if not ScChange(Service, ServiceNoChange, ServiceAutoStart, ServiceNoChange, 0, 0, 0, 0, 0, 0, 0) then
      Result := DLLGetLastError()
    else if not Exec(ExpandConstant('{sys}\sc.exe'), 'privs ' + CleanupServiceName +
      ' SeProfileSingleProcessPrivilege/SeIncreaseQuotaPrivilege', '', SW_HIDE, ewWaitUntilTerminated, Result) then
      Result := ErrorInstallFailure;
    if Result = 0 then
      Result := StartCleanupService(Service);
    if (Result <> 0) and Created then
      if StopCleanupService(Service, WasRunning) = 0 then
        ScDelete(Service);
  finally
    ScClose(Service);
  end;
end;

procedure RestoreCleanupService();
var
  Service: THandle;
  ErrorCode: Integer;
begin
  if OpenCleanupService(ServiceQueryStatus or ServiceStart, Service) <> 0 then
    Exit;
  try
    if IsOurCleanupService() and VerifyCleanupServicePath(True) then
    begin
      ErrorCode := StartCleanupService(Service);
      if ErrorCode <> 0 then
        Log('Could not restore the cleanup service. Windows error ' + IntToStr(ErrorCode));
    end;
  finally
    ScClose(Service);
  end;
end;
