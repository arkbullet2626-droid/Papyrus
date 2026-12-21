using System.Globalization;
using System.Runtime.InteropServices;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace Papyrus.Services;

/// <summary>
/// Papyrus's own look: quiet graphite (or paper-white) surfaces and one accent colour, sage green by default.
/// The light/dark surfaces are fixed in App.xaml; this class picks the mode and the accent, both saved in
/// settings.ini, and applies them while the app runs. The recorder reads the same two settings for its
/// "Clip saved" pop-up.
/// </summary>
public static class Theme
{
    public sealed record Preset(string Name, string Hex);

    public static readonly Preset[] Presets =
    {
        new("Sage", "#7FB8A4"),
        new("Gold", "#F2B544"),
        new("Sky", "#6AA8E8"),
        new("Sand", "#D9B26F"),
        new("Coral", "#E48A7B"),
        new("Slate", "#A3AAB5"),
    };
    public const string DefaultAccent = "#7FB8A4";

    /// <summary>0 = match Windows, 1 = dark, 2 = light.</summary>
    public static int Mode { get; private set; }
    public static Color Accent { get; private set; } = Parse(DefaultAccent) ?? Colors.Gray;
    public static string AccentHex => $"#{Accent.R:X2}{Accent.G:X2}{Accent.B:X2}";

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileIntW(string app, string key, int def, string file);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileStringW(string app, string key, string def, System.Text.StringBuilder ret, uint size, string file);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern bool WritePrivateProfileStringW(string app, string key, string value, string file);

    private static string Ini => Path.Combine(Engine.DataDir, "settings.ini");

    public static Color? Parse(string hex)
    {
        hex = hex.Trim().TrimStart('#');
        if (hex.Length != 6 || !uint.TryParse(hex, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out uint v)) return null;
        return Color.FromArgb(255, (byte)(v >> 16), (byte)(v >> 8), (byte)v);
    }

    /// <summary>Reads the saved mode and accent and puts them in place before the window is built.</summary>
    public static void Load()
    {
        try
        {
            Mode = Math.Clamp((int)GetPrivateProfileIntW("papyrus", "theme", 0, Ini), 0, 2);
            var sb = new System.Text.StringBuilder(32);
            GetPrivateProfileStringW("papyrus", "accent", DefaultAccent, sb, 32, Ini);
            Accent = Parse(sb.ToString()) ?? Parse(DefaultAccent)!.Value;
        }
        catch { }
        SetAccentResources();
    }

    public static void SetMode(int mode)
    {
        Mode = Math.Clamp(mode, 0, 2);
        Save("theme", Mode.ToString(CultureInfo.InvariantCulture));
        Refresh();
    }

    public static void SetAccent(Color c)
    {
        Accent = Color.FromArgb(255, c.R, c.G, c.B);
        Save("accent", AccentHex);
        SetAccentResources();
        Refresh();
    }

    private static void Save(string key, string value)
    {
        try { Directory.CreateDirectory(Engine.DataDir); WritePrivateProfileStringW("papyrus", key, value, Ini); } catch { }
    }

    public static ElementTheme Requested => Mode == 1 ? ElementTheme.Dark : Mode == 2 ? ElementTheme.Light : ElementTheme.Default;

    /// <summary>Is the app showing dark right now (after "match Windows" is resolved)?</summary>
    public static bool IsDark(FrameworkElement? root) =>
        Mode == 1 || (Mode == 0 && (root?.ActualTheme ?? ElementTheme.Dark) != ElementTheme.Light);

    private static Color Mix(Color a, Color b, double t) =>
        Color.FromArgb(255, (byte)(a.R + (b.R - a.R) * t), (byte)(a.G + (b.G - a.G) * t), (byte)(a.B + (b.B - a.B) * t));

    /// <summary>The accent in the shades WinUI's controls use (buttons, switches, sliders, focus).</summary>
    private static void SetAccentResources()
    {
        var r = Application.Current.Resources;
        r["SystemAccentColor"] = Accent;
        r["SystemAccentColorLight1"] = Mix(Accent, Colors.White, 0.15);
        r["SystemAccentColorLight2"] = Mix(Accent, Colors.White, 0.30);
        r["SystemAccentColorLight3"] = Mix(Accent, Colors.White, 0.45);
        r["SystemAccentColorDark1"] = Mix(Accent, Colors.Black, 0.20);
        r["SystemAccentColorDark2"] = Mix(Accent, Colors.Black, 0.40);
        r["SystemAccentColorDark3"] = Mix(Accent, Colors.Black, 0.55);
        // Papyrus's own accent brushes: change the colour in place so everything using them follows
        SetBrush(r, "PapyrusAccentBrush", Accent);
        SetBrush(r, "PapyrusAccentSoftBrush", Color.FromArgb(0x26, Accent.R, Accent.G, Accent.B));
    }

    private static void SetBrush(ResourceDictionary r, string key, Color c)
    {
        if (r.TryGetValue(key, out object v) && v is SolidColorBrush b) b.Color = c;
        else r[key] = new SolidColorBrush(c);
    }

    /// <summary>Applies mode and accent to the open window: switching the theme away and back makes every control
    /// look its colours up again.</summary>
    public static void Refresh()
    {
        if (App.Window?.Content is not FrameworkElement root) return;
        var want = Requested;
        root.RequestedTheme = (want == ElementTheme.Dark || (want == ElementTheme.Default && root.ActualTheme == ElementTheme.Dark))
            ? ElementTheme.Light : ElementTheme.Dark;
        root.RequestedTheme = want;
        App.Window.ApplyChrome();
    }

    // Colours code draws with (selection outlines, editor strips)
    public static SolidColorBrush AccentBrush => new(Accent);
    public static Color TrackColor(FrameworkElement? root) => Mix(Accent, IsDark(root) ? Color.FromArgb(255, 0x9B, 0x9E, 0xA4) : Color.FromArgb(255, 0x6A, 0x6D, 0x72), 0.55);
    public static Color Ink(FrameworkElement? root) => IsDark(root) ? Color.FromArgb(255, 0xED, 0xED, 0xED) : Color.FromArgb(255, 0x1A, 0x1B, 0x1D);
}
