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
; the corner of every other page, and Papyrus's fonts. 
#if VER < EncodeVer(6,7,0)
  #error Papyrus needs Inno Setup 6.7 or newer
#endif
WizardStyle=modern dynamic includetitlebar hidebevels
WizardBackColor=#F5F5F3
WizardBackColorDynamicDark=#111214
; without these, dark mode swaps in Inno Setup's own pictures
WizardImageFileDynamicDark=art\panel-164.png,art\panel-205.png,art\panel-246.png,art\panel-328.png,art\panel-410.png
WizardSmallImageFileDynamicDark=art\small-dark-55.png,art\small-dark-69.png,art\small-dark-83.png,art\small-dark-110.png,art\small-dark-138.png
WizardImageFile=art\panel-164.png,art\panel-205.png,art\panel-246.png,art\panel-328.png,art\panel-410.png
WizardSmallImageFile=art\small-light-55.png,art\small-light-69.png,art\small-light-83.png,art\small-light-110.png,art\small-light-138.png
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
DialogFontName=Nunito
DialogFontSize=10
WelcomeFontName=Fredoka SemiBold
WelcomeFontSize=17

[Messages]
ClickNext=
WelcomeLabel1=Welcome to Papyrus
WelcomeLabel2=Instant replay for your games. While clipping is on, Papyrus keeps the last moments of your game, and one hotkey saves them as a clip.%n%nIt works with NVIDIA, AMD and Intel graphics, makes no network connections and collects nothing. Papyrus is for ages 13 and up.%n%nIf an older Papyrus is running, setup closes it for you.
FinishedHeadingLabel=Papyrus is ready
FinishedLabelNoIcons=Papyrus is installed.%n%nOpen it, then click Start clipping on the Clips page. Closing the window keeps Papyrus in the tray near the clock; right-click its icon to exit.
FinishedLabel=Papyrus is installed.%n%nOpen it, then click Start clipping on the Clips page. Closing the window keeps Papyrus in the tray near the clock; right-click its icon to exit.
ClickFinish=
WizardSelectTasks=Desktop shortcut
SelectTasksDesc=Do you want Papyrus on your desktop?
SelectTasksLabel2=Click the card to switch it on or off. Papyrus is always in the Start menu too.

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Files]
; Setup's own fonts and pictures, unpacked only while it runs. They come first in the package, so the wizard opens
; without having to unpack the whole app to reach them.
Source: "..\app\Assets\Fonts\static\*.ttf"; Flags: dontcopy
Source: "art\ui\*.png"; Flags: dontcopy
Source: "..\dist\papyrus-engine.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\app\*"; DestDir: "{app}\app"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\README.md"; DestDir: "{app}"; DestName: "README.txt"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\PRIVACY.md"; DestDir: "{app}"; DestName: "PRIVACY.txt"; Flags: ignoreversion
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
  AddFontResourceEx(Dir + 'Nunito-Regular.ttf', FR_PRIVATE, 0);
  AddFontResourceEx(Dir + 'Nunito-Bold.ttf', FR_PRIVATE, 0);
  AddFontResourceEx(Dir + 'Fredoka-SemiBold.ttf', FR_PRIVATE, 0);
end;

function InitializeSetup(): Boolean;
begin
  try
    ExtractTemporaryFile('Nunito-Regular.ttf');
    ExtractTemporaryFile('Nunito-Bold.ttf');
    ExtractTemporaryFile('Fredoka-SemiBold.ttf');
    LoadFonts(ExpandConstant('{tmp}\'));
  except
  end;
  Result := True;
end;

// ---------------------------------------------------------------------------------------------------------------
// Rounded buttons and switch cards. Windows can only draw its own square buttons, so these are pictures (drawn by
// installer/art/make_art.py) on real, focusable button controls. The wizard's own buttons are parked outside the
// window and still do the work, so Enter, Esc and the Alt shortcuts behave as always.
// ---------------------------------------------------------------------------------------------------------------
const
  Parked = -20000;

var
  UiPrefix: String;        // e.g. "dark-150-": the theme and the picture size closest to this screen's scaling
  PagesHeight: Integer;    // height of the page area above the buttons
  BackPill, NextPill, CancelPill, BrowsePill, DesktopCard, LaunchCard: TBitmapButton;

procedure SetPicture(B: TBitmapButton; const Name: String);
begin
  B.PngImage.LoadFromFile(ExpandConstant('{tmp}\') + UiPrefix + Name + '.png');
end;

function MakePicture(AParent: TWinControl; const Name, ACaption: String; Click: TNotifyEvent): TBitmapButton;
begin
  Result := TBitmapButton.Create(WizardForm);
  Result.Parent := AParent;
  Result.AutoSize := True;
  Result.Caption := ACaption;               // read out by screen readers
  Result.Cursor := crHand;
  Result.OnClick := Click;
  SetPicture(Result, Name);
end;

procedure Press(B: TNewButton);
begin
  if B.Visible and B.Enabled then B.OnClick(B);
end;
procedure BackClick(Sender: TObject);
begin
  Press(WizardForm.BackButton);
end;
procedure NextClick(Sender: TObject);
begin
  Press(WizardForm.NextButton);
end;
procedure CancelClick(Sender: TObject);
begin
  Press(WizardForm.CancelButton);
end;
procedure BrowseClick(Sender: TObject);
begin
  Press(WizardForm.DirBrowseButton);
end;

procedure ShowCard(B: TBitmapButton; const Name, ACaption: String; IsOn: Boolean);
begin
  if IsOn then
  begin
    SetPicture(B, Name + '-on');
    B.Caption := ACaption + ', on';
  end
  else
  begin
    SetPicture(B, Name + '-off');
    B.Caption := ACaption + ', off';
  end;
end;
procedure ShowDesktopCard;
begin
  ShowCard(DesktopCard, 'desktop', 'Create a desktop shortcut', WizardIsTaskSelected('desktopicon'));
end;
procedure DesktopClick(Sender: TObject);
begin
  if WizardIsTaskSelected('desktopicon') then WizardSelectTasks('!desktopicon')
  else WizardSelectTasks('desktopicon');
  ShowDesktopCard;
end;
procedure ShowLaunchCard;
begin
  ShowCard(LaunchCard, 'launch', 'Open Papyrus now', WizardForm.RunList.Checked[0]);
end;
procedure LaunchClick(Sender: TObject);
begin
  WizardForm.RunList.Checked[0] := not WizardForm.RunList.Checked[0];
  ShowLaunchCard;
end;

procedure PlaceButtons;
var
  Right, Gap: Integer;
begin
  Gap := ScaleX(6);
  Right := WizardForm.ClientWidth - ScaleX(16);
  CancelPill.Left := Right - CancelPill.Width;
  if CancelPill.Visible then Right := CancelPill.Left - Gap;     // the last page has no Cancel: Finish takes its place
  NextPill.Left := Right - NextPill.Width;
  BackPill.Left := NextPill.Left - Gap - BackPill.Width;
end;

procedure CurPageChanged(CurPageID: Integer);
var
  WasNext: Boolean;
begin
  // First and last page: the page area covers the whole window so the side panel reaches the bottom, with the
  // buttons on top of it. Every other page stops above the buttons.
  if (CurPageID = wpWelcome) or (CurPageID = wpFinished) then
  begin
    WizardForm.OuterNotebook.Height := WizardForm.ClientHeight - WizardForm.OuterNotebook.Top;
    WizardForm.WizardBitmapImage.Height := WizardForm.OuterNotebook.Height;
    WizardForm.WizardBitmapImage2.Height := WizardForm.OuterNotebook.Height;
  end
  else
    WizardForm.OuterNotebook.Height := PagesHeight;

  WasNext := WizardForm.ActiveControl = WizardForm.NextButton;
  BackPill.Visible := WizardForm.BackButton.Visible;
  NextPill.Visible := WizardForm.NextButton.Visible;
  CancelPill.Visible := WizardForm.CancelButton.Visible;
  if CurPageID = wpFinished then SetPicture(NextPill, 'finish')
  else if CurPageID = wpSelectTasks then SetPicture(NextPill, 'install')   // the next click starts installing
  else SetPicture(NextPill, 'next');
  if CurPageID = wpFinished then NextPill.Caption := 'Finish'
  else if CurPageID = wpSelectTasks then NextPill.Caption := 'Install'
  else NextPill.Caption := 'Next';
  PlaceButtons;
  BackPill.BringToFront;
  NextPill.BringToFront;
  CancelPill.BringToFront;

  if CurPageID = wpSelectTasks then
  begin
    ShowDesktopCard;
    WizardForm.ActiveControl := DesktopCard;
  end
  else if CurPageID = wpFinished then
  begin
    LaunchCard.Visible := WizardForm.RunList.Items.Count > 0;
    if LaunchCard.Visible then
    begin
      LaunchCard.Top := WizardForm.RunList.Top;
      WizardForm.RunList.Left := Parked;
      ShowLaunchCard;
    end;
    if NextPill.Visible then WizardForm.ActiveControl := NextPill;
  end
  else if WasNext and NextPill.Visible then
    WizardForm.ActiveControl := NextPill;
end;

// The picture size closest to how big this screen draws things.
function PictureSize: Integer;
var
  Sizes: array of Integer;
  I: Integer;
begin
  Sizes := [100, 115, 130, 150, 175, 200, 225, 250, 300, 350];
  Result := Sizes[0];
  for I := 1 to GetArrayLength(Sizes) - 1 do
    if Abs(Sizes[I] - ScaleX(100)) < Abs(Result - ScaleX(100)) then Result := Sizes[I];
end;

procedure Park(B: TWinControl);
begin
  B.Left := Parked;
  B.TabStop := False;
end;

procedure InitializeWizard();
var
  Extra, Top: Integer;
begin
  if IsDarkInstallMode then UiPrefix := 'dark-' else UiPrefix := 'light-';
  UiPrefix := UiPrefix + IntToStr(PictureSize) + '-';
  ExtractTemporaryFiles('{tmp}\' + UiPrefix + '*.png');

  // grow the window at the bottom only, so the pages keep their size and the buttons get the new space
  Extra := ScaleY(20);
  WizardForm.ClientHeight := WizardForm.ClientHeight + Extra;
  WizardForm.OuterNotebook.Height := WizardForm.OuterNotebook.Height - Extra;
  WizardForm.Bevel.Visible := False;
  PagesHeight := WizardForm.OuterNotebook.Height;

  // page titles in the title font
  WizardForm.PageNameLabel.Font.Name := 'Fredoka SemiBold';
  WizardForm.PageNameLabel.Font.Style := [];
  WizardForm.PageNameLabel.Font.Size := 12;

  BackPill := MakePicture(WizardForm, 'back', 'Back', @BackClick);
  NextPill := MakePicture(WizardForm, 'next', 'Next', @NextClick);
  CancelPill := MakePicture(WizardForm, 'cancel', 'Cancel', @CancelClick);
  Top := WizardForm.ClientHeight - NextPill.Height - ScaleY(14);
  BackPill.Top := Top;
  NextPill.Top := Top;
  CancelPill.Top := Top;
  Park(WizardForm.BackButton);
  Park(WizardForm.NextButton);
  Park(WizardForm.CancelButton);
  PlaceButtons;

  // folder page: Browse, lined up with a slightly shorter folder box
  BrowsePill := MakePicture(WizardForm.SelectDirPage, 'browse', 'Browse for a folder', @BrowseClick);
  BrowsePill.Left := WizardForm.DirBrowseButton.Left + WizardForm.DirBrowseButton.Width - BrowsePill.Width;
  BrowsePill.Top := WizardForm.DirEdit.Top + (WizardForm.DirEdit.Height - BrowsePill.Height) div 2;
  WizardForm.DirEdit.Width := BrowsePill.Left - ScaleX(8) - WizardForm.DirEdit.Left;
  Park(WizardForm.DirBrowseButton);

  // shortcut page and last page: a card with a switch instead of a small checkbox
  DesktopCard := MakePicture(WizardForm.SelectTasksPage, 'desktop-off', 'Create a desktop shortcut', @DesktopClick);
  DesktopCard.Left := WizardForm.TasksList.Left;
  DesktopCard.Top := WizardForm.TasksList.Top;
  Park(WizardForm.TasksList);
  LaunchCard := MakePicture(WizardForm.FinishedPage, 'launch-on', 'Open Papyrus now', @LaunchClick);
  LaunchCard.Left := WizardForm.RunList.Left;
  LaunchCard.Top := WizardForm.RunList.Top;
  LaunchCard.Visible := False;
  Park(WizardForm.RunList);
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
