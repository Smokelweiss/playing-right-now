; Playing Right Now - Windows installer for the OBS Studio plugin.
;
; Compiled by tools\package-installer.ps1, which stages the plugin with
; `cmake --install` and passes the defines below:
;
;   ISCC /DStageDir=<dir> /DOutDir=<dir> /DAppVersion=<ver> /DSourceRoot=<repo> installer.iss
;
; The plugin is installed into the folder OBS Studio scans on Windows:
;   C:\ProgramData\obs-studio\plugins\playing-right-now\

#ifndef StageDir
  #define StageDir "stage"
#endif

#ifndef OutDir
  #define OutDir "dist"
#endif

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif

#ifndef SourceRoot
  #define SourceRoot ".."
#endif

#ifndef VersionInfo
  #define VersionInfo "0.0.0.0"
#endif

#ifndef AppIdValue
  #define AppIdValue "{{7C4A9B6E-2F19-4C3D-9A55-6E2B8D1F4C07}"
#endif

#ifndef InstallDir
  #define InstallDir "{commonappdata}\obs-studio\plugins\playing-right-now"
#endif

#ifndef Privs
  #define Privs "admin"
#endif

#ifndef SetupName
  #define SetupName "playing-right-now-" + AppVersion + "-windows-x64-setup"
#endif

#define AppName "Playing Right Now"
#define AppRepo "https://github.com/Smokelweiss/playing-right-now"

[Setup]
; Stable id: upgrades reuse the same uninstall entry instead of stacking.
AppId={#AppIdValue}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Smokelweiss
AppPublisherURL={#AppRepo}
AppSupportURL={#AppRepo}/issues
AppUpdatesURL={#AppRepo}/releases
VersionInfoVersion={#VersionInfo}
LicenseFile={#SourceRoot}\LICENSE
InfoBeforeFile={#SourceRoot}\tools\installer-notes.txt
OutputDir={#OutDir}
OutputBaseFilename={#SetupName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
DefaultDirName={#InstallDir}
DefaultGroupName={#AppName}
DisableDirPage=yes
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired={#Privs}
UninstallDisplayName={#AppName} (OBS Studio plugin)
UninstallDisplayIcon={app}\playing-right-now.dll
; The plugin DLL is loaded by OBS while it runs; Restart Manager closes OBS
; only after the user agrees to it in the prompt.
CloseApplications=yes
CloseApplicationsFilter=obs64.exe
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[Files]
Source: "{#StageDir}\playing-right-now\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[UninstallDelete]
; Removed on uninstall only if empty; a user's own themes stay in place.
Type: dirifempty; Name: "{app}\data\themes"
Type: dirifempty; Name: "{app}\data\locale"
Type: dirifempty; Name: "{app}\data"
Type: dirifempty; Name: "{app}"

[Code]
function InitializeSetup(): Boolean;
var
  ObsData: String;
begin
  Result := True;
  ObsData := ExpandConstant('{commonappdata}\obs-studio');
  if not DirExists(ObsData) then
  begin
    if MsgBox('OBS Studio does not seem to be installed on this machine.' + #13#10 +
              'The plugin will be installed anyway into ' + ExpandConstant('{commonappdata}') +
              '\obs-studio\plugins\playing-right-now and will work after OBS is installed.' + #13#10#13#10 +
              'Continue?', mbConfirmation, MB_YESNO) = IDNO then
      Result := False;
  end;
end;
