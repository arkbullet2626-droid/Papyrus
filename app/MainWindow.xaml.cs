using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Papyrus.Pages;
using Papyrus.Services;
using Windows.Graphics;

namespace Papyrus;

/// <summary>The shell: title bar, navigation on the left, one page on the right.</summary>
public sealed partial class MainWindow : Window
{

    private const string DiscordInviteUrl = "https://discord.gg/u6D34HzhQx";

    // "Join our Discord" in the side menu opens the invite in the default browser.
    private void Nav_ItemInvoked(NavigationView sender, NavigationViewItemInvokedEventArgs args)
    {
        if ((args.InvokedItemContainer as FrameworkElement)?.Tag as string != "discord") return;
        try
        {
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(DiscordInviteUrl) { UseShellExecute = true });
        }
        catch { /* no default browser; nothing else to do */ }
    }
    private readonly DispatcherTimer _stateTimer = new() { Interval = TimeSpan.FromMilliseconds(700) };

    public MainWindow()
    {
        InitializeComponent();

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);
        RootGrid.RequestedTheme = Theme.Requested;
        try { AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "papyrus.ico")); } catch { }
        RootGrid.ActualThemeChanged += (_, _) => ApplyChrome();   // Windows switched light/dark while "match Windows" is on
        ApplyChrome();
        try
        {
            AppWindow.Resize(new SizeInt32(1360, 900));
            var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
            var size = AppWindow.Size;
            AppWindow.Move(new PointInt32(area.X + (area.Width - size.Width) / 2, area.Y + (area.Height - size.Height) / 2));
        }
        catch { /* cosmetic only */ }

        // The dot in the title bar mirrors the tray icon: red recording, amber waiting, grey off.
        _stateTimer.Tick += (_, _) => UpdateStateDot();
        _stateTimer.Start();
        Closed += (_, _) => _stateTimer.Stop();
        UpdateStateDot();

        Nav.SelectedItem = ClipsItem;
        _ = CaptureAsync();
    }

    /// <summary>The minimise / maximise / close buttons follow the app's light or dark look.</summary>
    public void ApplyChrome()
    {
        try
        {
            var tb = AppWindow.TitleBar;
            bool dark = Theme.IsDark(RootGrid);
            var fg = dark ? Windows.UI.Color.FromArgb(255, 0xED, 0xED, 0xED) : Windows.UI.Color.FromArgb(255, 0x1A, 0x1B, 0x1D);
            tb.ButtonBackgroundColor = Colors.Transparent;
            tb.ButtonInactiveBackgroundColor = Colors.Transparent;
            tb.ButtonForegroundColor = fg;
            tb.ButtonInactiveForegroundColor = Windows.UI.Color.FromArgb(255, 0x9B, 0x9E, 0xA4);
            tb.ButtonHoverBackgroundColor = dark ? Windows.UI.Color.FromArgb(255, 0x1F, 0x20, 0x24) : Windows.UI.Color.FromArgb(255, 0xE2, 0xE2, 0xDF);
            tb.ButtonHoverForegroundColor = fg;
            tb.ButtonPressedBackgroundColor = dark ? Windows.UI.Color.FromArgb(255, 0x26, 0x28, 0x2C) : Windows.UI.Color.FromArgb(255, 0xD6, 0xD6, 0xD2);
            tb.ButtonPressedForegroundColor = fg;
        }
        catch { /* cosmetic only */ }
    }

    private void UpdateStateDot()
    {
        var s = Engine.ReadState();
        var color = s.State == 2 ? Colors.Red : s.State == 1 ? Colors.Orange : Colors.Gray;
        StateDot.Fill = new SolidColorBrush(color);
    }

    public void ShowStatus(string message, bool error)
    {
        Status.Severity = error ? InfoBarSeverity.Error : InfoBarSeverity.Success;
        Status.Message = message;
        Status.IsOpen = true;
    }

    public void HideStatus() => Status.IsOpen = false;

    private void Nav_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        HideStatus();
        if (args.IsSettingsSelected) ContentFrame.Navigate(typeof(SettingsPage));
        else if (args.SelectedItem is NavigationViewItem item && (item.Tag as string) == "clips") ContentFrame.Navigate(typeof(ClipsPage));
    }

    /// <summary>Opens the editor for one clip (reached by clicking a clip on the Clips page).</summary>
    public void OpenEditor(string clipPath) { HideStatus(); ContentFrame.Navigate(typeof(EditorPage), clipPath); }

    /// <summary>Back to the clip list, optionally scrolling to a clip.</summary>
    public void ShowClips(string? select = null) { HideStatus(); ContentFrame.Navigate(typeof(ClipsPage), select); }
}
