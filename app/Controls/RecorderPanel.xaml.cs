using System.Globalization;
using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Papyrus.Services;
using Windows.System;
using Windows.UI.Core;

namespace Papyrus.Controls;

/// <summary>
/// Top of the Clips page: the Start / Stop clipping and Record buttons with what the recorder is doing, and the recording
/// choices (what to record, save hotkey, clip length, quality, frame rate). Every change is written to settings.ini
/// at once and the tray program is told to reload, so there is no Save button.
/// </summary>
public sealed partial class RecorderPanel : UserControl
{
    private readonly DispatcherTimer _poll = new() { Interval = TimeSpan.FromMilliseconds(500) };
    private RecorderSettings _settings = new();
    private bool _loading = true;
    private bool _armed;
    private DateTime _ignoreStateUntil = DateTime.MinValue;

    /// <summary>True while the hotkey box is waiting for keys (the Clips page then leaves Esc, Delete and Ctrl+A alone).</summary>
    public bool IsCapturingHotkey { get; private set; }

    public RecorderPanel()
    {
        InitializeComponent();
        _poll.Tick += (_, _) => RefreshState();
        ShowLock();
        Loaded += (_, _) =>
        {
            LoadSettings(); RefreshState(); ShowFolder();
            Engine.ClipsDirChanged -= OnClipsDirChanged;
            Engine.ClipsDirChanged += OnClipsDirChanged;
            _poll.Start();
        };
        Unloaded += (_, _) =>
        {
            if (IsLoaded) return;                          // only moved: locking puts the panel in another part of the page
            _poll.Stop();
            Engine.ClipsDirChanged -= OnClipsDirChanged;
        };
    }

    private static void SelectByTag(ComboBox box, int value)
    {
        foreach (object o in box.Items)
            if (o is ComboBoxItem item && item.Tag is string tag && tag == value.ToString(CultureInfo.InvariantCulture)) { box.SelectedItem = item; return; }
        box.SelectedIndex = 0;
    }

    private static int TagOf(ComboBox box, int fallback) =>
        box.SelectedItem is ComboBoxItem item && item.Tag is string tag && int.TryParse(tag, out int v) ? v : fallback;

    private void LoadSettings()
    {
        _loading = true;
        _settings = Engine.LoadSettings();
        ModeBox.SelectedIndex = _settings.CaptureMode == 1 ? 1 : 0;
        SelectByTag(LengthBox, _settings.ClipSeconds);
        SelectByTag(FpsBox, _settings.Fps);
        SelectByTag(QualityBox, _settings.QualityHeight);
        ShowHotkeys();
        UpdateEstimate();
        _loading = false;
    }

    private void UpdateEstimate() =>
        EstimateText.Text = Engine.Estimate(_settings) + " Changing these while clipping restarts the buffer, so what was in it is lost.";

    /// <summary>Reads the controls back into the settings, saves, and tells the recorder.</summary>
    private void Apply()
    {
        if (_loading) return;
        _settings = Engine.LoadSettings();                 // keep what the Settings page changed (microphone, always on)
        _settings.CaptureMode = ModeBox.SelectedIndex == 1 ? 1 : 0;
        _settings.ClipSeconds = TagOf(LengthBox, 30);
        _settings.Fps = TagOf(FpsBox, 120);
        _settings.QualityHeight = TagOf(QualityBox, 2160);
        Engine.SaveSettings(_settings);
        UpdateEstimate();
    }

    private void Setting_SelectionChanged(object sender, SelectionChangedEventArgs e) => Apply();

    // --- Start / stop and status -----------------------------------------------------------------------------------
    private void RefreshState()
    {
        var s = Engine.ReadState();
        if (DateTime.Now >= _ignoreStateUntil) { ShowArmed(s.Armed); ShowRecording(s.Rec, s.RecSince); }
        else if (_rec >= 2) ShowRecording(_rec, s.RecSince > 0 ? s.RecSince : _recSince);
        if (s.Running && s.RecMsgNo != _recMsgNo)
        {
            if (_recMsgNo >= 0 && s.RecMsg.Length > 0) App.Window?.ShowStatus(s.RecMsg, s.RecMsg.StartsWith("Recording problem", StringComparison.Ordinal));
            _recMsgNo = s.RecMsgNo;
        }
        StateText.Text = !s.Running ? "The recorder is not running"
                       : s.Rec == 2 ? (s.Armed ? "Recording, clipping is on" : "Recording")
                       : s.Rec == 3 ? "Saving the recording"
                       : s.Rec == 1 ? "Ready to record"
                       : !s.Armed ? "Clipping is off"
                       : s.State == 2 ? "Clipping is on"
                       : "Waiting for a fullscreen game";
        StatusText.Text = s.Status;
        if (s.Running && !s.RecKeyOk && s.Rec == 0) StatusText.Text += " Another program already uses your record hotkey.";
        SaveNowButton.IsEnabled = s.Running && s.State == 2;
        StateDot.Fill = new Microsoft.UI.Xaml.Media.SolidColorBrush(
            s.Rec >= 2 ? Windows.UI.Color.FromArgb(255, 0xE6, 0x48, 0x48)
            : s.Rec == 1 ? Windows.UI.Color.FromArgb(255, 0xF0, 0xAA, 0x1E)
            : !s.Running || !s.Armed ? Windows.UI.Color.FromArgb(255, 0x8A, 0x8D, 0x93)     // off: grey
            : s.State == 2 ? Windows.UI.Color.FromArgb(255, 0xE6, 0x48, 0x48)           // recording: red
            : Windows.UI.Color.FromArgb(255, 0xF0, 0xAA, 0x1E));                        // waiting: amber
    }

    private void ShowArmed(bool armed)
    {
        _armed = armed;
        StartText.Text = armed ? "Stop clipping" : "Start clipping";
        StartIcon.Glyph = armed ? "\uE71A" : "\uE7C8";   // stop square / record dot
        if (armed) StartButton.ClearValue(StyleProperty);
        else if (Application.Current.Resources.TryGetValue("AccentButtonStyle", out object style) && style is Style accent) StartButton.Style = accent;
    }

    private void StartButton_Click(object sender, RoutedEventArgs e)
    {
        bool on = !_armed;
        Engine.EnsureController();
        Engine.SetBuffer(on);
        ShowArmed(on);
        _ignoreStateUntil = DateTime.Now.AddSeconds(1.5);      // give the recorder a moment before the poll corrects the button
    }

    // --- Recording ------------------------------------------------------------------------------------------------
    private int _rec, _recMsgNo = -1;
    private long _recSince;

    private void ShowRecording(int rec, long since)
    {
        _rec = rec;
        _recSince = since;
        string text = "Record";
        if (rec == 1) text = "Cancel";
        else if (rec == 2)
        {
            var t = since > 0 ? DateTimeOffset.UtcNow - DateTimeOffset.FromUnixTimeMilliseconds(since) : TimeSpan.Zero;
            if (t < TimeSpan.Zero) t = TimeSpan.Zero;
            text = "Stop  " + (t.TotalHours >= 1 ? $"{(int)t.TotalHours}:{t.Minutes:00}:{t.Seconds:00}" : $"{t.Minutes}:{t.Seconds:00}");
        }
        else if (rec == 3) text = "Saving...";
        RecordText.Text = text;
        RecordDot.CornerRadius = new CornerRadius(rec is 1 or 2 ? 3 : 6);          // round = record, square = stop
        RecordButton.IsEnabled = rec != 3;
        string tip = rec switch
        {
            1 => "Recording starts when a fullscreen game opens. Click to cancel.",
            2 => "Stop and save the recording",
            3 => "The recording is being saved",
            _ => "Record everything from now until you stop. Works with clipping on or off.",
        };
        if (!string.Equals(ToolTipService.GetToolTip(RecordButton) as string, tip, StringComparison.Ordinal)) ToolTipService.SetToolTip(RecordButton, tip);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(RecordButton, rec is 1 ? "Cancel recording" : rec is 2 ? "Stop recording" : "Record");
    }

    private void RecordButton_Click(object sender, RoutedEventArgs e)
    {
        bool on = _rec == 0;
        Engine.EnsureController();
        if (!Engine.SetRecording(on)) { App.Window?.ShowStatus("The recorder is starting. Try again in a moment.", false); return; }
        ShowRecording(on ? 1 : _rec == 2 ? 3 : 0, 0);
        _ignoreStateUntil = DateTime.Now.AddSeconds(0.7);
    }

    private void SaveNow_Click(object sender, RoutedEventArgs e) => Engine.SaveClipNow();

    // --- Where clips are saved ------------------------------------------------------------------------------------
    private void ShowFolder()
    {
        FolderText.Text = "Saves to " + Engine.ClipsDir;
        ToolTipService.SetToolTip(FolderText, Engine.ClipsDir);
        DefaultFolderButton.Visibility = Engine.ClipsDirIsDefault ? Visibility.Collapsed : Visibility.Visible;
    }
    private void OnClipsDirChanged() => DispatcherQueue.TryEnqueue(ShowFolder);
    private async void ChangeFolder_Click(object sender, RoutedEventArgs e) => await ClipsFolder.ChangeAsync(XamlRoot);
    private async void DefaultFolder_Click(object sender, RoutedEventArgs e) => await ClipsFolder.UseDefaultAsync(XamlRoot);

    // --- Lock: keep the panel in place, or let it scroll away with the clips -----------------------------------------
    public bool Locked { get; private set; } = Engine.GetFlag("panel_locked", false);
    public event Action? LockChanged;

    private void LockButton_Click(object sender, RoutedEventArgs e)
    {
        Locked = !Locked;
        Engine.SetFlag("panel_locked", Locked);
        ShowLock();
        LockChanged?.Invoke();
    }

    private void ShowLock()
    {
        LockIcon.Glyph = Locked ? "\uE72E" : "\uE785";
        if (Locked && Application.Current.Resources.TryGetValue("PapyrusAccentBrush", out object b)) LockIcon.Foreground = (Microsoft.UI.Xaml.Media.Brush)b;
        else LockIcon.ClearValue(IconElement.ForegroundProperty);
        string tip = Locked ? "Locked: this panel stays here while you scroll. Click to let it scroll away with the clips."
                            : "Unlocked: this panel scrolls away with the clips. Click to keep it here.";
        ToolTipService.SetToolTip(LockButton, tip);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(LockButton, tip);
    }

    // --- Tile layout: 6 across on a wide window, 3 + 3 on a medium one, 2 + 2 + 2 on a narrow one --------------------
    private int _tileCols;
    private void TilesGrid_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        double w = e.NewSize.Width;
        SaveNowText.Visibility = w < 700 ? Visibility.Collapsed : Visibility.Visible;     // narrow window: just the icon
        int cols = w >= 795 ? 6 : w >= 400 ? 3 : 2;
        if (cols == _tileCols) return;
        _tileCols = cols;
        TilesGrid.ColumnDefinitions.Clear();
        TilesGrid.RowDefinitions.Clear();
        double[] share = { 1.5, 1.25, 1.3, 1.15, 1.15, 0.95 };             // in one row, the longer choices get more room
        for (int c = 0; c < cols; c++) TilesGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(cols == 6 ? share[c] : 1, GridUnitType.Star) });
        int rows = (6 + cols - 1) / cols;
        for (int r = 0; r < rows; r++) TilesGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        FrameworkElement[] tiles = { TileMode, TileHotkey, TileRecord, TileLength, TileQuality, TileFps };
        for (int i = 0; i < tiles.Length; i++)
        {
            Grid.SetRow(tiles[i], i / cols);
            Grid.SetColumn(tiles[i], i % cols);
        }
    }

    // --- Hotkey picker -----------------------------------------------------------------------------------------------
    private void HotkeyButton_Click(object sender, RoutedEventArgs e)
    {
        ShowHotkeys();
        IsCapturingHotkey = true;
        if (sender is Button b) b.Content = "Press the new keys...";
    }

    private void HotkeyButton_LostFocus(object sender, RoutedEventArgs e)
    {
        if (!IsCapturingHotkey) return;
        IsCapturingHotkey = false;
        ShowHotkeys();
    }

    private void ShowHotkeys()
    {
        HotkeyButton.Content = Engine.HotkeyName(_settings.HotkeyVk, _settings.HotkeyMods);
        RecordKeyButton.Content = Engine.HotkeyName(_settings.RecordVk, _settings.RecordMods);
    }

    private static bool IsDown(VirtualKey key) => InputKeyboardSource.GetKeyStateForCurrentThread(key).HasFlag(CoreVirtualKeyStates.Down);

    private void HotkeyButton_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (!IsCapturingHotkey) return;
        VirtualKey key = e.Key;
        if (key is VirtualKey.Control or VirtualKey.LeftControl or VirtualKey.RightControl or VirtualKey.Shift or VirtualKey.LeftShift or VirtualKey.RightShift
            or VirtualKey.Menu or VirtualKey.LeftMenu or VirtualKey.RightMenu or VirtualKey.LeftWindows or VirtualKey.RightWindows) return;   // wait for the real key
        e.Handled = true;
        IsCapturingHotkey = false;
        if (key != VirtualKey.Escape)
        {
            int mods = (IsDown(VirtualKey.Control) ? Engine.ModControl : 0) | (IsDown(VirtualKey.Shift) ? Engine.ModShift : 0) | (IsDown(VirtualKey.Menu) ? Engine.ModAlt : 0);
            _settings = Engine.LoadSettings();
            bool record = ReferenceEquals(sender, RecordKeyButton);
            var (otherVk, otherMods) = record ? (_settings.HotkeyVk, _settings.HotkeyMods) : (_settings.RecordVk, _settings.RecordMods);
            if ((int)key == otherVk && mods == otherMods)
                App.Window?.ShowStatus("That's already your " + (record ? "save" : "record") + " hotkey. Pick a different one.", true);
            else
            {
                if (record) { _settings.RecordVk = (int)key; _settings.RecordMods = mods; }
                else { _settings.HotkeyVk = (int)key; _settings.HotkeyMods = mods; }
                Engine.SaveSettings(_settings);
            }
        }
        ShowHotkeys();
    }
}
