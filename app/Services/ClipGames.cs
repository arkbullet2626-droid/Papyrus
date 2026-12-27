using System.Text.RegularExpressions;

namespace Papyrus.Services;

/// <summary>
/// Which game (or app) each clip came from, for the filter on the Clips page.
/// The recorder names clips "Rocket League 2026-12-15 15-11-31.mp4", so the game is normally read from the name.
/// A clip renamed inside Papyrus loses that, so Papyrus remembers its game in clip-games.txt (one "file name TAB game"
/// line per renamed clip). Clips from before 0.11 are "Older clips"; anything else is "Other".
/// </summary>
public static partial class ClipGames
{
    public const string Older = "Older clips";
    public const string Other = "Other";

    [GeneratedRegex(@"^(?<game>.+?) \d{4}-\d{2}-\d{2} \d{2}-\d{2}-\d{2}")]
    private static partial Regex Stamp();

    private static string FilePath => Path.Combine(Engine.DataDir, "clip-games.txt");
    private static Dictionary<string, string>? _remembered;

    private static Dictionary<string, string> Remembered()
    {
        if (_remembered != null) return _remembered;
        var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            if (File.Exists(FilePath))
                foreach (string line in File.ReadAllLines(FilePath))
                {
                    int tab = line.IndexOf('\t');
                    // clips deleted since are forgotten, so the file never grows forever
                    if (tab > 0 && tab < line.Length - 1 && (File.Exists(Path.Combine(Engine.ClipsDir, line[..tab] + ".mp4")) || File.Exists(Path.Combine(Engine.RecordingsDir, line[..tab] + ".mp4"))))
                        map[line[..tab]] = line[(tab + 1)..];
                }
        }
        catch { }
        return _remembered = map;
    }

    private static void Store()
    {
        try
        {
            Directory.CreateDirectory(Engine.DataDir);
            File.WriteAllLines(FilePath, Remembered().Select(kv => kv.Key + "\t" + kv.Value));
        }
        catch { }
    }

    /// <summary>The game a clip belongs to.</summary>
    public static string Of(string clipPath)
    {
        string name = Path.GetFileNameWithoutExtension(clipPath);
        if (Remembered().TryGetValue(name, out var game)) return game;
        var m = Stamp().Match(name);
        if (m.Success) return m.Groups["game"].Value.Trim();
        if (name.StartsWith("Papyrus-clip-", StringComparison.OrdinalIgnoreCase)) return Older;
        return Other;
    }

    /// <summary>After a rename or an edit: the new file keeps the old one's game.</summary>
    public static void Carry(string fromPath, string toPath)
    {
        string game = Of(fromPath);
        if (game == Other || game == Older) return;
        string name = Path.GetFileNameWithoutExtension(toPath);
        if (Stamp().Match(name) is { Success: true } m && m.Groups["game"].Value.Trim() == game) return;   // the name already says it
        Remembered()[name] = game;
        Store();
    }
}
