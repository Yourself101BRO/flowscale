; Lossful Shrinking installer (Inno Setup 6). Per-user install: no administrator rights.
;   iscc /DAppVersion=0.2.0 /DBuildDir=..\build\Release /DOutputName=LossfulShrinking-setup installer\LossfulShrinking.iss
; The AppId is unchanged from the FlowScale builds so existing installs upgrade in place.
#ifndef AppVersion
  #define AppVersion "0.0.0-dev"
#endif
#ifndef BuildDir
  #define BuildDir "..\build\Release"
#endif
#ifndef OutputName
  #define OutputName "LossfulShrinking-setup"
#endif

[Setup]
AppId={{F27C64C0-334D-4118-84E3-4889C143C493}
AppName=Lossful Shrinking
AppVersion={#AppVersion}
AppPublisher=Lossful Shrinking contributors
AppPublisherURL=https://github.com/Yourself101BRO/flowscale
AppSupportURL=https://github.com/Yourself101BRO/flowscale/issues
DefaultDirName={autopf}\Lossful Shrinking
DefaultGroupName=Lossful Shrinking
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
SetupIconFile=..\src\app\LossfulShrinking.ico
UninstallDisplayIcon={app}\LossfulShrinking.exe
UninstallDisplayName=Lossful Shrinking
; Detect a running copy (single-instance mutex in main.cpp; old and new name) and close it.
AppMutex=LossfulShrinking.SingleInstance,FlowScale.SingleInstance
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked
Name: "autostart"; Description: "Start Lossful Shrinking when I sign in to Windows"; GroupDescription: "Startup:"; Flags: unchecked

[Files]
; Everything the build put next to the exe: shaders\, models\, licenses\, runtime DLLs, docs.
Source: "{#BuildDir}\LossfulShrinking.exe"; DestDir: "{app}"; Flags: ignoreversion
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

[InstallDelete]
; Leftovers of the FlowScale-named builds.
Type: files; Name: "{app}\FlowScale.exe"
Type: files; Name: "{autoprograms}\FlowScale.lnk"
Type: files; Name: "{autodesktop}\FlowScale.lnk"

[Icons]
Name: "{autoprograms}\Lossful Shrinking"; Filename: "{app}\LossfulShrinking.exe"
Name: "{autodesktop}\Lossful Shrinking"; Filename: "{app}\LossfulShrinking.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "FlowScale"; Flags: deletevalue
; Same value name as the in-app "Start with Windows" switch (brand::kRunValue).
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "LossfulShrinking"; \
    ValueData: """{app}\LossfulShrinking.exe"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\LossfulShrinking.exe"; Description: "Launch Lossful Shrinking"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Files the app may create inside its own folder at runtime.
Type: filesandordirs; Name: "{app}\models"

[Code]
// Settings, profiles and the log live in %LOCALAPPDATA%\LossfulShrinking (outside the
// install folder). Ask before deleting them; silent uninstalls keep them.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    DataDir := ExpandConstant('{localappdata}\LossfulShrinking');
    if DirExists(DataDir) and not UninstallSilent then
      if MsgBox('Also delete your Lossful Shrinking settings and per-game profiles?' + #13#10 + DataDir,
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        DelTree(DataDir, True, True, True);
  end;
end;
