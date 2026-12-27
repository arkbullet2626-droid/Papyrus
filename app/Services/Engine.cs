using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Papyrus.Services;

/// <summary>What the tray program reports about the replay buffer.</summary>
/// <remarks>Rec: 0 no recording, 1 waiting to start, 2 recording, 3 being saved. RecSince: when it started (Unix ms).
/// RecMsg: how the last one ended; RecMsgNo goes up by one each time.</remarks>
public sealed record EngineState(bool Running, bool Armed, int State, string Status, int Rec = 0, long RecSince = 0, bool RecKeyOk = true, int RecMsgNo = 0, string RecMsg = "");

/// <summary>The recorder settings, exactly as stored in settings.ini (shared with the tray program).</summary>
public sealed class RecorderSettings
{
    public bool AlwaysOn;
    public int HotkeyVk = 0x78;          // F9
    public int HotkeyMods = 2 | 4;       // Ctrl + Shift
    public int RecordVk = 0x79;          // F10: start / stop recording
    public int RecordMods = 2 | 4;
    public int ClipSeconds = 30;
    public int Fps = 120;
    public int QualityHeight = 2160;
    public int CaptureMode;              // 0 = fullscreen games only (just the game window), 1 = whole screen
    public bool Microphone;
    public int Codec;                    // video format: 0 HEVC, 1 AV1
    public int Encoder;                  // 0 automatic, 1 NVIDIA NVENC, 2 Windows hardware encoder (AMD, Intel, NVIDIA)
    public int BufferMode;               // where the replay buffer lives: 0 automatic, 1 memory, 2 SSD
    public string BufferDir = "";        // SSD buffer folder ("" = %LOCALAPPDATA%\Opifex\Papyrus\buffer)
}

/// <summary>
/// Everything this app needs from papyrus-engine.exe: where things live, running edit jobs, reading and
/// changing the recorder's settings, and talking to the tray program that owns the recorder.
/// </summary>
public static class Engine
{
    public const int ModAlt = 1, ModControl = 2, ModShift = 4;
    private const uint WM_APP = 0x8000;
    private const uint MsgReload = WM_APP + 10, MsgArm = WM_APP + 11, MsgSave = WM_APP + 12, MsgRecord = WM_APP + 13;

    /// <summary>Where clips go unless the user picks another folder: Videos\Papyrus.</summary>
    public static string DefaultClipsDir { get; } = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "Papyrus");

    private static string? s_clipsDir;
    /// <summary>The clips folder: the one picked on the Clips page or in Settings (settings.ini clips_dir), else the default.</summary>
    public static string ClipsDir
    {
        get
        {
            if (s_clipsDir == null)
            {
                string d = "";
                try { d = ReadString("clips_dir", IniPath); } catch { }
                s_clipsDir = string.IsNullOrWhiteSpace(d) ? DefaultClipsDir : d;
            }
            return s_clipsDir;
        }
    }
    /// <summary>Full recordings go in their own folder inside the clips folder.</summary>
    public static string RecordingsDir => Path.Combine(ClipsDir, "Recordings");
    public static bool IsRecording(string path) =>
        string.Equals(Path.GetFileName(Path.GetDirectoryName(path)), "Recordings", StringComparison.OrdinalIgnoreCase);

    public static bool ClipsDirIsDefault => string.Equals(Path.GetFullPath(ClipsDir).TrimEnd('\\'), Path.GetFullPath(DefaultClipsDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);

    /// <summary>Raised on the UI thread after the clips folder changes, so pages can follow it.</summary>
    public static event Action? ClipsDirChanged;

    /// <summary>
    /// Switches the clips folder (null = back to the default). Checks Papyrus can write there first.
    /// Returns a problem to show, or null when it worked. The recorder picks it up at its next save.
    /// </summary>
    public static string? SetClipsDir(string? dir)
    {
        string target = string.IsNullOrWhiteSpace(dir) ? DefaultClipsDir : Path.GetFullPath(dir);
        try
        {
            Directory.CreateDirectory(target);
            string probe = Path.Combine(target, ".papyrus-write-test");
            File.WriteAllText(probe, "");
            File.Delete(probe);
        }
        catch (Exception e) { return "Papyrus can't save clips in that folder: " + e.Message; }
        try
        {
            Directory.CreateDirectory(DataDir);
            bool isDefault = string.Equals(target.TrimEnd('\\'), DefaultClipsDir.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);
            WritePrivateProfileStringW("papyrus", "clips_dir", isDefault ? "" : target, IniPath);
        }
        catch (Exception e) { return "Could not save the setting: " + e.Message; }
        s_clipsDir = null;
        ReloadSettings();
        ClipsDirChanged?.Invoke();
        return null;
    }

    /// <summary>Every clip and finished recording in a clips folder.</summary>
    public static List<string> ClipFiles(string dir)
    {
        var all = new List<string>();
        foreach (var d in new[] { dir, Path.Combine(dir, "Recordings") })
            try { if (Directory.Exists(d)) all.AddRange(Directory.GetFiles(d, "*.mp4")); } catch { }
        return all;
    }

    /// <summary>Moves the clips (*.mp4) and recordings from one folder to another, skipping any whose name is already taken there.</summary>
    public static (int Moved, int Skipped) MoveClips(string from, string to)
    {
        int moved = 0, skipped = 0;
        foreach (var f in ClipFiles(from))
        {
            string dest = Path.Combine(to, Path.GetRelativePath(from, f));
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                if (File.Exists(dest)) { skipped++; continue; }
                File.Move(f, dest);                         // across drives this copies, then deletes the original
                moved++;
            }
            catch { skipped++; }
        }
        return (moved, skipped);
    }
    /// <summary>Settings, logs and the SSD buffer: %LOCALAPPDATA%\Opifex\Papyrus (before 0.17: %LOCALAPPDATA%\Papyrus).</summary>
    public static string DataDir { get; } = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Opifex", "Papyrus");

    /// <summary>Moves the folder of versions before 0.17 to the Opifex folder, once. The recorder does the same; whichever starts first does it.</summary>
    public static void MigrateDataDir()
    {
        try
        {
            string old = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Papyrus");
            if (Directory.Exists(DataDir) || !Directory.Exists(old)) return;
            Directory.CreateDirectory(Path.GetDirectoryName(DataDir)!);
            try { Directory.Move(old, DataDir); }
            catch
            {
                Directory.CreateDirectory(DataDir);           // something has a file open: bring the settings at least
                foreach (var f in new[] { "settings.ini", "clip-games.txt" })
                    if (File.Exists(Path.Combine(old, f))) File.Copy(Path.Combine(old, f), Path.Combine(DataDir, f), false);
            }
        }
        catch { }
    }
    private static string IniPath => Path.Combine(DataDir, "settings.ini");

    public static string EnginePath
    {
        get
        {
            string here = AppContext.BaseDirectory;
            string parent = Path.GetFullPath(Path.Combine(here, "..", "papyrus-engine.exe"));
            return File.Exists(parent) ? parent : Path.Combine(here, "papyrus-engine.exe");
        }
    }

    // --- Edit jobs -------------------------------------------------------------------------------------------
    public static async Task<int> RunAsync(IEnumerable<string> args)
    {
        var psi = new ProcessStartInfo(EnginePath) { UseShellExecute = false, CreateNoWindow = true };
        foreach (string a in args) psi.ArgumentList.Add(a);
        using var p = Process.Start(psi);
        if (p == null) return -1;
        await p.WaitForExitAsync();
        return p.ExitCode;
    }

    public static string LastError()
    {
        try
        {
            string f = Path.Combine(DataDir, "last-edit-error.txt");
            return File.Exists(f) ? File.ReadAllText(f) : "unknown error";
        }
        catch { return "unknown error"; }
    }

    /// <summary>Loudness outline of every sound track, for the editor's waveforms. Empty if it cannot be made.</summary>
    public static async Task<Dictionary<int, byte[]>> PeaksAsync(string clipPath)
    {
        var result = new Dictionary<int, byte[]>();
        try
        {
            Directory.CreateDirectory(DataDir);
            string f = Path.Combine(DataDir, "studio-peaks.txt");
            try { File.Delete(f); } catch { }
            if (await RunAsync(new[] { "--peaks", clipPath, "--out", f }) != 0 || !File.Exists(f)) return result;
            foreach (string line in File.ReadAllLines(f))
            {
                if (!line.StartsWith("track=", StringComparison.Ordinal)) continue;
                int bar = line.IndexOf('|');
                if (bar < 0 || !int.TryParse(line[6..bar], out int track)) continue;
                string hex = line[(bar + 1)..];
                var data = new byte[hex.Length / 2];
                for (int i = 0; i < data.Length; i++) data[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
                result[track] = data;
            }
        }
        catch { /* the editor works without waveforms */ }
        return result;
    }

    // --- The tray program ------------------------------------------------------------------------------------
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr FindWindowW(string? cls, string? title);
    [DllImport("user32.dll")] private static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern bool ShowWindow(IntPtr hwnd, int cmd);
    [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr hwnd);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileIntW(string app, string key, int def, string file);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern bool WritePrivateProfileStringW(string app, string key, string value, string file);
    [DllImport("user32.dll")] private static extern int GetSystemMetrics(int index);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern uint GetPrivateProfileStringW(string app, string key, string def, System.Text.StringBuilder ret, uint size, string file);

    private static string ReadString(string key, string file)
    {
        var sb = new System.Text.StringBuilder(1024);
        GetPrivateProfileStringW("papyrus", key, "", sb, (uint)sb.Capacity, file);
        return sb.ToString().Trim();
    }

    /// <summary>The folder the SSD buffer file goes in.</summary>
    public static string BufferFolder(RecorderSettings s) => string.IsNullOrWhiteSpace(s.BufferDir) ? Path.Combine(DataDir, "buffer") : s.BufferDir;

    /// <summary>Same rule as the recorder: SSD when chosen, or automatically at 4K or for clips over a minute.</summary>
    public static bool BufferOnDisk(RecorderSettings s, int encodeHeight) => s.BufferMode == 2 || (s.BufferMode == 0 && (encodeHeight >= 2160 || s.ClipSeconds > 60));

    private static IntPtr Controller => FindWindowW("PapyrusControl", null);

    /// <summary>Starts the tray program if it is not running yet.</summary>
    public static void EnsureController()
    {
        try
        {
            if (Controller != IntPtr.Zero || !File.Exists(EnginePath)) return;
            Process.Start(new ProcessStartInfo(EnginePath, "--tray") { UseShellExecute = false, CreateNoWindow = true });
        }
        catch { /* the Settings page shows that the recorder is not running */ }
    }

    private static bool Post(uint msg, int wparam)
    {
        IntPtr h = Controller;
        if (h == IntPtr.Zero) { EnsureController(); return false; }
        return PostMessageW(h, msg, wparam, IntPtr.Zero);
    }

    public static bool SetBuffer(bool on) => Post(MsgArm, on ? 1 : 0);
    public static bool SaveClipNow() => Post(MsgSave, 0);
    public static bool SetRecording(bool on) => Post(MsgRecord, on ? 1 : 0);
    public static bool ReloadSettings() => Post(MsgReload, 0);

    public static void BringExistingWindowForward()
    {
        IntPtr h = FindWindowW("WinUIDesktopWin32WindowClass", "Papyrus");
        if (h == IntPtr.Zero) return;
        if (IsIconic(h)) ShowWindow(h, 9);       // SW_RESTORE
        SetForegroundWindow(h);
    }

    public static EngineState ReadState()
    {
        bool running = Controller != IntPtr.Zero;
        bool armed = false;
        int state = 0, rec = 0, recMsgNo = 0;
        long since = 0;
        bool keyOk = true;
        string recMsg = "";
        string status = running ? "" : "The Papyrus recorder is not running.";
        if (!running) return new EngineState(false, false, 0, status);
        try
        {
            string f = Path.Combine(DataDir, "state.txt");
            if (File.Exists(f))
            {
                using var fs = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var sr = new StreamReader(fs);
                string? line;
                while ((line = sr.ReadLine()) != null)
                {
                    int eq = line.IndexOf('=');
                    if (eq < 0) continue;
                    string k = line[..eq], v = line[(eq + 1)..];
                    if (k == "armed") armed = v == "1";
                    else if (k == "state") int.TryParse(v, out state);
                    else if (k == "status") status = v;
                    else if (k == "rec") int.TryParse(v, out rec);
                    else if (k == "rec_since") long.TryParse(v, out since);
                    else if (k == "rec_key") keyOk = v == "1";
                    else if (k == "rec_msg" && v.IndexOf('|') is var bar and > 0) { int.TryParse(v[..bar], out recMsgNo); recMsg = v[(bar + 1)..]; }
                }
            }
        }
        catch { /* being rewritten right now: next poll gets it */ }
        return new EngineState(true, armed, state, status, rec, since, keyOk, recMsgNo, recMsg);
    }

    // --- Settings --------------------------------------------------------------------------------------------
    public static RecorderSettings LoadSettings()
    {
        Directory.CreateDirectory(DataDir);
        string f = IniPath;
        var s = new RecorderSettings
        {
            AlwaysOn = GetPrivateProfileIntW("papyrus", "always_on", 0, f) != 0,
            HotkeyVk = (int)GetPrivateProfileIntW("papyrus", "hotkey_vk", 0x78, f),
            HotkeyMods = (int)GetPrivateProfileIntW("papyrus", "hotkey_mods", ModControl | ModShift, f),
            RecordVk = (int)GetPrivateProfileIntW("papyrus", "record_vk", 0x79, f),
            RecordMods = (int)GetPrivateProfileIntW("papyrus", "record_mods", ModControl | ModShift, f),
            ClipSeconds = (int)GetPrivateProfileIntW("papyrus", "clip_seconds", 30, f),
            Fps = (int)GetPrivateProfileIntW("papyrus", "fps", 120, f),
            QualityHeight = (int)GetPrivateProfileIntW("papyrus", "quality_height", 2160, f),
            CaptureMode = GetPrivateProfileIntW("papyrus", "capture_mode", 0, f) == 1 ? 1 : 0,
            Microphone = GetPrivateProfileIntW("papyrus", "microphone", 0, f) != 0,
            Codec = GetPrivateProfileIntW("papyrus", "codec", 0, f) == 1 ? 1 : 0,
            Encoder = Math.Clamp((int)GetPrivateProfileIntW("papyrus", "encoder", 0, f), 0, 2),
            BufferMode = Math.Clamp((int)GetPrivateProfileIntW("papyrus", "buffer_mode", 0, f), 0, 2),
            BufferDir = ReadString("buffer_dir", f),
        };
        if (s.HotkeyVk == 0) { s.HotkeyVk = 0x78; s.HotkeyMods = ModControl | ModShift; }
        if (s.RecordVk == 0) { s.RecordVk = 0x79; s.RecordMods = ModControl | ModShift; }
        return s;
    }

    /// <summary>Writes the settings and tells the tray program to pick them up.</summary>
    public static void SaveSettings(RecorderSettings s)
    {
        Directory.CreateDirectory(DataDir);
        string f = IniPath;
        void W(string key, int v) => WritePrivateProfileStringW("papyrus", key, v.ToString(System.Globalization.CultureInfo.InvariantCulture), f);
        W("always_on", s.AlwaysOn ? 1 : 0);
        W("hotkey_vk", s.HotkeyVk);
        W("hotkey_mods", s.HotkeyMods);
        W("record_vk", s.RecordVk);
        W("record_mods", s.RecordMods);
        W("clip_seconds", s.ClipSeconds);
        W("fps", s.Fps);
        W("quality_height", s.QualityHeight);
        W("capture_mode", s.CaptureMode);
        W("microphone", s.Microphone ? 1 : 0);
        W("codec", s.Codec);
        W("encoder", s.Encoder);
        W("buffer_mode", s.BufferMode);
        WritePrivateProfileStringW("papyrus", "buffer_dir", s.BufferDir.Replace("\"", ""), f);
        ReloadSettings();
    }

    /// <summary>
    /// What the recorder does when a clip is saved: 0 nothing, 1 sound, 2 pop-up, 3 pop-up and sound (default).
    /// The recorder reads it at every save, so changing it needs no restart.
    /// </summary>
    public static int GetSaveNotify()
    {
        try { Directory.CreateDirectory(DataDir); int m = (int)GetPrivateProfileIntW("papyrus", "save_notify", 3, IniPath); return m is >= 0 and <= 3 ? m : 3; }
        catch { return 3; }
    }

    public static void SetSaveNotify(int mode)
    {
        try { Directory.CreateDirectory(DataDir); WritePrivateProfileStringW("papyrus", "save_notify", Math.Clamp(mode, 0, 3).ToString(System.Globalization.CultureInfo.InvariantCulture), IniPath); }
        catch { }
    }

    /// <summary>Small on/off choices the app itself remembers (same settings.ini, ignored by the recorder).</summary>
    public static bool GetFlag(string key, bool fallback)
    {
        try { Directory.CreateDirectory(DataDir); return GetPrivateProfileIntW("app", key, fallback ? 1 : 0, IniPath) != 0; }
        catch { return fallback; }
    }

    public static void SetFlag(string key, bool value)
    {
        try { Directory.CreateDirectory(DataDir); WritePrivateProfileStringW("app", key, value ? "1" : "0", IniPath); }
        catch { }
    }

    public static string HotkeyName(int vk, int mods)
    {
        string text = "";
        if ((mods & ModControl) != 0) text += "Ctrl + ";
        if ((mods & ModAlt) != 0) text += "Alt + ";
        if ((mods & ModShift) != 0) text += "Shift + ";
        string key = vk >= 0x70 && vk <= 0x87 ? "F" + (vk - 0x70 + 1)
                   : (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') ? ((char)vk).ToString()
                   : ((Windows.System.VirtualKey)vk).ToString();
        return text + key;
    }

    // --- The same quality ladder the recorder uses (engine/src/tier.h) --------------------------------------------
    private static readonly int[,,] Ladder =
    {
        { { 100, 150 }, { 60, 90 }, { 40, 60 } },
        { { 50, 75 }, { 35, 50 }, { 22, 33 } },
        { { 30, 45 }, { 20, 30 }, { 12, 18 } },
        { { 16, 24 }, { 10, 15 }, { 6, 9 } },
        { { 8, 12 }, { 5, 8 }, { 3, 5 } },
    };

    /// <summary>Resolution, bitrate and memory the current settings will use on this screen.</summary>
    public static string Estimate(RecorderSettings s)
    {
        int sw = GetSystemMetrics(0), sh = GetSystemMetrics(1);
        int w = sw & ~1, h = sh & ~1;
        if (s.QualityHeight > 0 && s.QualityHeight < sh)
        {
            h = s.QualityHeight & ~1;
            w = (int)(((long)sw * s.QualityHeight + sh / 2) / sh) & ~1;
        }
        long px = (long)w * h;
        int row = px > 2560L * 1440 * 11 / 10 ? 0 : px > 1920L * 1080 * 11 / 10 ? 1 : px > 1280L * 720 * 11 / 10 ? 2 : px > 854L * 480 * 11 / 10 ? 3 : 4;
        int col = s.Fps > 60 ? 0 : s.Fps > 30 ? 1 : 2;
        int mbps = Ladder[row, col, 0];
        if (s.Codec == 1) mbps = Math.Max(1, mbps * 7 / 10);        // AV1: same look at about 70 % of the bitrate
        double slabMb = ((double)mbps * 1000000 / 8 + 80000) * (s.ClipSeconds + 2) * 1.15 / 1048576.0;
        string perHour = $" A full recording takes about {mbps * 3600.0 / 8 / 1000:0} GB per hour.";
        string size = $"Records {(s.Codec == 1 ? "AV1" : "HEVC")} at {w}x{h}{(s.QualityHeight > sh ? " (your screen's own size)" : "")}, {s.Fps} fps, about {mbps} Mbps. ";
        if (!BufferOnDisk(s, h)) return size + $"Buffer in memory: about {slabMb + 65:0} MB while clipping." + perHour;
        double gbPerHour = mbps * 3600.0 / 8 / 1000;
        return size + $"Buffer on the SSD: about 100 MB of memory, a {slabMb / 1024:0.0} GB file, and about {gbPerHour:0} GB written to the SSD per hour of clipping." + perHour;
    }
}
