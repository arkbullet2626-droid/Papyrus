using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;


namespace Papyrus.Services;

/// <summary>
/// Papyrus's bundled fonts: Inter for everything, Outfit for titles (Assets\Fonts, SIL Open Font License).
/// How Windows wants a bundled font named differs between packaged and unpackaged apps and between WinUI builds,
/// so this tries the usual ways and keeps the first one that really draws in the font (its text measures
/// differently from the fallback font). If none does, the app simply stays in Segoe UI.
/// </summary>
public static class Fonts
{
    public static string Body { get; private set; } = "Segoe UI";
    public static string Title { get; private set; } = "Segoe UI";

    public static void Load()
    {
        var log = new System.Text.StringBuilder();
        try
        {
            string dir = Path.Combine(AppContext.BaseDirectory, "Assets", "Fonts");
            string fwd = dir.Replace('\\', '/');
            log.AppendLine($"fonts folder: {dir} (Inter.ttf {(File.Exists(Path.Combine(dir, "Inter.ttf")) ? "found" : "MISSING")})");

            string? body = Pick(log, FontWeights.Normal,
                "ms-appx:///Assets/Fonts/Inter.ttf#Inter",
                "/Assets/Fonts/Inter.ttf#Inter",
                "file:///" + fwd + "/Inter.ttf#Inter",
                fwd + "/Inter.ttf#Inter",
                "ms-appx:///Assets/Fonts/static/Inter-Regular.ttf#Inter",
                "file:///" + fwd + "/static/Inter-Regular.ttf#Inter");
            string? title = Pick(log, FontWeights.SemiBold,
                "ms-appx:///Assets/Fonts/Outfit.ttf#Outfit",
                "/Assets/Fonts/Outfit.ttf#Outfit",
                "file:///" + fwd + "/Outfit.ttf#Outfit",
                fwd + "/Outfit.ttf#Outfit",
                "ms-appx:///Assets/Fonts/static/Outfit-SemiBold.ttf#Outfit SemiBold",
                "file:///" + fwd + "/static/Outfit-SemiBold.ttf#Outfit SemiBold");

            var r = Application.Current.Resources;
            if (body != null) { Body = body; r["ContentControlThemeFontFamily"] = new FontFamily(body); }
            if (title != null) { Title = title; r["PapyrusTitleFontFamily"] = new FontFamily(title); }
            log.AppendLine($"body: {Body}");
            log.AppendLine($"title: {Title}");
        }
        catch (Exception e) { log.AppendLine("error: " + e.Message); }

        try
        {
            string logs = Path.Combine(Engine.DataDir, "logs");
            Directory.CreateDirectory(logs);
            File.WriteAllText(Path.Combine(logs, "app-fonts.txt"), log.ToString());
        }
        catch { }
    }

    private static double Width(string family, Windows.UI.Text.FontWeight weight)
    {
        var t = new TextBlock { Text = "Papyrus clips 0123 WMQ gyk ftl", FontSize = 40, FontWeight = weight, FontFamily = new FontFamily(family) };
        t.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
        return t.DesiredSize.Width;
    }

    private static string? Pick(System.Text.StringBuilder log, Windows.UI.Text.FontWeight weight, params string[] candidates)
    {
        double fallback = Width("Papyrus No Such Font", weight);
        double segoe = Width("Segoe UI", weight);
        log.AppendLine($"  fallback width {fallback:F1}, Segoe UI {segoe:F1}");
        foreach (string c in candidates)
        {
            double w;
            try { w = Width(c, weight); } catch { continue; }
            bool works = w > 0 && Math.Abs(w - fallback) > 0.5 && Math.Abs(w - segoe) > 0.5;
            log.AppendLine($"  {c}: {w:F1} {(works ? "WORKS" : "")}");
            if (works) return c;
        }
        return null;
    }
}
