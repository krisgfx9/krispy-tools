; Inno Setup script for Krispy Tools, the hub of the suite (https://jrsoftware.org/isinfo.php).
; Per-user install by default: no administrator rights needed, installs to %LOCALAPPDATA%\Programs\KrispyTools.
; Setup installs only KrispyTools.exe. The apps the user ticks are installed by the hub itself on its first run
; (KrispyTools.exe --install batteryhub,nowplaying,volumemixer,pomodoro,todo), downloaded from the release and signature-checked,
; each into %LOCALAPPDATA%\Programs\KrispyTools\<id> (an existing BatteryHub-Setup install is updated where it is).
; Build with apps\krispytools\installer\build-installer.ps1 (or: ISCC /DAppVersion=1.2.3 KrispyTools.iss).

#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#define Root "..\..\.."

[Setup]
AppId={{52291167-42A3-4590-AE49-27A282AAB815}
AppName=Krispy Tools
AppVersion={#AppVersion}
AppVerName=Krispy Tools {#AppVersion}
AppPublisher=BatteryHub contributors
AppCopyright=Copyright (C) 2026 BatteryHub contributors
VersionInfoVersion={#AppVersion}
VersionInfoDescription=Krispy Tools Setup
VersionInfoProductName=Krispy Tools
VersionInfoProductVersion={#AppVersion}
DefaultDirName={autopf}\KrispyTools
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#Root}\dist
OutputBaseFilename=KrispyTools-Setup-{#AppVersion}
SetupIconFile={#Root}\apps\krispytools\res\app.ico
UninstallDisplayIcon={app}\KrispyTools.exe
UninstallDisplayName=Krispy Tools
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; The hub updates itself by running this setup silently and exiting; Restart Manager closes it if it is still open.
CloseApplications=yes
RestartApplications=no
#ifdef Sign
SignTool=sign
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "batteryhub"; Description: "BatteryHub - battery levels of your wireless devices on the taskbar"; GroupDescription: "Install these apps now (Krispy Tools downloads them after Setup):"
Name: "nowplaying"; Description: "Now Playing - cover art, title and media buttons for what is playing"; GroupDescription: "Install these apps now (Krispy Tools downloads them after Setup):"
Name: "volumemixer"; Description: "Volume Mixer - volume of each app from the tray"; GroupDescription: "Install these apps now (Krispy Tools downloads them after Setup):"
Name: "pomodoro"; Description: "Pomodoro - a focus timer in the tray"; GroupDescription: "Install these apps now (Krispy Tools downloads them after Setup):"; Flags: unchecked
Name: "todo"; Description: "To-do - a to-do list you tick off from the tray"; GroupDescription: "Install these apps now (Krispy Tools downloads them after Setup):"; Flags: unchecked

[Files]
Source: "{#Root}\KrispyTools.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Krispy Tools"; Filename: "{app}\KrispyTools.exe"

[Run]
; First install: the hub opens and installs the ticked apps (as the signed-in user, also after an all-users setup).
Filename: "{app}\KrispyTools.exe"; Parameters: "--install {code:SelectedApps}"; Flags: nowait runasoriginaluser; Check: AppsSelected and not IsHubUpdate
Filename: "{app}\KrispyTools.exe"; Description: "Open Krispy Tools"; Flags: nowait postinstall skipifsilent runasoriginaluser; Check: not AppsSelected and not IsHubUpdate
; The hub updated itself (/KRISPYUPDATE=1): open it again.
Filename: "{app}\KrispyTools.exe"; Flags: nowait runasoriginaluser; Check: IsHubUpdate

[Code]
function IsHubUpdate(): Boolean;
begin
  Result := ExpandConstant('{param:KRISPYUPDATE|0}') = '1';
end;

function SelectedApps(Param: String): String;
begin
  Result := '';
  if WizardIsTaskSelected('batteryhub') then Result := Result + ',batteryhub';
  if WizardIsTaskSelected('nowplaying') then Result := Result + ',nowplaying';
  if WizardIsTaskSelected('volumemixer') then Result := Result + ',volumemixer';
  if WizardIsTaskSelected('pomodoro') then Result := Result + ',pomodoro';
  if WizardIsTaskSelected('todo') then Result := Result + ',todo';
  if Result <> '' then Delete(Result, 1, 1);
end;

function AppsSelected(): Boolean;
begin
  Result := SelectedApps('') <> '';
end;
