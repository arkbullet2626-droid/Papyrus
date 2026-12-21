using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Papyrus.Services;

namespace Papyrus.Pages;

/// <summary>
/// The settings that are set once: always on, what happens when a clip is saved, the microphone, the clips folder.
/// The everyday recording choices live on the Clips page (Controls/RecorderPanel).
/// </summary>
public sealed partial class SettingsPage : Page
{
    private bool _loading = true;

    public SettingsPage()
    {
        InitializeComponent();
        Loaded += (_, _) => LoadSettings();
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
        var s = Engine.LoadSettings();
        MicSwitch.IsOn = s.Microphone;
        AlwaysOnSwitch.IsOn = s.AlwaysOn;
        SelectByTag(NotifyBox, Engine.GetSaveNotify());
        SelectByTag(ThemeBox, Theme.Mode);
        BuildAccentSwatches();
        SelectByTag(BufferBox, s.BufferMode);
        SelectByTag(CodecBox, s.Codec);
        SelectByTag(EncoderBox, s.Encoder);
        ShowBuffer(s);
        ShowClipsDir();
        Engine.ClipsDirChanged -= ShowClipsDir;            // once, however often the page is loaded
        Engine.ClipsDirChanged += ShowClipsDir;
        var v = Assembly.GetExecutingAssembly().GetName().Version;
        VersionText.Text = v == null ? "Papyrus" : $"Papyrus {v.Major}.{v.Minor}.{v.Build}  ·  Opifex Studios";
        _loading = false;
    }

    private void Setting_Toggled(object sender, RoutedEventArgs e)
    {
        if (_loading) return;
        var s = Engine.LoadSettings();                      // keep what the Clips page set
        s.Microphone = MicSwitch.IsOn;
        s.AlwaysOn = AlwaysOnSwitch.IsOn;
        Engine.SaveSettings(s);
    }

    // --- Replay buffer storage ------------------------------------------------------------------------------------
    private void ShowBuffer(RecorderSettings s)
    {
        BufferEstimate.Text = Engine.Estimate(s);
        BufferDirText.Text = Engine.BufferFolder(s) + (string.IsNullOrWhiteSpace(s.BufferDir) ? "  (default)" : "");
        DefaultDirButton.IsEnabled = !string.IsNullOrWhiteSpace(s.BufferDir);
    }

    /// <summary>Opens the AV1 Video Extension in the Microsoft Store app, or on the Store website if that does not open.</summary>
    private void GetAv1_Click(object sender, RoutedEventArgs e)
    {
        foreach (string target in new[] { "ms-windows-store://pdp/?ProductId=9MVZQVXJBQ9V", "https://apps.microsoft.com/detail/9MVZQVXJBQ9V" })
        {
            try { Process.Start(new ProcessStartInfo(target) { UseShellExecute = true }); return; }
            catch { }
        }
        App.Window?.ShowStatus("Could not open the Microsoft Store. Search the Store for \"AV1 Video Extension\".", true);
    }

    // --- Appearance ---------------------------------------------------------------------------------------------
    private void ThemeBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loading) return;
        Theme.SetMode(TagOf(ThemeBox, 0));
    }

    /// <summary>One round swatch per preset, plus "Custom" with a colour picker. The chosen one has a ring.</summary>
    private void BuildAccentSwatches()
    {
        AccentPanel.Children.Clear();
        string current = Theme.AccentHex;
        bool matched = false;
        foreach (var p in Theme.Presets)
        {
            bool on = string.Equals(p.Hex, current, StringComparison.OrdinalIgnoreCase);
            matched |= on;
            AccentPanel.Children.Add(Swatch(Theme.Parse(p.Hex)!.Value, p.Name, on, () => { Theme.SetAccent(Theme.Parse(p.Hex)!.Value); BuildAccentSwatches(); }));
        }
        var picker = new ColorPicker
        {
            Color = Theme.Accent, IsAlphaEnabled = false, IsColorPreviewVisible = true,
            IsMoreButtonVisible = false, IsColorSliderVisible = true, IsHexInputVisible = true,
        };
        var apply = new Button { Content = "Use this colour", HorizontalAlignment = HorizontalAlignment.Right, Style = (Style)Application.Current.Resources["AccentButtonStyle"] };
        var panel = new StackPanel { Spacing = 8 };
        panel.Children.Add(picker);
        panel.Children.Add(apply);
        var flyout = new Flyout { Content = panel };
        apply.Click += (_, _) => { flyout.Hide(); Theme.SetAccent(picker.Color); BuildAccentSwatches(); };
        var custom = new Button
        {
            Content = matched ? "Custom..." : "Custom (in use)...", Flyout = flyout, VerticalAlignment = VerticalAlignment.Center,
        };
        AccentPanel.Children.Add(custom);
    }

    private static Button Swatch(Windows.UI.Color c, string name, bool on, Action pick)
    {
        var dot = new Microsoft.UI.Xaml.Shapes.Ellipse { Width = 22, Height = 22, Fill = new Microsoft.UI.Xaml.Media.SolidColorBrush(c) };
        var b = new Button
        {
            Content = dot, Padding = new Thickness(4), CornerRadius = new CornerRadius(17), MinWidth = 0, MinHeight = 0,
            BorderThickness = new Thickness(2),
            BorderBrush = on ? new Microsoft.UI.Xaml.Media.SolidColorBrush(c) : new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.Transparent),
            Background = new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.Transparent),
        };
        ToolTipService.SetToolTip(b, name);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(b, name + " accent colour");
        b.Click += (_, _) => pick();
        return b;
    }

    private void Privacy_Click(object sender, RoutedEventArgs e)
    {
        try { Process.Start(new ProcessStartInfo("https://github.com/arkbullet2626-droid/Papyrus/blob/main/PRIVACY.md") { UseShellExecute = true }); }
        catch { }
    }

    private void EncoderBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loading) return;
        var s = Engine.LoadSettings();
        s.Encoder = TagOf(EncoderBox, 0);
        Engine.SaveSettings(s);
    }

    private void CodecBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loading) return;
        var s = Engine.LoadSettings();
        s.Codec = TagOf(CodecBox, 0);
        Engine.SaveSettings(s);
        ShowBuffer(s);
    }

    private void BufferBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loading) return;
        var s = Engine.LoadSettings();
        s.BufferMode = TagOf(BufferBox, 0);
        Engine.SaveSettings(s);
        ShowBuffer(s);
    }

    private async void ChangeBufferDir_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new Windows.Storage.Pickers.FolderPicker();
            picker.FileTypeFilter.Add("*");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(App.Window!));
            var folder = await picker.PickSingleFolderAsync();
            if (folder == null) return;
            var s = Engine.LoadSettings();
            s.BufferDir = folder.Path;
            Engine.SaveSettings(s);
            ShowBuffer(s);
        }
        catch (Exception ex) { App.Window?.ShowStatus("Could not pick a folder: " + ex.Message, true); }
    }

    private void DefaultBufferDir_Click(object sender, RoutedEventArgs e)
    {
        var s = Engine.LoadSettings();
        s.BufferDir = "";
        Engine.SaveSettings(s);
        ShowBuffer(s);
    }

    private void NotifyBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_loading) Engine.SetSaveNotify(TagOf(NotifyBox, 3));
    }

    protected override void OnNavigatedFrom(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedFrom(e);
        Engine.ClipsDirChanged -= ShowClipsDir;
    }

    private void ShowClipsDir()
    {
        ClipsLocationText.Text = Engine.ClipsDir + (Engine.ClipsDirIsDefault ? "  (default)" : "");
        DefaultClipsDirButton.Visibility = Engine.ClipsDirIsDefault ? Visibility.Collapsed : Visibility.Visible;
    }
    private async void ChangeClipsDir_Click(object sender, RoutedEventArgs e) => await ClipsFolder.ChangeAsync(XamlRoot);
    private async void DefaultClipsDir_Click(object sender, RoutedEventArgs e) => await ClipsFolder.UseDefaultAsync(XamlRoot);

    private void OpenFolder_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Directory.CreateDirectory(Engine.ClipsDir);
            Process.Start(new ProcessStartInfo(Engine.ClipsDir) { UseShellExecute = true });
        }
        catch (Exception ex) { App.Window?.ShowStatus(ex.Message, true); }
    }
}
