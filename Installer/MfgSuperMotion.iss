; MFG SUPER MOTION - the installer, made of the published folder (Inno Setup 6).
; Run by ARMO.fsproj after "Publish" with:  ISCC /DPublishDir=<folder> /DSetupDir=<folder> /DAppVersion=<x.y.z>
; By hand: publish first, then compile this file as it is (the folders below are the defaults).
#ifndef PublishDir
  #define PublishDir "C:\dev\mfg super motion pub"
#endif
#ifndef SetupDir
  #define SetupDir "C:\dev\mfg super motion pub set up"
#endif
#ifndef AppVersion
  #define AppVersion "1.1.4"
#endif
#define AppName "MFG SUPER MOTION"
#define AppExe "Mfg Super Motion.exe"
#define AppPublisher "NODIX TECH"
#define AppUrl "https://mfg-super-motion.com"

[Setup]
; The same AppId in every version: a newer installer updates the one that is there.
AppId={{6B2C3E1A-8D47-4F7B-9C55-2A1E7D90B3F4}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppUrl}
AppSupportURL=https://github.com/NODIX-TECH/MFG-SUPER-MOTION
AppUpdatesURL=https://github.com/NODIX-TECH/MFG-SUPER-MOTION
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
SetupIconFile=..\ARMO\Assets\armo.ico
OutputDir={#SetupDir}
OutputBaseFilename=MFG-SUPER-MOTION-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; 64-bit Windows 10 and later only: the engine is a 64-bit program.
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
; For the user who installs it, without administrator rights: into %LOCALAPPDATA%\Programs. The app's own folder
; can then be written to, and the engine it downloads lies beside it, in Engine\ - and is replaced by a newer one
; without asking Windows for anything.
PrivilegesRequired=lowest
; The app, and the engine it started, are closed before their files are replaced.
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "arabic"; MessagesFile: "compiler:Languages\Arabic.isl"
Name: "french"; MessagesFile: "compiler:Languages\French.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; Everything the publish put there, folders and all - the engine too (Engine, since round 50: nothing to download).
; (Archives someone kept in the published folder are not the app: left out.)
Source: "{#PublishDir}\*"; DestDir: "{app}"; Excludes: "*.rar,*.zip,*.7z"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallDelete]
; What an older version may have left in the program's folder. (Settings, what the app has learnt and its logs are
; the user's, in %LOCALAPPDATA%\MFG SUPER MOTION: they stay.)
Type: filesandordirs; Name: "{app}\Engine"
; The engine the app downloaded for itself.
Type: filesandordirs; Name: "{localappdata}\MFG SUPER MOTION\EngineFiles"

[Code]
// The engine (Engine\nvngx.dll, a program of its own) may still be running when the app was closed by force.
procedure StopEngine();
var
  Code: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM "Mfg Super Motion.exe"', '', SW_HIDE, ewWaitUntilTerminated, Code);
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM nvngx.dll', '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopEngine();
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  StopEngine();
  Result := True;
end;
