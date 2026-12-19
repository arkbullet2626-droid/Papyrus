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
        SelectByTag(BufferBox, s.BufferMode);
        SelectByTag(CodecBox, s.Codec);
        SelectByTag(EncoderBox, s.Encoder);
        ShowBuffer(s);
        ClipsLocationText.Text = Engine.ClipsDir;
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
