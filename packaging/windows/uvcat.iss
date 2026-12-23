; Inno Setup script for uvcat Windows x64 installer.
; Build with ISCC /DAppVersion=<VERSION> /DStageDir=... /DOutputDir=... uvcat.iss

#ifndef AppVersion
  #define AppVersion "0.3.5"
#endif
#ifndef StageDir
  #define StageDir "..\..\build-win\pkgroot\uvcat"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\dist"
#endif
#ifndef OutputBaseName
  #define OutputBaseName "uvcat-" + AppVersion + "-windows-x64-setup"
#endif
#ifndef ArchAllowed
  #define ArchAllowed "x64compatible"
#endif

[Setup]
AppId={{7B6B63F2-4E4C-4A4E-9D0A-6A7C8A5B6C01}
AppName=uvcat
AppVersion={#AppVersion}
AppVerName=uvcat {#AppVersion}
AppPublisher=zhuweiye
AppPublisherURL=https://github.com/Antruly/uvcat
AppSupportURL=https://github.com/Antruly/uvcat
AppUpdatesURL=https://github.com/Antruly/uvcat
DefaultDirName={localappdata}\uvcat
DefaultGroupName=uvcat
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed={#ArchAllowed}
ArchitecturesInstallIn64BitMode={#ArchAllowed}
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseName}
MinVersion=6.1sp1
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
LicenseFile={#StageDir}\LICENSE
UninstallDisplayName=uvcat
UninstallDisplayIcon={app}\uvcat.exe
SetupIconFile=uvcat.ico
VersionInfoVersion={#AppVersion}
VersionInfoDescription=uvcat database workbench
VersionInfoProductName=uvcat
VersionInfoProductVersion={#AppVersion}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "autostart"; Description: "开机时自动启动 uvcat（当前用户）"; GroupDescription: "其他选项："; Flags: unchecked
Name: "installservice"; Description: "安装为 Windows 服务（开机自动启动，需要管理员权限）"; GroupDescription: "服务选项："; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\uvcat\uvcat"; Filename: "{app}\uvcat-run.bat"; WorkingDir: "{app}"; IconFilename: "{app}\uvcat.exe"
Name: "{autoprograms}\uvcat\uvcat 说明"; Filename: "{app}\WINDOWS-NOTES.txt"
Name: "{autodesktop}\uvcat"; Filename: "{app}\uvcat-run.bat"; WorkingDir: "{app}"; IconFilename: "{app}\uvcat.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "uvcat"; ValueData: """{app}\uvcat-run.bat"""; Flags: uninsdeletevalue; Tasks: autostart and not installservice

[Run]
Filename: "{app}\uvcat-run.bat"; Description: "{cm:LaunchProgram,uvcat}"; Flags: nowait postinstall skipifsilent shellexec; Tasks: not installservice
Filename: "http://127.0.0.1:8730/"; Description: "在浏览器中打开 uvcat（http://127.0.0.1:8730/）"; Flags: postinstall shellexec nowait skipifsilent; Check: NotServiceSetupFailed

[UninstallDelete]
Type: filesandordirs; Name: "{app}\data"

[Code]
var
  ServiceSetupFailed: Boolean;
  WasServiceInstalled: Boolean;

function NotServiceSetupFailed: Boolean;
begin
  Result := not ServiceSetupFailed;
end;

function ReadSetupLogTail(const FileName: String): String;
var
  Raw: AnsiString;
  S: String;
begin
  Result := '';
  if LoadStringFromFile(FileName, Raw) then
  begin
    S := Raw;
    if Length(S) > 1200 then
      S := Copy(S, Length(S) - 1199, 1200);
    Result := S;
  end;
end;

procedure InstallUvcatService;
var
  ExePath, Params, LogPath, Details: String;
  ResultCode: Integer;
begin
  ExePath := ExpandConstant('{app}\uvcat.exe');
  LogPath := ExpandConstant('{commonappdata}\uvcat\service-setup.log');
  Params := '--service-install --web-root "' +
            ExpandConstant('{app}\web') + '" --data-dir "' +
            ExpandConstant('{commonappdata}\uvcat') + '"';
  Log('Installing Windows service: ' + ExePath + ' ' + Params);
  if not ShellExec('runas', ExePath, Params, ExpandConstant('{app}'),
                   SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    ServiceSetupFailed := True;
    MsgBox('无法启动服务安装程序（需要管理员权限 / UAC 提权）。' + #13#10 +
           '请以管理员身份运行安装程序，或在安装完成后以管理员身份执行：' + #13#10 +
           ExePath + ' ' + Params, mbError, MB_OK);
    Exit;
  end;
  if ResultCode <> 0 then
  begin
    ServiceSetupFailed := True;
    Details := ReadSetupLogTail(LogPath);
    MsgBox('安装 Windows 服务失败（退出码 ' + IntToStr(ResultCode) + '）。' + #13#10 +
           '请确认已允许管理员提权、8730 端口未被占用，且安装目录与数据目录可访问。' + #13#10 +
           Details, mbError, MB_OK);
    Exit;
  end;
  Log('Windows service uvcat installed and started.');
  Sleep(500);
end;

procedure UninstallUvcatService;
var
  ExePath, Params, LogPath, Details: String;
  ResultCode: Integer;
begin
  if not RegKeyExists(HKEY_LOCAL_MACHINE, 'SYSTEM\CurrentControlSet\Services\uvcat') then
  begin
    Log('Windows service uvcat is not installed; skipping service removal.');
    Exit;
  end;
  ExePath := ExpandConstant('{app}\uvcat.exe');
  if not FileExists(ExePath) then
    Exit;
  LogPath := ExpandConstant('{commonappdata}\uvcat\service-setup.log');
  Params := '--service-uninstall --data-dir "' +
            ExpandConstant('{commonappdata}\uvcat') + '"';
  Log('Removing Windows service: ' + ExePath + ' ' + Params);
  if not ShellExec('runas', ExePath, Params, ExpandConstant('{app}'),
                   SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    MsgBox('无法以管理员权限停止并删除 uvcat 服务。' + #13#10 +
           '如需彻底卸载，请以管理员身份执行：' + #13#10 +
           ExePath + ' ' + Params, mbError, MB_OK);
    Exit;
  end;
  if ResultCode <> 0 then
  begin
    Details := ReadSetupLogTail(LogPath);
    MsgBox('停止或删除 uvcat 服务失败（退出码 ' + IntToStr(ResultCode) + '）。' + #13#10 +
           Details, mbError, MB_OK);
    Exit;
  end;
  Log('Windows service uvcat stopped and removed.');
end;

function UvcatServiceInstalled: Boolean;
begin
  Result := RegKeyExists(HKEY_LOCAL_MACHINE, 'SYSTEM\CurrentControlSet\Services\uvcat');
end;

function QueryUvcatServiceState: String;
var
  OutFile: String;
  Raw: AnsiString;
  S: String;
  ResultCode: Integer;
begin
  Result := '';
  OutFile := ExpandConstant('{tmp}\uvcat-service-state.txt');
  DeleteFile(OutFile);
  Exec('cmd.exe', '/C sc.exe query uvcat > "' + OutFile + '" 2>&1', '',
       SW_HIDE, ewWaitUntilTerminated, ResultCode);
  if LoadStringFromFile(OutFile, Raw) then
  begin
    S := Raw;
    Result := Uppercase(S);
  end;
  DeleteFile(OutFile);
end;

function UvcatServiceRunning: Boolean;
var
  S: String;
begin
  S := QueryUvcatServiceState;
  Result := Pos('RUNNING', S) > 0;
end;

function UvcatServiceStopped: Boolean;
var
  S: String;
begin
  S := QueryUvcatServiceState;
  Result := (Pos('STOPPED', S) > 0) and (Pos('STOP_PENDING', S) = 0);
end;

function UvcatProcessRunning: Boolean;
var
  OutFile: String;
  Raw: AnsiString;
  S: String;
  ResultCode: Integer;
begin
  Result := False;
  OutFile := ExpandConstant('{tmp}\uvcat-process-list.txt');
  DeleteFile(OutFile);
  Exec('cmd.exe', '/C tasklist /FI "IMAGENAME eq uvcat.exe" /NH > "' +
       OutFile + '" 2>&1', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  if LoadStringFromFile(OutFile, Raw) then
  begin
    S := Raw;
    Result := Pos('UVCAT.EXE', Uppercase(S)) > 0;
  end;
  DeleteFile(OutFile);
end;

function KillUvcatProcesses: Boolean;
var
  ResultCode: Integer;
  I: Integer;
begin
  Exec('taskkill.exe', '/F /T /IM uvcat.exe', '', SW_HIDE,
       ewWaitUntilTerminated, ResultCode);
  for I := 1 to 20 do
  begin
    if not UvcatProcessRunning then
    begin
      Result := True;
      Exit;
    end;
    Sleep(250);
  end;
  Result := not UvcatProcessRunning;
end;

function StopUvcatService: Boolean;
var
  ResultCode: Integer;
  I: Integer;
begin
  Result := False;
  if not ShellExec('runas', ExpandConstant('{sys}\sc.exe'), 'stop uvcat',
                   '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
    Exit;
  for I := 1 to 120 do
  begin
    if UvcatServiceStopped then
    begin
      Result := True;
      Exit;
    end;
    Sleep(250);
  end;
  Result := UvcatServiceStopped;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  SvcRunning: Boolean;
  AppRunning: Boolean;
begin
  Result := '';
  WasServiceInstalled := UvcatServiceInstalled;
  SvcRunning := WasServiceInstalled and UvcatServiceRunning;
  AppRunning := UvcatProcessRunning;
  if WasServiceInstalled then
  begin
    if SvcRunning then
    begin
      if not WizardSilent then
      begin
        if MsgBox('检测到 uvcat 服务正在运行。' + #13#10 + #13#10 +
                  '是否停止服务并继续安装更新？' + #13#10 +
                  '选择「是」：停止服务并安装更新，完成后自动重新启动服务。' + #13#10 +
                  '选择「否」：取消安装。',
                  mbConfirmation, MB_YESNO) <> IDYES then
        begin
          Result := '安装已取消：请先停止 uvcat 服务后再运行安装程序。';
          Exit;
        end;
      end;
      if not StopUvcatService then
      begin
        Result := '无法停止 uvcat 服务（需要管理员权限）。请同意 UAC 提权，或手动停止 uvcat 服务后重试。';
        Exit;
      end;
      Log('uvcat service stopped for upgrade.');
    end;
    if UvcatProcessRunning then
    begin
      if not KillUvcatProcesses then
      begin
        Result := '无法结束正在运行的 uvcat.exe 进程，请手动关闭后重试。';
        Exit;
      end;
    end;
  end
  else if AppRunning then
  begin
    if not WizardSilent then
    begin
      if MsgBox('检测到 uvcat 正在运行。' + #13#10 + #13#10 +
                '是否结束进程并继续安装更新？',
                mbConfirmation, MB_YESNO) <> IDYES then
      begin
        Result := '安装已取消：请先退出 uvcat 后再运行安装程序。';
        Exit;
      end;
    end;
    if not KillUvcatProcesses then
    begin
      Result := '无法结束正在运行的 uvcat 进程，请手动关闭后重试。';
      Exit;
    end;
    Log('uvcat process stopped for upgrade.');
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    // 覆盖安装已有服务时恢复/启动服务；首次安装由任务复选框决定。
    if WasServiceInstalled or WizardIsTaskSelected('installservice') then
      InstallUvcatService;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    UninstallUvcatService;
end;
