#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef VersionNum
  #define VersionNum AppVersion
#endif
#ifndef BinDir
  #define BinDir "..\build\bin"
#endif

[Setup]
AppId={{B3F0A7E2-5C1D-4E8A-9F62-7D41C0E5A913}
AppName=Lenscord
AppVersion={#AppVersion}
AppVerName=Lenscord {#AppVersion}
AppPublisher=The Lenscord Authors
VersionInfoVersion={#VersionNum}
VersionInfoProductName=Lenscord
VersionInfoDescription=Lenscord Setup
DefaultDirName={autopf}\Lenscord
DisableDirPage=yes
DisableProgramGroupPage=yes
OutputDir=Output
OutputBaseFilename=Lenscord-Setup-{#AppVersion}
SetupIconFile=..\app\lenscord.ico
UninstallDisplayIcon={app}\Lenscord.exe
UninstallDisplayName=Lenscord
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
CloseApplications=yes
AppMutex=Local\LenscordSingleInstance

[Languages]
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
de.Win11Required=Lenscord benötigt Windows 11, weil virtuelle Kameras erst ab Windows 11 unterstützt werden.
en.Win11Required=Lenscord requires Windows 11 because virtual cameras are only supported from Windows 11 on.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Dirs]
Name: "{commonappdata}\Lenscord"; Permissions: users-modify everyone-readexec

[Files]
Source: "{#BinDir}\Lenscord.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\LenscordVCam.dll"; DestDir: "{app}"; Flags: ignoreversion regserver restartreplace uninsrestartdelete
Source: "{#BinDir}\plugins\*"; DestDir: "{app}\plugins"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; DestName: "THIRD_PARTY_NOTICES.txt"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Lenscord"; Filename: "{app}\Lenscord.exe"
Name: "{autodesktop}\Lenscord"; Filename: "{app}\Lenscord.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Lenscord.exe"; Description: "{cm:LaunchProgram,Lenscord}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallDelete]
Type: files; Name: "{app}\*.old-*"
Type: filesandordirs; Name: "{commonappdata}\Lenscord"

[Code]
function InitializeSetup(): Boolean;
var
  Version: TWindowsVersion;
begin
  GetWindowsVersionEx(Version);
  Result := Version.Build >= 22000;
  if not Result then
    SuppressibleMsgBox(CustomMessage('Win11Required'), mbCriticalError, MB_OK, IDOK);
end;
