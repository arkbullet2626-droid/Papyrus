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
