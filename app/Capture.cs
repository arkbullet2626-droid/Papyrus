
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Papyrus.Services;
namespace Papyrus
{
public sealed partial class MainWindow
{
    public static readonly string Kit = Environment.GetEnvironmentVariable("PAPYRUS_KIT")!;
    public static readonly string[] Names = { "Triple kill", "Last second goal", "Clutch 1v3", "Boss down", "Perfect landing", "Photo finish", "Longest shot", "Lucky escape" };
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int hh, uint f);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr h);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleDC(IntPtr h);
    [DllImport("gdi32.dll")] static extern IntPtr SelectObject(IntPtr h, IntPtr o);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr o);
    [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr o);
    [DllImport("gdi32.dll")] static extern IntPtr CreateDIBSection(IntPtr dc, ref BMI b, uint u, out IntPtr bits, IntPtr s, uint o);
    [DllImport("comctl32.dll")] static extern bool SetWindowSubclass(IntPtr h, SUB p, IntPtr id, IntPtr d);
    [DllImport("comctl32.dll")] static extern IntPtr DefSubclassProc(IntPtr h, uint m, IntPtr w, IntPtr l);
    delegate IntPtr SUB(IntPtr h, uint m, IntPtr w, IntPtr l, IntPtr id, IntPtr d);
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int l, t, r, b; }
    [StructLayout(LayoutKind.Sequential)] struct BMI { public int size, w, h; public short planes, bpp; public int comp, img, x, y, used, imp, c; }
    static SUB s_sub = (h, m, w, l, i, d) => { var r = DefSubclassProc(h, m, w, l); if (m == 0x24) { Marshal.WriteInt32(l, 32, 8000); Marshal.WriteInt32(l, 36, 8000); } return r; };
    IntPtr H => WinRT.Interop.WindowNative.GetWindowHandle(this);
    double K => GetDpiForWindow(H) / 96.0;
    static readonly string Out = Path.Combine(Kit, "out");
    static readonly string Set = Environment.GetEnvironmentVariable("PAPYRUS_SET") ?? "";
    static void Log(string s) => File.AppendAllText(Path.Combine(Out, "log.txt"), s + "\n");

    async Task Size(int w, int h) { SetWindowPos(H, IntPtr.Zero, 0, 0, (int)(w * K), (int)(h * K), 0x14); await Task.Delay(1500); }

    static readonly string[] Wanted = { "StartButton","SaveNowButton","TilesGrid","TileMode","TileHotkey","TileLength","TileQuality","TileFps","Recorder","SelectionBar","GameBox","Cards","HeaderBar","Player","ExportButton","SaveButton","DeleteButton","MasterVolume","VideoBarHost","TracksPanel","PlaySelectionButton","MixBox","Nav","AppTitleBar","AccentPanel","ThemeBox","AlwaysOnSwitch","CodecBox","EncoderBox","NotifyBox","BufferBox","MicSwitch","Status","ExportProgressPanel","DetailsButton","EditorTitle","ChangeFolderButton","LockButton","FolderText" };
    void Walk(DependencyObject o, StringBuilder sb, double k)
    {
        if (o is FrameworkElement f)
        {
            if (f.Visibility != Visibility.Visible) return;
            string n = f.Name;
            string? key = Wanted.Contains(n) ? n : f is ContentDialog ? "Dialog" : null;
            if (f is Border b && b.Parent is Grid && (b.Name == "BackgroundElement")) key = "DialogCard";
            if (f is Border cb && ReferenceEquals(cb.Style, Application.Current.Resources["CardBorderStyle"])) key = "Card";
            if (f is Grid g && g.Height == 180 && g.Children.Count > 1 && g.Children[0] is Image) key = "ClipPicture";
            if (f.Tag is not null && f is Button && f.Tag.GetType().Name == "Card") key = "ClipCard";
            if (key != null && f.ActualWidth > 0)
            {
                var r = f.TransformToVisual(null).TransformBounds(new Windows.Foundation.Rect(0, 0, f.ActualWidth, f.ActualHeight));
                sb.Append(FormattableString.Invariant($"{{\"name\":\"{key}\",\"x\":{r.X * k:0},\"y\":{r.Y * k:0},\"w\":{r.Width * k:0},\"h\":{r.Height * k:0}}},\n"));
            }
        }
        int c = VisualTreeHelper.GetChildrenCount(o);
        for (int i = 0; i < c; i++) Walk(VisualTreeHelper.GetChild(o, i), sb, k);
    }

    public async Task Shot(string name, int wait = 900)
    {
        await Task.Delay(wait);
        GetClientRect(H, out var rc); int w = rc.r, h = rc.b;
        var b = new BMI { size = 40, w = w, h = -h, planes = 1, bpp = 32 };
        IntPtr sdc = GetDC(IntPtr.Zero), dc = CreateCompatibleDC(sdc), bm = CreateDIBSection(dc, ref b, 0, out var bits, IntPtr.Zero, 0), old = SelectObject(dc, bm);
        bool ok = PrintWindow(H, dc, 3);
        var px = new byte[w * h * 4]; Marshal.Copy(bits, px, 0, px.Length);
        using (var f = File.Create(Path.Combine(Out, Set + name + ".raw"))) { f.Write(BitConverter.GetBytes(w)); f.Write(BitConverter.GetBytes(h)); f.Write(px); }
        SelectObject(dc, old); DeleteObject(bm); DeleteDC(dc);
        var sb = new StringBuilder("[");
        Walk(RootGrid, sb, K);
        foreach (var p in VisualTreeHelper.GetOpenPopupsForXamlRoot(RootGrid.XamlRoot)) if (p.Child != null) Walk(p.Child, sb, K);
        File.WriteAllText(Path.Combine(Out, Set + name + ".json"), sb.ToString().TrimEnd('\n', ',') + "]");
        Log($"{Set}{name} {w}x{h} ok={ok} k={K}");
    }

    static EngineState Off = new(true, false, 0, "The replay buffer is off. Nothing is being recorded.");
    static EngineState Wait = new(true, true, 1, "Waiting for a fullscreen game. Nothing is recorded until one is open.");
    static EngineState On = new(true, true, 2, "Press Ctrl + Shift + F9 to save the last 30 seconds.");
    static string ClipPath(int i) => Path.Combine(Engine.ClipsDir, Names[i] + ".mp4");
    static void Put(int i) { File.Copy(Path.Combine(Kit, "clip.mp4"), ClipPath(i), true); if (i == 0) using (var z = File.OpenWrite(ClipPath(0))) z.SetLength(187L << 20); File.SetLastWriteTime(ClipPath(i), new DateTime(2026, 12, 23, 20, 14, 0).AddMinutes(-37 * i * (i + 1) / 2 * (i > 3 ? 9 : 1))); }
    T Page<T>() where T : class => (ContentFrame.Content as T)!;
    async Task Close() { foreach (var p in VisualTreeHelper.GetOpenPopupsForXamlRoot(RootGrid.XamlRoot)) { if (p.Child is ContentDialog d) d.Hide(); } await Task.Delay(700); }

    async Task CaptureAsync()
    {
        try
        {
            Engine.Demo = On;
            Directory.CreateDirectory(Out); Directory.CreateDirectory(Engine.ClipsDir);
            var s = Engine.LoadSettings(); s.QualityHeight = 1440; s.Fps = 120; s.ClipSeconds = 30; Engine.SaveSettings(s);
            bool main = Set == "dark-";
            File.WriteAllLines(Path.Combine(Engine.DataDir, "clip-games.txt"), Names.Select((n, i) => n + "\t" + new[] { "Arena shooter", "Car football", "Arena shooter", "Fantasy adventure", "Parkour", "Racing", "Arena shooter", "Fantasy adventure" }[i]));
            foreach (var f in Directory.GetFiles(Engine.ClipsDir, "*.mp4")) File.Delete(f);
            for (int i = main ? 1 : 0; i < 8; i++) Put(i);
            await Task.Delay(1500);
            SetWindowSubclass(H, s_sub, (IntPtr)77, IntPtr.Zero);
            await Size(1360, 900);
            ShowClips(); await Task.Delay(2500);
            if (!main)
            {
                await Shot("clips-recording");
                if (Set == "light-") { OpenEditor(ClipPath(0)); await Task.Delay(7000); Page<Pages.EditorPage>().Fill(); await Shot("editor"); Nav.SelectedItem = Nav.SettingsItem; await Task.Delay(1500); await Shot("settings"); }
                Log("DONE"); Application.Current.Exit(); return;
            }
            Engine.Demo = Off; await Shot("01-clips-off", 1600);
            Engine.Demo = Wait; await Shot("02-clips-waiting", 1600);
            Engine.Demo = On; await Shot("03-clips-recording", 1600);
            Put(0); await Task.Delay(5000); await Shot("04-clips-new-clip-arrived");
            var c = Page<Pages.ClipsPage>();
            c.Pick(0, 2, 3); await Shot("05-clips-selected");
            c.Pick(0); await Task.Delay(300); c.OpenRename(); await Shot("06-rename", 1800); await Close();
            c.Pick(0, 2, 3); c.OpenDelete(); await Shot("07-delete", 1800); await Close(); c.Pick();
            c.Hotkey(); await Shot("09-pick-hotkey"); ShowClips(); await Task.Delay(1500);
            c = Page<Pages.ClipsPage>(); c.ScrollTo(360); await Shot("14-clips-scrolled-unlocked", 1500);
            c.ToggleLock(); await Shot("15-clips-scrolled-locked", 1500);
            Engine.Demo = Off; await Task.Delay(1800); Log("after lock: " + c.StateNow()); c.ToggleLock(); Engine.Demo = On; await Task.Delay(1800); Log("after unlock: " + c.StateNow());
            c.ScrollTo(0); await Size(1073, 710); await Shot("16-user-size", 1500);
            await Size(700, 710); await Shot("17-narrow", 1500);
            await Size(1360, 900);
            OpenEditor(ClipPath(0)); await Task.Delay(9000);
            var e = Page<Pages.EditorPage>(); e.Fill(); await Shot("20-editor");
            e.OpenExport(); await Shot("21-export", 1800); await Close();
            e.Progress(64); await Shot("22-exporting"); e.Progress(-1);
            ShowStatus("Exported Triple kill.mp4 (9.4 MB). It is on the clipboard: paste it into Discord with Ctrl+V.", false); await Shot("23-export-done"); HideStatus();
            e.OpenDelete(); await Shot("24-editor-delete", 1800); await Close();
            await Size(1360, 1560); e.Fill(); await Shot("25-editor-full", 1500);
            e.Trim(8.2, 24.6); e.Fill(); await Shot("26-editor-trimmed");
            e.TrackOff(1, 2, 45); await Shot("27-editor-track-off");
            await Size(1100, 1930);
            Nav.SelectedItem = Nav.SettingsItem; await Task.Delay(1500); await Shot("30-settings-full", 1500);
            await Size(1360, 900); await Shot("31-settings", 1500);
            Engine.SetFlag("panel_locked", false); await Size(780, 1387); Nav.SelectedItem = ClipsItem; await Task.Delay(2500); await Shot("40-clips-vertical", 1500);
            Log("DONE");
        }
        catch (Exception ex) { Log("ERROR " + ex); }
        Application.Current.Exit();
    }
}
}
namespace Papyrus.Pages
{
public sealed partial class ClipsPage
{
    public void Pick(params int[] i) { _selected.Clear(); foreach (var k in i) _selected.Add(Path.Combine(Engine.ClipsDir, MainWindow.Names[k] + ".mp4")); UpdateSelectionLook(); }
    public void OpenRename() => Rename_Click(this, new RoutedEventArgs());
    public void OpenDelete() => Delete_Click(this, new RoutedEventArgs());
    public void Drop(int i, bool open) => Recorder.Drop(i, open);
    public void Hotkey() => Recorder.Press();
    public void ScrollTo(double y) => Scroller.ChangeView(null, y, null, true);
    public void ToggleLock() => Recorder.ToggleLock();
    public string StateNow() => Recorder.StateNow();
}
public sealed partial class EditorPage
{
    Image? _still;
    public void Fill()
    {
        if (_still == null) { _still = new Image { Source = new BitmapImage(new Uri(Path.Combine(MainWindow.Kit, "t0.png"))), Stretch = Stretch.UniformToFill }; PlayerHost.Children.Add(new Border { Child = _still, CornerRadius = new CornerRadius(8), HorizontalAlignment = HorizontalAlignment.Center }); }
        var b = (Border)_still.Parent; b.Width = Player.ActualWidth; b.Height = Player.ActualHeight; b.Name = "Shown";
        _videoBar.SetPlayhead(_videoBar.Start + (_videoBar.End - _videoBar.Start) * .55); foreach (var t in _tracks) t.Bar.SetPlayhead(_videoBar.Start + (_videoBar.End - _videoBar.Start) * .55); _timer.Stop();
    }
    public void OpenExport() => Export_Click(this, new RoutedEventArgs());
    public void OpenDelete() => Delete_Click(this, new RoutedEventArgs());
    public void Progress(double p) { ExportProgressPanel.Visibility = p < 0 ? Visibility.Collapsed : Visibility.Visible; ExportProgress.Value = p; EditorTitle.Visibility = p < 0 ? Visibility.Visible : Visibility.Collapsed; ExportProgressText.Text = $"Making it smaller: {p:0}%"; }
    public void Trim(double a, double b) { _videoBar.SetRange(a, b); foreach (var t in _tracks) t.Bar.SetRange(a, b); SyncTracksToClip(); UpdateTrimLabels(); }
    public void TrackOff(int off, int vol, double v) { _tracks[off].On.IsOn = false; _tracks[vol].Volume.Value = v; }
}
}
namespace Papyrus.Controls
{
public sealed partial class RecorderPanel
{
    public void Drop(int i, bool open) => new[] { ModeBox, LengthBox, QualityBox, FpsBox }[i].IsDropDownOpen = open;
    public void ToggleLock() => LockButton_Click(this, new RoutedEventArgs());
    public string StateNow() => StateText.Text + " / locked=" + Locked;
    public void Press() => HotkeyButton_Click(this, new RoutedEventArgs());
}
}
