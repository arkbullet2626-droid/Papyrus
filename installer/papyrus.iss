; Papyrus setup wizard (Inno Setup 6). Built by .github/workflows/release.yml:
;   iscc /DAppVersion=0.2.2 installer\papyrus.iss
#ifndef AppVersion
  #define AppVersion "dev"
#endif

[Setup]
AppId={{6F0B8E7C-52C4-4B0E-9A77-3C1D2A9E5B41}
AppName=Papyrus
AppVersion={#AppVersion}
AppVerName=Papyrus {#AppVersion}
AppPublisher=Opifex Studios
AppPublisherURL=https://github.com/arkbullet2626-droid/Papyrus
AppSupportURL=https://github.com/arkbullet2626-droid/Papyrus/issues
DefaultDirName={autopf}\Papyrus
DefaultGroupName=Papyrus
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.18362
; The look: Papyrus's graphite (or paper-white, following Windows), the logo on the first and last page and in
; the corner of every other page, and Papyrus's fonts. Older Inno Setup versions fall back to the plain modern style.
#if VER >= EncodeVer(6,7,0)
WizardStyle=modern dynamic includetitlebar hidebevels
WizardBackColor=#F5F5F3
WizardBackColorDynamicDark=#111214
; without these, dark mode swaps in Inno Setup's own pictures
WizardImageFileDynamicDark=art\panel-164.png,art\panel-205.png,art\panel-246.png,art\panel-328.png,art\panel-410.png
WizardSmallImageFileDynamicDark=art\small-dark-55.png,art\small-dark-69.png,art\small-dark-83.png,art\small-dark-110.png,art\small-dark-138.png
#else
WizardStyle=modern
#endif
#if VER >= EncodeVer(6,5,2)
WizardImageFile=art\panel-164.png,art\panel-205.png,art\panel-246.png,art\panel-328.png,art\panel-410.png
WizardSmallImageFile=art\small-light-55.png,art\small-light-69.png,art\small-light-83.png,art\small-light-110.png,art\small-light-138.png
#endif
; Fewer, cleaner pages: welcome, where to install (first install only), shortcut, installing, done.
DisableWelcomePage=no
DisableDirPage=auto
DisableReadyPage=yes
Compression=lzma2
SolidCompression=yes
OutputDir=..\dist
OutputBaseFilename=Papyrus-Setup-{#AppVersion}
UninstallDisplayName=Papyrus
UninstallDisplayIcon={app}\papyrus-engine.exe
SetupIconFile=..\assets\papyrus.ico
CloseApplications=yes
AppMutex=PapyrusControllerMutex,PapyrusAppMutex

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[LangOptions]
; Papyrus's fonts, loaded for the installer only (see InitializeSetup). Windows falls back if they can't load.
DialogFontName=Inter
DialogFontSize=9
WelcomeFontName=Outfit SemiBold
WelcomeFontSize=15

[Messages]
ClickNext=
WelcomeLabel1=Welcome to Papyrus
WelcomeLabel2=Instant replay for your games. While clipping is on, Papyrus keeps the last moments of your game, and one hotkey saves them as a clip.%n%nIt works with NVIDIA, AMD and Intel graphics, makes no network connections and collects nothing. Papyrus is for ages 13 and up.%n%nIf an older Papyrus is running, setup closes it for you.
FinishedHeadingLabel=Papyrus is ready
FinishedLabelNoIcons=Papyrus is installed.%n%nOpen it, then click Start clipping on the Clips page. Closing the window keeps Papyrus in the tray near the clock; right-click its icon to exit.
FinishedLabel=Papyrus is installed.%n%nOpen it, then click Start clipping on the Clips page. Closing the window keeps Papyrus in the tray near the clock; right-click its icon to exit.
ClickFinish=

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked

[Files]
Source: "..\dist\papyrus-engine.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\app\*"; DestDir: "{app}\app"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\README.md"; DestDir: "{app}"; DestName: "README.txt"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\PRIVACY.md"; DestDir: "{app}"; DestName: "PRIVACY.txt"; Flags: ignoreversion
; the fonts again, unpacked only while setup runs so its own pages can use them
Source: "..\app\Assets\Fonts\static\Inter-Regular.ttf"; Flags: dontcopy
Source: "..\app\Assets\Fonts\static\Inter-SemiBold.ttf"; Flags: dontcopy
Source: "..\app\Assets\Fonts\static\Outfit-SemiBold.ttf"; Flags: dontcopy
Source: "..\third_party\nv-codec-headers\LICENSE.txt"; DestDir: "{app}"; DestName: "THIRD-PARTY-LICENSES.txt"; Flags: ignoreversion

[Icons]
Name: "{group}\Papyrus"; Filename: "{app}\app\Papyrus.exe"; WorkingDir: "{app}\app"; Comment: "Your clips, the editor and the recorder settings."
Name: "{group}\Uninstall Papyrus"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Papyrus"; Filename: "{app}\app\Papyrus.exe"; WorkingDir: "{app}\app"; Tasks: desktopicon

[InstallDelete]
; Remove the previous app files so an update never leaves stale ones behind.
Type: filesandordirs; Name: "{app}\studio"
Type: filesandordirs; Name: "{app}\app"

[Registry]
; "Always on" adds this value from inside Papyrus; make sure uninstalling removes it.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "Papyrus"; Flags: dontcreatekey uninsdeletevalue

[UninstallDelete]
; Leftovers from older versions' Start menu entries
Type: files; Name: "{group}\Papyrus clips folder.lnk"
Type: files; Name: "{group}\Papyrus self-test.lnk"
Type: files; Name: "{group}\Papyrus 4K benchmark.lnk"

[Run]
Filename: "{app}\app\Papyrus.exe"; Description: "Open Papyrus now"; Flags: postinstall nowait skipifsilent

[Code]
const
  FR_PRIVATE = $10;

function AddFontResourceEx(FileName: String; Flags: Cardinal; Reserved: Cardinal): Integer;
  external 'AddFontResourceExW@gdi32.dll stdcall';

// Papyrus's fonts, visible to this setup process only (nothing is installed into Windows\Fonts).
procedure LoadFonts(const Dir: String);
begin
  AddFontResourceEx(Dir + 'Inter-Regular.ttf', FR_PRIVATE, 0);
  AddFontResourceEx(Dir + 'Inter-SemiBold.ttf', FR_PRIVATE, 0);
  AddFontResourceEx(Dir + 'Outfit-SemiBold.ttf', FR_PRIVATE, 0);
end;

function InitializeSetup(): Boolean;
begin
  try
    ExtractTemporaryFile('Inter-Regular.ttf');
    ExtractTemporaryFile('Inter-SemiBold.ttf');
    ExtractTemporaryFile('Outfit-SemiBold.ttf');
    LoadFonts(ExpandConstant('{tmp}\'));
  except
  end;
  Result := True;
end;

// Bigger, friendlier buttons: taller, wider, larger text, the main one in bold, with more room around them.
procedure StyleButton(B: TNewButton; Bold: Boolean);
begin
  B.Font.Size := 10;
  if Bold then B.Font.Style := [fsBold];
  B.Height := ScaleY(36);
  B.Width := ScaleX(118);
end;

var
  PagesHeight: Integer;   // height of the page area above the buttons

// First and last page: the page area covers the whole window so the side panel reaches the bottom, with the
// buttons on top of it. Every other page stops above the buttons.
procedure CurPageChanged(CurPageID: Integer);
begin
  if (CurPageID = wpWelcome) or (CurPageID = wpFinished) then
  begin
    WizardForm.OuterNotebook.Height := WizardForm.ClientHeight - WizardForm.OuterNotebook.Top;
    WizardForm.WizardBitmapImage.Height := WizardForm.OuterNotebook.Height;
    WizardForm.WizardBitmapImage2.Height := WizardForm.OuterNotebook.Height;
    WizardForm.BackButton.BringToFront;
    WizardForm.NextButton.BringToFront;
    WizardForm.CancelButton.BringToFront;
  end
  else
    WizardForm.OuterNotebook.Height := PagesHeight;
end;

procedure InitializeWizard();
var
  Extra, Gap, Top: Integer;
begin
  Extra := ScaleY(18);
  // grow the window at the bottom only, so the pages keep their size and the buttons get the new space
  WizardForm.ClientHeight := WizardForm.ClientHeight + Extra;
  WizardForm.OuterNotebook.Height := WizardForm.OuterNotebook.Height - Extra;
  WizardForm.Bevel.Top := WizardForm.Bevel.Top - Extra;

  StyleButton(WizardForm.BackButton, False);
  StyleButton(WizardForm.NextButton, True);
  StyleButton(WizardForm.CancelButton, False);

  Gap := ScaleX(10);
  Top := WizardForm.ClientHeight - WizardForm.NextButton.Height - ScaleY(16);
  WizardForm.CancelButton.Top := Top;
  WizardForm.NextButton.Top := Top;
  WizardForm.BackButton.Top := Top;
  WizardForm.CancelButton.Left := WizardForm.ClientWidth - ScaleX(20) - WizardForm.CancelButton.Width;
  WizardForm.NextButton.Left := WizardForm.CancelButton.Left - Gap - WizardForm.NextButton.Width;
  WizardForm.BackButton.Left := WizardForm.NextButton.Left - Gap - WizardForm.BackButton.Width;

  // the folder page's Browse button to match, lined up with the folder box
  with WizardForm.DirBrowseButton do
  begin
    Font.Size := 10;
    // make room by shortening the folder box, so the two never overlap
    WizardForm.DirEdit.Width := WizardForm.DirEdit.Width - (ScaleX(104) - Width);
    Left := Left + Width - ScaleX(104);
    Width := ScaleX(104);
    Height := ScaleY(30);
    Top := WizardForm.DirEdit.Top + (WizardForm.DirEdit.Height - Height) div 2;
  end;
  PagesHeight := WizardForm.OuterNotebook.Height;
end;

function InitializeUninstall(): Boolean;
begin
  try
    LoadFonts(ExpandConstant('{app}\app\Assets\Fonts\static\'));
  except
  end;
  Result := True;
end;

// Uninstalling asks whether to delete Papyrus's settings and logs too (never your clips in Videos\Papyrus).
// Silent uninstalls keep them, in case of a reinstall.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usPostUninstall) and (not UninstallSilent) then
    if MsgBox('Also delete Papyrus''s settings and logs?' + #13#10#13#10 +
              'Your clips in Videos\Papyrus are kept either way.', mbConfirmation, MB_YESNO) = IDYES then
    begin
      DelTree(ExpandConstant('{localappdata}\Opifex\Papyrus'), True, True, True);
      DelTree(ExpandConstant('{localappdata}\Papyrus'), True, True, True);
    end;
end;
