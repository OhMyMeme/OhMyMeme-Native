#include "..\build\generated\ProductVersion.iss"
#ifndef ChineseMessagesFile
  #define ChineseMessagesFile "compiler:Languages\ChineseSimplified.isl"
#endif

#define MyAppExeName "ohmymeme_native.exe"
#define BuildDir "..\build\windows-release"
#define PrerequisiteDir "..\build\release-prerequisites"

#ifdef SmokeBuild
#define EffectiveAppId "{{E7314B18-2C04-4CD1-A11F-147C9E6A652D}"
#define EffectiveAppName "OhMyMeme Native Smoke"
#define EffectiveGroupName "OhMyMeme Native Smoke"
#define EffectiveOutputBaseFilename "OhMyMemeNative-stage1-smoke"
#else
#define EffectiveAppId MyAppId
#define EffectiveAppName MyAppName
#define EffectiveGroupName MyAppName
#define EffectiveOutputBaseFilename "OhMyMemeNative-" + MyAppVersion + "-setup"
#endif

[Setup]
AppId={#EffectiveAppId}
AppName={#EffectiveAppName}
AppVersion={#MyAppVersion}
VersionInfoVersion={#MyAppFileVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\OhMyMemeNative
DefaultGroupName={#EffectiveGroupName}
OutputDir=..\dist
OutputBaseFilename={#EffectiveOutputBaseFilename}
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
WizardStyle=modern
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\{#MyAppExeName}
SetupIconFile=..\resources\icons\icon.ico
LicenseFile=..\LICENSE
PrivilegesRequired=lowest
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "chinesesimplified"; MessagesFile: "{#ChineseMessagesFile}"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加快捷方式："; Flags: unchecked

[Files]
Source: "{#BuildDir}\ohmymeme_native.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\ohmymeme_native.exe"; DestName: "ohmymeme_native_shutdown.exe"; Flags: dontcopy
Source: "{#BuildDir}\libcrypto-3-x64.dll"; DestName: "libcrypto-3-x64.dll"; Flags: dontcopy
Source: "{#BuildDir}\onnxruntime.dll"; DestName: "onnxruntime.dll"; Flags: dontcopy
Source: "{#BuildDir}\onnxruntime_providers_shared.dll"; DestName: "onnxruntime_providers_shared.dll"; Flags: dontcopy
Source: "{#BuildDir}\onnxruntime_providers_cuda.dll"; DestName: "onnxruntime_providers_cuda.dll"; Flags: dontcopy
Source: "{#BuildDir}\onnxruntime-genai.dll"; DestName: "onnxruntime-genai.dll"; Flags: dontcopy
Source: "{#BuildDir}\onnxruntime-genai-cuda.dll"; DestName: "onnxruntime-genai-cuda.dll"; Flags: dontcopy
Source: "{#BuildDir}\libcurl.dll"; DestName: "libcurl.dll"; Flags: dontcopy
Source: "{#BuildDir}\liblzma.dll"; DestName: "liblzma.dll"; Flags: dontcopy
Source: "{#BuildDir}\libsharpyuv.dll"; DestName: "libsharpyuv.dll"; Flags: dontcopy
Source: "{#BuildDir}\libwebp.dll"; DestName: "libwebp.dll"; Flags: dontcopy
Source: "{#BuildDir}\pugixml.dll"; DestName: "pugixml.dll"; Flags: dontcopy
Source: "{#BuildDir}\sqlite3.dll"; DestName: "sqlite3.dll"; Flags: dontcopy
Source: "{#BuildDir}\z.dll"; DestName: "z.dll"; Flags: dontcopy
Source: "{#BuildDir}\bz2.dll"; DestName: "bz2.dll"; Flags: dontcopy
Source: "{#BuildDir}\zstd.dll"; DestName: "zstd.dll"; Flags: dontcopy
Source: "{#BuildDir}\libcrypto-3-x64.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\onnxruntime.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\onnxruntime_providers_shared.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\onnxruntime_providers_cuda.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\onnxruntime-genai.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\onnxruntime-genai-cuda.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\cudart64_12.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\cublas64_12.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\cublasLt64_12.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\cufft64_11.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\cudnn*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\libcurl.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\liblzma.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\libsharpyuv.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\libwebp.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\pugixml.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\sqlite3.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\z.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\bz2.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\zstd.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\resources\adb-help.txt"; DestDir: "{app}\resources"; Flags: ignoreversion
Source: "{#BuildDir}\resources\webui\index.html"; DestDir: "{app}\resources\webui"; Flags: ignoreversion
Source: "{#BuildDir}\resources\webui\settings.html"; DestDir: "{app}\resources\webui"; Flags: ignoreversion
Source: "{#BuildDir}\resources\models\runtime_text\model_int8.onnx"; DestDir: "{app}\resources\models\runtime_text"; Flags: ignoreversion
Source: "{#BuildDir}\resources\models\runtime_text\vocab.txt"; DestDir: "{app}\resources\models\runtime_text"; Flags: ignoreversion
Source: "{#BuildDir}\resources\models\model-assets.json"; DestDir: "{app}\resources\models"; Flags: ignoreversion
Source: "{#BuildDir}\resources\models\siglip2-network-labels.json"; DestDir: "{app}\resources\models"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\WebView2-LICENSE.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\WebView2-NOTICE.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\ONNX-Runtime-LICENSE.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\ONNX-Runtime-ThirdPartyNotices.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\ONNX-Runtime-GenAI-LICENSE.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\ONNX-Runtime-GenAI-ThirdPartyNotices.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\NVIDIA-CUDA-Runtime.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\NVIDIA-cuBLAS.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\NVIDIA-cuFFT.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\NVIDIA-cuDNN.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\BGE-small-zh-v1.5.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\OpenSSL.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\SQLite.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\libwebp.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\liblzma.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\curl.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\pugixml.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\minizip-ng.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\nlohmann-json.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\zlib.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\bzip2.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#BuildDir}\resources\licenses\zstd.txt"; DestDir: "{app}\resources\licenses"; Flags: ignoreversion
Source: "{#PrerequisiteDir}\MicrosoftEdgeWebview2Setup.exe"; Flags: dontcopy
Source: "{#PrerequisiteDir}\vc_redist.x64.exe"; Flags: dontcopy

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "启动 {#EffectiveAppName}"; Flags: nowait postinstall skipifsilent

[Code]
const
  WebView2ClientKey = 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';
  AutoStartKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  ShutdownForUpdateMessage = $8000 + 100;

var
  DataDirPage: TInputDirWizardPage;
  PendingDataRoot: String;
  PendingBootstrapPath: String;

function BootstrapPath: String;
var
  OverridePath: String;
begin
  OverridePath := ExpandConstant('{param:BOOTSTRAP|}');
  if OverridePath <> '' then
    Result := OverridePath
  else
    Result := ExpandConstant('{userappdata}\OhMyMemeNative\data-root.txt');
end;

function ExistingDataRoot: Boolean;
begin
  Result := FileExists(BootstrapPath);
end;

function NormalizedPath(const Value: String): String;
begin
  Result := RemoveBackslashUnlessRoot(ExpandFileName(Value));
end;

function IsSameOrBelow(const Candidate, Parent: String): Boolean;
var
  NormalizedCandidate: String;
  NormalizedParent: String;
begin
  NormalizedCandidate := NormalizedPath(Candidate);
  NormalizedParent := NormalizedPath(Parent);
  Result := SameText(NormalizedCandidate, NormalizedParent) or
    (Pos(Lowercase(AddBackslash(NormalizedParent)),
      Lowercase(AddBackslash(NormalizedCandidate))) = 1);
end;

function IsDataRootAllowed(const Selected: String): Boolean;
begin
  Result := (Selected <> '') and
    not IsSameOrBelow(Selected, ExpandConstant('{app}')) and
    not IsSameOrBelow(Selected, ExpandConstant('{win}'));
end;

function EnsureDataRootWritable(const Selected: String): Boolean;
var
  Index: Integer;
  ProbePath: String;
begin
  Result := False;
  if not ForceDirectories(Selected) then
    Exit;
  for Index := 1 to 100 do
  begin
    ProbePath := AddBackslash(Selected) + '.ohmymeme-write-probe-' +
      IntToStr(Index) + '.tmp';
    if not FileExists(ProbePath) then
    begin
      if SaveStringToFile(ProbePath, 'probe', False) then
        Result := DeleteFile(ProbePath);
      Exit;
    end;
  end;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (DataDirPage <> nil) and (PageID = DataDirPage.ID) and
    ExistingDataRoot;
end;

procedure InitializeWizard;
begin
  DataDirPage := CreateInputDirPage(wpSelectDir,
    '选择表情包数据目录', '选择表情包存储位置',
    '表情包数据库、缓存和缩略图将保存到此目录。升级时会沿用已有目录。',
    False, 'OhMyMemeNative');
  DataDirPage.Add('');
  DataDirPage.Values[0] := ExpandConstant('{localappdata}\OhMyMemeNative');
  if ExistingDataRoot then
    PendingDataRoot := ''
  else
  begin
    PendingDataRoot := ExpandConstant('{param:DATAROOT|}');
    if PendingDataRoot <> '' then
      DataDirPage.Values[0] := PendingDataRoot;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Selected: String;
begin
  Result := True;
  if (DataDirPage <> nil) and (CurPageID = DataDirPage.ID) then
  begin
    Selected := RemoveBackslashUnlessRoot(DataDirPage.Values[0]);
    if Selected = '' then
    begin
      MsgBox('请选择表情包数据目录。', mbError, MB_OK);
      Result := False;
      Exit;
    end;
    if not IsDataRootAllowed(Selected) then
    begin
      MsgBox('表情包数据目录不能位于程序安装目录或 Windows 系统目录中。',
        mbError, MB_OK);
      Result := False;
      Exit;
    end;
    if not EnsureDataRootWritable(Selected) then
    begin
      MsgBox('无法创建或写入表情包数据目录，请选择可写目录。', mbError,
        MB_OK);
      Result := False;
      Exit;
    end;
    PendingDataRoot := Selected;
  end;
end;

function PrepareBootstrap: Boolean;
begin
  Result := True;
  if PendingDataRoot = '' then
    Exit;
  if not IsDataRootAllowed(PendingDataRoot) or
    not EnsureDataRootWritable(PendingDataRoot) then
  begin
    Result := False;
    Exit;
  end;
  PendingBootstrapPath := BootstrapPath + '.pending';
  if not ForceDirectories(ExtractFileDir(BootstrapPath)) then
  begin
    Result := False;
    Exit;
  end;
  DeleteFile(PendingBootstrapPath);
  Result := SaveStringToFile(PendingBootstrapPath,
    PendingDataRoot + #13#10, False);
end;

function RequestNativeShutdown: Boolean;
var
  ExitCode: Integer;
  Target: String;
begin
  Target := ExpandConstant('{app}\{#MyAppExeName}');
  if not FileExists(Target) then
  begin
    Result := True;
    Exit;
  end;
  ExtractTemporaryFile('ohmymeme_native_shutdown.exe');
  ExtractTemporaryFile('libcrypto-3-x64.dll');
  ExtractTemporaryFile('onnxruntime.dll');
  ExtractTemporaryFile('onnxruntime_providers_shared.dll');
  ExtractTemporaryFile('onnxruntime_providers_cuda.dll');
  ExtractTemporaryFile('onnxruntime-genai.dll');
  ExtractTemporaryFile('onnxruntime-genai-cuda.dll');
  ExtractTemporaryFile('libcurl.dll');
  ExtractTemporaryFile('liblzma.dll');
  ExtractTemporaryFile('libsharpyuv.dll');
  ExtractTemporaryFile('libwebp.dll');
  ExtractTemporaryFile('pugixml.dll');
  ExtractTemporaryFile('sqlite3.dll');
  ExtractTemporaryFile('z.dll');
  ExtractTemporaryFile('bz2.dll');
  ExtractTemporaryFile('zstd.dll');
  Result := Exec(
    ExpandConstant('{tmp}\ohmymeme_native_shutdown.exe'),
    '--shutdown-for-update "' + Target + '"', '', SW_HIDE,
    ewWaitUntilTerminated, ExitCode) and (ExitCode = 0);
end;

function WebView2Installed: Boolean;
var
  Version: String;
begin
  Result :=
    RegQueryStringValue(HKLM32, WebView2ClientKey, 'pv', Version) or
    RegQueryStringValue(HKCU32, WebView2ClientKey, 'pv', Version);
end;

function VcRuntimeInstalled: Boolean;
begin
  Result :=
    FileExists(ExpandConstant('{sys}\msvcp140.dll')) and
    FileExists(ExpandConstant('{sys}\msvcp140_atomic_wait.dll')) and
    FileExists(ExpandConstant('{sys}\vcruntime140.dll')) and
    FileExists(ExpandConstant('{sys}\vcruntime140_1.dll'));
end;

function RunPrerequisite(const FileName, Parameters: String;
  var NeedsRestart: Boolean): Boolean;
var
  ExitCode: Integer;
begin
  ExtractTemporaryFile(FileName);
  Result := Exec(ExpandConstant('{tmp}\' + FileName), Parameters, '',
    SW_HIDE, ewWaitUntilTerminated, ExitCode);
  if Result then
  begin
    if ExitCode = 3010 then
      NeedsRestart := True;
    Result := (ExitCode = 0) or (ExitCode = 1638) or (ExitCode = 3010);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not RequestNativeShutdown then
  begin
    Result := 'OhMyMeme Native 仍在运行，请关闭应用后重试。';
    Exit;
  end;
  if not VcRuntimeInstalled then
  begin
    if not RunPrerequisite('vc_redist.x64.exe',
      '/install /quiet /norestart', NeedsRestart) or
      not VcRuntimeInstalled then
    begin
      Result := 'Microsoft Visual C++ x64 Runtime 安装失败。';
      Exit;
    end;
  end;
  if not WebView2Installed then
  begin
    if not RunPrerequisite('MicrosoftEdgeWebview2Setup.exe',
      '/silent /install', NeedsRestart) or not WebView2Installed then
    begin
      Result := 'Microsoft Edge WebView2 Runtime 安装失败。';
      Exit;
    end;
  end;
  if not PrepareBootstrap then
  begin
    Result := '无法验证或暂存表情包数据目录设置。';
    Exit;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and (PendingBootstrapPath <> '') then
  begin
    if ExistingDataRoot then
    begin
      DeleteFile(PendingBootstrapPath);
      PendingBootstrapPath := '';
      Exit;
    end;
    if not RenameFile(PendingBootstrapPath, BootstrapPath) then
      RaiseException('无法激活表情包数据目录设置，安装已取消。');
    PendingBootstrapPath := '';
  end;
end;

procedure DeinitializeSetup;
begin
  if PendingBootstrapPath <> '' then
    DeleteFile(PendingBootstrapPath);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RegDeleteValue(HKCU, AutoStartKey, 'OhMyMemeNative');
end;
