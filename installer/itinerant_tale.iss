; Inno Setup script for the Windows installer (tools/package_release.py
; windows --installer). The packaging script stages the files and passes
; /DStageDir=... /DAppVersion=... /DOutDir=... on the ISCC command line.
; Contains no game data: the player supplies their own disc image.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef StageDir
  #error StageDir not defined (run tools/package_release.py)
#endif
#ifndef OutDir
  #define OutDir "."
#endif

[Setup]
AppId={{6D1C5B2E-4A77-4C3B-9E0A-17E4A41E0001}
AppName=Itinerant Tale
AppVersion={#AppVersion}
AppPublisher=Itinerant Tale contributors
AppPublisherURL=https://github.com/illum1nerdi/Itinerant-Tale
DefaultDirName={localappdata}\Programs\Itinerant Tale
DefaultGroupName=Itinerant Tale
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir={#OutDir}
OutputBaseFilename=ItinerantTale-{#AppVersion}-setup
LicenseFile={#StageDir}\LICENSE.txt
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\ItinerantTale.exe
SetupIconFile=..\assets\app_icon\itinerant_tale.ico
WizardStyle=modern

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Dirs]
; The player drops their disc image here. Saves and settings are written to
; the install folder, which is why it defaults to a per-user location.
Name: "{app}\DISC"
Name: "{app}\memcards"

[Icons]
Name: "{group}\Itinerant Tale"; Filename: "{app}\ItinerantTale.exe"; Parameters: "--config configs/vagrant_story.toml"; WorkingDir: "{app}"
Name: "{group}\Disc image folder"; Filename: "{app}\DISC"
Name: "{group}\Read me"; Filename: "{app}\README.txt"
Name: "{autodesktop}\Itinerant Tale"; Filename: "{app}\ItinerantTale.exe"; Parameters: "--config configs/vagrant_story.toml"; WorkingDir: "{app}"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Run]
Filename: "{app}\ItinerantTale.exe"; Parameters: "--config configs/vagrant_story.toml"; WorkingDir: "{app}"; Description: "Start Itinerant Tale"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Built on the player's machine from their disc.
Type: filesandordirs; Name: "{app}\game_assets"
