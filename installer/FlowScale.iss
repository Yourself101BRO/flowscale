; FlowScale installer (Inno Setup 6). Per-user install: no administrator rights.
;   iscc /DAppVersion=0.2.0 /DBuildDir=..\build\Release /DOutputName=FlowScale-setup installer\FlowScale.iss
#ifndef AppVersion
  #define AppVersion "0.0.0-dev"
#endif
#ifndef BuildDir
  #define BuildDir "..\build\Release"
#endif
#ifndef OutputName
  #define OutputName "FlowScale-setup"
#endif

[Setup]
AppId={{F27C64C0-334D-4118-84E3-4889C143C493}
AppName=FlowScale
AppVersion={#AppVersion}
AppPublisher=FlowScale contributors
AppPublisherURL=https://github.com/Yourself101BRO/flowscale
AppSupportURL=https://github.com/Yourself101BRO/flowscale/issues
DefaultDirName={autopf}\FlowScale
DefaultGroupName=FlowScale
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename={#OutputName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\FlowScale.exe
UninstallDisplayName=FlowScale
; Detect a running FlowScale (single-instance mutex in main.cpp) and close it.
AppMutex=FlowScale.SingleInstance
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked
Name: "autostart"; Description: "Start FlowScale when I sign in to Windows"; GroupDescription: "Startup:"; Flags: unchecked

[Files]
; Everything the build put next to the exe: shaders\, models\, licenses\, runtime DLLs, docs.
Source: "{#BuildDir}\FlowScale.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\*.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#BuildDir}\fs_bench.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#BuildDir}\fs_quality.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#BuildDir}\shaders\*"; DestDir: "{app}\shaders"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BuildDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs skipifsourcedoesntexist
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
Name: "{app}\models"

[Icons]
Name: "{autoprograms}\FlowScale"; Filename: "{app}\FlowScale.exe"
Name: "{autodesktop}\FlowScale"; Filename: "{app}\FlowScale.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "FlowScale"; \
    ValueData: """{app}\FlowScale.exe"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\FlowScale.exe"; Description: "Launch FlowScale"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Files FlowScale may create inside its own folder at runtime.
Type: filesandordirs; Name: "{app}\models"

[Code]
// Settings, profiles and the log live in %LOCALAPPDATA%\FlowScale (outside the
// install folder). Ask before deleting them; silent uninstalls keep them.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    DataDir := ExpandConstant('{localappdata}\FlowScale');
    if DirExists(DataDir) and not UninstallSilent then
      if MsgBox('Also delete your FlowScale settings and per-game profiles?' + #13#10 + DataDir,
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        DelTree(DataDir, True, True, True);
  end;
end;
