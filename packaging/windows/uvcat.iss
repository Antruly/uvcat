; Inno Setup script for uvcat Windows x64 installer.
; Build with ISCC /DAppVersion=<VERSION> /DStageDir=... /DOutputDir=... uvcat.iss

#ifndef AppVersion
  #define AppVersion "0.2.0"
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

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\uvcat\uvcat"; Filename: "{app}\uvcat-run.bat"; WorkingDir: "{app}"; IconFilename: "{app}\uvcat.exe"
Name: "{autoprograms}\uvcat\uvcat 说明"; Filename: "{app}\WINDOWS-NOTES.txt"
Name: "{autodesktop}\uvcat"; Filename: "{app}\uvcat-run.bat"; WorkingDir: "{app}"; IconFilename: "{app}\uvcat.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "uvcat"; ValueData: """{app}\uvcat-run.bat"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\uvcat-run.bat"; Description: "{cm:LaunchProgram,uvcat}"; Flags: nowait postinstall skipifsilent shellexec
Filename: "http://127.0.0.1:8730/"; Description: "在浏览器中打开 uvcat（http://127.0.0.1:8730/）"; Flags: postinstall shellexec nowait skipifsilent

[UninstallDelete]
Type: filesandordirs; Name: "{app}\data"
