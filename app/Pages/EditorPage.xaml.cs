using System.Globalization;
using System.Runtime.InteropServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Navigation;
using Papyrus.Controls;
using Papyrus.Services;
using Windows.Media.Core;
using Windows.Media.Playback;

namespace Papyrus.Pages;

/// <summary>
/// The editor for one clip: player, clip length, and a row per sound track. Opened by clicking a clip on the
/// Clips page. All real work on files is done by papyrus-engine.exe (--info and --edit).
/// </summary>
public sealed partial class EditorPage : Page
{
    public EditorPage()
    {
        InitializeComponent();
        _videoBar = new RangeBar(Theme.Accent, true) { MinLength = 0.25 };   // the clip in the accent colour
        _videoBar.RangeChanged += ClipRangeChanged;
        _videoBar.SeekRequested += Seek;
        VideoBarHost.Children.Add(_videoBar);
        MasterVolume.Value = s_master;
        _mixReady = false;
        MixBox.IsChecked = Engine.GetFlag("mix_on_save", false);
        _mixReady = true;
        _timer.Tick += Timer_Tick;
        Unloaded += (_, _) => { _timer.Stop(); _playingSelection = false; try { Player.MediaPlayer?.Pause(); } catch { } Player.Source = null; CloseTrackPlayers(); };
    }

    protected override async void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        _timer.Start();
        if (e.Parameter is string path) await OpenClipAsync(path);
    }

    private void Back_Click(object sender, RoutedEventArgs e) => App.Window?.ShowClips(_clipPath);

    private sealed class TrackRow
    {
        public int Number;                 // 1-based sound track number in the clip
        public string Name = "";
        public ToggleSwitch On = null!;     // the track is in: heard in the preview, kept when saving or exporting
        public MediaPlayer? Audio;          // this track on its own, kept in step with the picture
        public double Offset;              // where the track starts relative to the picture, in seconds
        public RangeBar Bar = null!;
        public TextBlock Mode = null!;
        public bool Custom;                // the user moved this track's bars: it no longer follows the clip
        public Slider Volume = null!;
    }

    private readonly List<TrackRow> _tracks = new();
    private readonly DispatcherTimer _timer = new() { Interval = TimeSpan.FromMilliseconds(100) };
    private MediaPlaybackItem? _item;
    private string? _clipPath;
    private double _duration;              // seconds
    private bool _playingSelection;
    private bool _loading;
    private RangeBar _videoBar = null!;
    private bool _mixReady;
    private static readonly Windows.UI.Color[] TrackColors =
    {
        Windows.UI.Color.FromArgb(255, 76, 175, 80), Windows.UI.Color.FromArgb(255, 30, 215, 96),
        Windows.UI.Color.FromArgb(255, 114, 137, 218), Windows.UI.Color.FromArgb(255, 255, 167, 38),
    };

    // ---------------------------------------------------------------------------------------------------------
    // Helpers
    // ---------------------------------------------------------------------------------------------------------
    private static string Clock(double seconds)
    {
        if (seconds < 0) seconds = 0;
        int m = (int)(seconds / 60);
        return string.Format(CultureInfo.InvariantCulture, "{0}:{1:00.000}", m, seconds - m * 60);
    }

    private TimeSpan Position
    {
        get => Player.MediaPlayer?.PlaybackSession?.Position ?? TimeSpan.Zero;
        set { if (Player.MediaPlayer?.PlaybackSession != null) Player.MediaPlayer.PlaybackSession.Position = value; }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Opening a clip
    // ---------------------------------------------------------------------------------------------------------
    private void SetEditorEnabled(bool on)
    {
        _videoBar.IsHitTestVisible = on;
        PlaySelectionButton.IsEnabled = on; ResetButton.IsEnabled = on; SaveButton.IsEnabled = on; DeleteButton.IsEnabled = on;
        ExportButton.IsEnabled = on && !_exporting;
    }

    private void Seek(double seconds)
    {
        _playingSelection = false;
        Position = TimeSpan.FromSeconds(seconds);
    }

    private async Task OpenClipAsync(string path)
    {
        _loading = true;
        _playingSelection = false;
        _clipPath = path;
        CloseTrackPlayers();
        _tracks.Clear();
        TracksPanel.Children.Clear();
        SetEditorEnabled(false);
        ClipTitle.Text = Path.GetFileName(path);

        // Ask the engine what is in the file.
        Directory.CreateDirectory(Engine.DataDir);
        string infoFile = Path.Combine(Engine.DataDir, "studio-info.txt");
        try { File.Delete(infoFile); } catch { }
        int code = await Engine.RunAsync(new[] { "--info", path, "--out", infoFile });
        if (_clipPath != path) return;                     // the user already picked another clip
        if (code != 0 || !File.Exists(infoFile))
        {
            Player.Source = null;
            App.Window?.ShowStatus("This clip cannot be opened: " + Engine.LastError(), true);
            _loading = false;
            return;
        }

        _duration = 0;
        int width = 0, height = 0, fps = 0;
        foreach (string line in File.ReadAllLines(infoFile))
        {
            int eq = line.IndexOf('=');
            if (eq < 0) continue;
            string key = line[..eq], val = line[(eq + 1)..];
            if (key == "durationMs") _duration = double.Parse(val, CultureInfo.InvariantCulture) / 1000.0;
            else if (key == "width") width = int.Parse(val, CultureInfo.InvariantCulture);
            else if (key == "height") height = int.Parse(val, CultureInfo.InvariantCulture);
            else if (key == "fps") fps = int.Parse(val, CultureInfo.InvariantCulture);
            else if (key == "audio")
            {
                string[] parts = val.Split('|');
                if (parts.Length < 2 || parts[1] == "All sound") continue;   // made from the other tracks when saving
                double emptyMs = parts.Length > 3 ? double.Parse(parts[3], CultureInfo.InvariantCulture) : 0;
                double skip = parts.Length > 4 ? double.Parse(parts[4], CultureInfo.InvariantCulture) : 0;
                AddTrackRow(int.Parse(parts[0], CultureInfo.InvariantCulture), parts[1], emptyMs / 1000.0 - skip / 48000.0);
            }
        }
        NoTracksLabel.Visibility = _tracks.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        ClipTitle.Text = string.Format(CultureInfo.InvariantCulture, "{0}   ·   {1}x{2}, {3} fps, {4}", Path.GetFileName(path), width, height, fps, Clock(_duration));
        _width = width; _height = height; _fps = fps;
        SizePlayer();

        _videoBar.StartStep = fps > 0 ? 1.0 / fps : 0;      // the bars move one frame at a time
        _videoBar.Reset(_duration);
        foreach (var t in _tracks) t.Bar.Reset(_duration);
        SyncTracksToClip();
        UpdateTrimLabels();

        _item = new MediaPlaybackItem(MediaSource.CreateFromUri(new Uri(path)));
        Player.Source = _item;
        HookMainPlayer();
        SetEditorEnabled(true);
        _loading = false;

        // Every track can be heard at once: each one plays from its own small file, in step with the picture.
        await OpenTrackPlayersAsync(path);
        if (_clipPath != path) return;

        // Waveforms arrive a moment later; the editor is usable meanwhile.
        var peaks = await Engine.PeaksAsync(path);
        if (_clipPath != path) return;
        foreach (var t in _tracks)
            if (peaks.TryGetValue(t.Number, out byte[]? data)) t.Bar.SetPeaks(data);
    }

    private void AddTrackRow(int number, string name, double offset)
    {
        var row = new TrackRow { Number = number, Name = name, Offset = offset };
        var color = Theme.TrackColor(this);                // sound tracks in a quieter shade of it

        var header = new Grid { ColumnSpacing = 16 };
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(130) });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(110) });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });

        var title = new TextBlock { Text = name, VerticalAlignment = VerticalAlignment.Center, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
        // One switch per track: on = you hear it and it is kept; off = silent and left out of the saved or exported clip
        row.On = new ToggleSwitch { IsOn = true, OnContent = "Track on", OffContent = "Track off", MinWidth = 0, VerticalAlignment = VerticalAlignment.Center };
        row.On.Toggled += (_, _) =>
        {
            if (row.Audio != null) row.Audio.IsMuted = !row.On.IsOn;
            row.Bar.Opacity = row.On.IsOn ? 1 : 0.35;                   // a track that is left out is shown faded
        };
        var volumeLabel = new TextBlock { Text = "Volume 100%", VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right };
        row.Volume = new Slider { Minimum = 0, Maximum = 200, Value = 100, StepFrequency = 5, VerticalAlignment = VerticalAlignment.Center, MaxWidth = 320, HorizontalAlignment = HorizontalAlignment.Stretch };
        row.Volume.ValueChanged += (s, _) =>
        {
            if (s is not Slider sl) return;
            volumeLabel.Text = string.Format(CultureInfo.InvariantCulture, "Volume {0:0}%", sl.Value);
            if (row.Audio != null) row.Audio.Volume = PreviewVolume(row);
        };

        Grid.SetColumn(title, 0); Grid.SetColumn(row.On, 1); Grid.SetColumn(volumeLabel, 2); Grid.SetColumn(row.Volume, 3);
        header.Children.Add(title); header.Children.Add(row.On); header.Children.Add(volumeLabel); header.Children.Add(row.Volume);

        row.Bar = new RangeBar(color, false) { MinLength = 0.2 };
        row.Bar.Reset(_duration > 0 ? _duration : 1);
        row.Bar.SeekRequested += Seek;
        row.Bar.RangeChanged += () => { row.Custom = true; ShowMode(row); };
        row.Mode = new TextBlock { FontSize = 12, Opacity = 0.65 };
        ShowMode(row);
        // A track that is left out is shown faded.

        var block = new StackPanel { Spacing = 6 };
        block.Children.Add(header);
        block.Children.Add(row.Bar);
        block.Children.Add(row.Mode);
        TracksPanel.Children.Add(block);
        _tracks.Add(row);
    }

    // ---------------------------------------------------------------------------------------------------------
    // Hearing every track at once
    // ---------------------------------------------------------------------------------------------------------
    private string? _previewDir;
    private bool _trackPlayersOn;

    private async Task OpenTrackPlayersAsync(string path)
    {
        if (_tracks.Count == 0) return;
        // A fresh folder each time: files of the previous clip may still be held for a moment by the old players.
        string root = Path.Combine(Engine.DataDir, "preview");
        try { foreach (var d in Directory.Exists(root) ? Directory.GetDirectories(root) : Array.Empty<string>()) try { Directory.Delete(d, true); } catch { } } catch { }
        string dir = Path.Combine(root, DateTime.Now.Ticks.ToString(CultureInfo.InvariantCulture));
        Directory.CreateDirectory(dir);
        int code = await Engine.RunAsync(new[] { "--extract-audio", path, "--outdir", dir });
        if (_clipPath != path) return;
        if (code != 0) return;                              // the picture's own sound plays instead
        _previewDir = dir;
        foreach (var t in _tracks)
        {
            string file = Path.Combine(dir, $"track-{t.Number}.m4a");
            if (!File.Exists(file)) continue;
            var mp = new MediaPlayer { AutoPlay = false, IsMuted = !t.On.IsOn, Volume = PreviewVolume(t) };
            mp.Source = MediaSource.CreateFromUri(new Uri(file));
            t.Audio = mp;
        }
        _trackPlayersOn = _tracks.Any(t => t.Audio != null);
        if (_trackPlayersOn && Player.MediaPlayer != null)
        {
            Player.MediaPlayer.IsMuted = true;              // the tracks play the sound now
            Player.TransportControls.IsVolumeButtonVisible = false;   // volume is per track, below
        }
        SyncTrackPlayers(true);
    }

    private void CloseTrackPlayers()
    {
        _trackPlayersOn = false;
        foreach (var t in _tracks)
        {
            if (t.Audio == null) continue;
            try { t.Audio.Pause(); t.Audio.Source = null; t.Audio.Dispose(); } catch { }
            t.Audio = null;
        }
        if (Player.MediaPlayer != null) Player.MediaPlayer.IsMuted = false;
        try { Player.TransportControls.IsVolumeButtonVisible = true; } catch { }
    }

    private MediaPlaybackSession? _hookedSession;
    private void HookMainPlayer()
    {
        var session = Player.MediaPlayer?.PlaybackSession;
        if (session == null || ReferenceEquals(session, _hookedSession)) return;
        _hookedSession = session;
        session.PlaybackStateChanged += (_, _) => DispatcherQueue.TryEnqueue(() => SyncTrackPlayers(true));
        session.SeekCompleted += (_, _) => DispatcherQueue.TryEnqueue(() => SyncTrackPlayers(true));
    }

    /// <summary>
    /// Keeps each track's player on the picture's clock: same play/pause, same position (shifted by where the track
    /// starts). hard = after play, pause or a seek; otherwise only a drift of more than 80 ms is corrected.
    /// </summary>
    private void SyncTrackPlayers(bool hard)
    {
        if (!_trackPlayersOn || Player.MediaPlayer?.PlaybackSession == null) return;
        var main = Player.MediaPlayer.PlaybackSession;
        bool playing = main.PlaybackState == MediaPlaybackState.Playing;
        double now = main.Position.TotalSeconds;
        foreach (var t in _tracks)
        {
            if (t.Audio?.PlaybackSession == null) continue;
            var s = t.Audio.PlaybackSession;
            double target = now - t.Offset;
            try
            {
                if (!playing || target < 0 || target >= s.NaturalDuration.TotalSeconds && s.NaturalDuration > TimeSpan.Zero)
                {
                    if (s.PlaybackState == MediaPlaybackState.Playing) t.Audio.Pause();
                    if (hard) s.Position = TimeSpan.FromSeconds(Math.Max(0, target));
                    continue;
                }
                if (hard || Math.Abs(s.Position.TotalSeconds - target) > 0.08) s.Position = TimeSpan.FromSeconds(target);
                if (s.PlaybackState != MediaPlaybackState.Playing) t.Audio.Play();
            }
            catch { }
        }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Trimming
    // ---------------------------------------------------------------------------------------------------------
    /// <summary>
    /// The clip bars moved. Sound-track bars do NOT move with them: a track the user has not touched is simply cut
    /// with the clip when saving, and a track the user has moved keeps exactly its own range, even outside the clip.
    /// The clip's ends are offered as snap points so a track bar can be lined up with them easily.
    /// </summary>
    private void ClipRangeChanged()
    {
        foreach (var t in _tracks) t.Bar.SnapPoints = new[] { _videoBar.Start, _videoBar.End };
        UpdateTrimLabels();
    }

    private static void ShowMode(TrackRow t) =>
        t.Mode.Text = t.Custom ? "Own range: plays exactly where its bars are" : "Follows the clip: cut where the clip is cut";

    private void SyncTracksToClip()
    {
        foreach (var t in _tracks) { t.Custom = false; ShowMode(t); t.Bar.SnapPoints = new[] { _videoBar.Start, _videoBar.End }; }
    }

    private void UpdateTrimLabels()
    {
        LengthLabel.Text = string.Format(CultureInfo.InvariantCulture, "{0}  to  {1}     new length {2}",
                                         Clock(_videoBar.Start), Clock(_videoBar.End), Clock(Math.Max(0, _videoBar.End - _videoBar.Start)));
    }

    private void MixBox_Changed(object sender, RoutedEventArgs e)
    {
        if (_mixReady) Engine.SetFlag("mix_on_save", MixBox.IsChecked == true);
    }

    private void Reset_Click(object sender, RoutedEventArgs e)
    {
        _videoBar.Reset(_duration);
        foreach (var t in _tracks) t.Bar.Reset(_duration);
        SyncTracksToClip();
        UpdateTrimLabels();
    }

    private void PlaySelection_Click(object sender, RoutedEventArgs e)
    {
        if (Player.MediaPlayer == null) return;
        Position = TimeSpan.FromSeconds(_videoBar.Start);
        _playingSelection = true;
        Player.MediaPlayer.Play();
    }

    private void Timer_Tick(object? sender, object e)
    {
        if (Player.MediaPlayer == null || _clipPath == null) return;
        double now = Position.TotalSeconds;
        _videoBar.SetPlayhead(now);
        foreach (var t in _tracks) t.Bar.SetPlayhead(now);
        SyncTrackPlayers(false);
        if (_playingSelection && now >= _videoBar.End)
        {
            Player.MediaPlayer.Pause();
            _playingSelection = false;
        }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Player size and preview volume
    // ---------------------------------------------------------------------------------------------------------
    private int _width, _height, _fps;
    private static double s_master = 100;                  // preview volume, kept while Papyrus is open

    private void Scroller_SizeChanged(object sender, SizeChangedEventArgs e) => SizePlayer();

    /// <summary>
    /// One centred column holds the top bar, the player and everything below, so their edges line up at any window
    /// size. The player takes the clip's own shape (16:9 for most), as big as the window allows while leaving room
    /// to see the clip strip below it; when the height is what limits it, the column narrows to the picture.
    /// </summary>
    private void SizePlayer()
    {
        const double pad = 48;                              // 24 on each side
        double avail = Scroller.ActualWidth - pad - 16;     // 16: room for the scroll bar
        double viewH = Scroller.ActualHeight;
        if (avail <= 0 || viewH <= 0) return;
        double ratio = _width > 0 && _height > 0 ? (double)_width / _height : 16.0 / 9.0;
        double col = Math.Min(avail, 1400);
        double h = Math.Min(col / ratio, Math.Max(260, viewH * 0.62));
        double w = h * ratio;
        col = Math.Max(Math.Min(col, w), Math.Min(avail, 820));   // hug the picture, but never narrower than 820
        Player.Width = Math.Floor(Math.Min(w, col));
        Player.Height = Math.Floor(Player.Width / ratio);
        RootPanel.Width = col + pad;
        HeaderBar.Width = col + pad;
    }

    private double PreviewVolume(TrackRow t) => Math.Min(1.0, t.Volume.Value / 100.0) * s_master / 100.0;

    private void MasterVolume_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (MasterLabel == null) return;                   // still being built
        s_master = e.NewValue;
        MasterLabel.Text = string.Format(CultureInfo.InvariantCulture, "{0:0}%", s_master);
        MasterIcon.Glyph = s_master <= 0 ? "\uE74F" : s_master < 34 ? "\uE993" : s_master < 67 ? "\uE994" : "\uE767";
        foreach (var t in _tracks) if (t.Audio != null) t.Audio.Volume = PreviewVolume(t);
        if (!_trackPlayersOn && Player.MediaPlayer != null) Player.MediaPlayer.Volume = s_master / 100.0;
    }

    // ---------------------------------------------------------------------------------------------------------
    // Export
    // ---------------------------------------------------------------------------------------------------------
    private bool _exporting;

    private async void Export_Click(object sender, RoutedEventArgs e)
    {
        if (_clipPath == null || _exporting) return;
        string source = _clipPath;
        double seconds = Math.Max(0.1, _videoBar.End - _videoBar.Start);
        double estimateMb = new FileInfo(source).Length / 1048576.0 * seconds / Math.Max(0.1, _duration);

        // The choices as big cards: the original, and the size limits the clip is actually bigger than
        var choices = Exporter.Choices
            .Where(c => c.LimitMb <= 0 || (c.LimitMb < estimateMb && Exporter.Fits(c.LimitMb, seconds)))     // hours don't fit in 10 MB
            .Select(c => (Glyph: c.LimitMb > 0 ? "\uE73F" : "\uE740", Title: c.Label, Detail: c.Detail, Tag: (object)c));
        var cards = Dialogs.OptionCards(choices, out var selected);
        var (clipRow, clipSwitch) = Dialogs.SwitchRow("Copy to the clipboard when done",
            "Then paste it into Discord with Ctrl+V", Engine.GetFlag("export_clipboard", true));
        var panel = new StackPanel { Spacing = 14 };
        panel.Children.Add(new TextBlock
        {
            Text = $"This clip as it is set up now: about {estimateMb:0} MB, {Clock(seconds)}",
            Style = (Style)Application.Current.Resources["CaptionStyle"],
        });
        panel.Children.Add(cards);
        panel.Children.Add(clipRow);
        panel.Children.Add(new TextBlock
        {
            Text = "Exports go to " + Exporter.ExportsDir + ". The cut and the tracks that are on are used; your clip itself is not changed.",
            Style = (Style)Application.Current.Resources["CaptionStyle"], TextWrapping = TextWrapping.Wrap,
        });
        var dialog = Dialogs.Create(XamlRoot, "Export clip", panel, "Export", width: 560);
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        if (selected() is not Exporter.Choice choice) return;
        Engine.SetFlag("export_clipboard", clipSwitch.IsOn);

        _exporting = true;
        ExportButton.IsEnabled = false;
        ExportProgressPanel.Visibility = Visibility.Visible;
        EditorTitle.Visibility = Visibility.Collapsed;           // the progress takes its place
        ExportProgress.IsIndeterminate = true;
        ExportProgressText.Text = "Preparing...";
        // Big ones are prepared next to where they end up: the settings drive may not have the room, and moving is instant
        string temp = estimateMb > 2000 ? Path.Combine(Exporter.ExportsDir, "papyrus-export-temp.mp4") : Path.Combine(Engine.DataDir, "export-temp", "clip.mp4");
        try
        {
            // 1. The clip as it is set up on screen (lossless, like Save)
            Directory.CreateDirectory(Path.GetDirectoryName(temp)!);
            try { File.Delete(temp); } catch { }
            int code = await Engine.RunAsync(EditArgs(source, temp));
            if (code != 0 || !File.Exists(temp)) throw new InvalidOperationException(Engine.LastError());

            // 2. As it is, or smaller
            string name = Path.GetFileNameWithoutExtension(source);
            string dest;
            if (choice.LimitMb == 0)
            {
                dest = Exporter.FreeName(name);
                File.Move(temp, dest);
            }
            else
            {
                dest = Exporter.FreeName($"{name} (under {choice.LimitMb} MB)");
                var profile = Exporter.ProfileFor(choice.LimitMb, seconds, _width, _height, _fps);
                ExportProgress.IsIndeterminate = false;
                ExportProgress.Value = 0;
                ExportProgressText.Text = "Making it smaller: 0%";
                var progress = new Progress<double>(p => { ExportProgress.Value = p; ExportProgressText.Text = $"Making it smaller: {p:0}%"; });
                await Exporter.TranscodeAsync(temp, dest, profile, progress);
            }

            double mb = new FileInfo(dest).Length / 1048576.0;
            bool onClipboard = clipSwitch.IsOn && await Exporter.CopyToClipboardAsync(dest);
            string msg = $"Exported {Path.GetFileName(dest)} ({mb:0.0} MB).";
            if (choice.LimitMb > 0 && mb > choice.LimitMb) msg += $" It came out a little over {choice.LimitMb} MB; try the next smaller size.";
            if (onClipboard) msg += " It is on the clipboard: paste it into Discord with Ctrl+V.";
            App.Window?.ShowStatus(msg, false);
        }
        catch (Exception ex)
        {
            App.Window?.ShowStatus("The clip could not be exported: " + ex.Message, true);
        }
        finally
        {
            try { File.Delete(temp); } catch { }
            _exporting = false;
            ExportProgressPanel.Visibility = Visibility.Collapsed;
            EditorTitle.Visibility = Visibility.Visible;
            ExportButton.IsEnabled = _clipPath != null;
        }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Saving and deleting
    // ---------------------------------------------------------------------------------------------------------
    private async void Save_Click(object sender, RoutedEventArgs e)
    {
        if (_clipPath == null) return;
        string source = _clipPath;
        string name = Path.GetFileNameWithoutExtension(source);
        string output = Path.Combine(Engine.ClipsDir, string.Format(CultureInfo.InvariantCulture, "{0}-edit-{1:HHmmss}.mp4", name, DateTime.Now));
        ClipGames.Carry(source, output);                    // a renamed clip's edits stay under its game

        var args = EditArgs(source, output);

        SaveButton.IsEnabled = false;
        Busy.IsActive = true;
        int code = await Engine.RunAsync(args);
        Busy.IsActive = false;
        SaveButton.IsEnabled = true;
        if (code == 0 && File.Exists(output))
        {
            App.Window?.ShowStatus("Saved " + Path.GetFileName(output) + ". It is open in the editor now.", false);
            await OpenClipAsync(output);
        }
        else App.Window?.ShowStatus("The clip could not be saved: " + Engine.LastError(), true);
    }

    /// <summary>The engine job that writes the clip as it is set up on screen (cut, tracks on/off, volumes).</summary>
    private List<string> EditArgs(string source, string output)
    {
        var args = new List<string>
        {
            "--edit", source, "--out", output,
            "--start", ((long)Math.Round(_videoBar.Start * 1000)).ToString(CultureInfo.InvariantCulture),
            "--end", ((long)Math.Round(_videoBar.End * 1000)).ToString(CultureInfo.InvariantCulture),
        };
        foreach (var t in _tracks)
        {
            // Untouched tracks are cut with the clip; moved tracks use their own bars.
            double start = t.Custom ? t.Bar.Start : _videoBar.Start;
            double end = t.Custom ? t.Bar.End : _videoBar.End;
            args.Add("--atrack");
            args.Add(string.Format(CultureInfo.InvariantCulture, "{0}:{1}:{2}:{3}:{4}", t.Number, t.On.IsOn ? 1 : 0,
                                   (long)Math.Round(start * 1000), (long)Math.Round(end * 1000), (int)t.Volume.Value));
        }
        if (MixBox.IsChecked == true) args.Add("--mix");
        return args;
    }

    private async void Delete_Click(object sender, RoutedEventArgs e)
    {
        if (_clipPath == null) return;
        string path = _clipPath;
        var dialog = Dialogs.Create(XamlRoot, "Delete this clip?",
            Dialogs.Message("\uE74D", Path.GetFileName(path) + " will be moved to the Recycle Bin. You can get it back from there.", danger: true),
            "Delete", danger: true);
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;

        Player.Source = null;
        _item = null;
        _clipPath = null;
        SetEditorEnabled(false);
        await Task.Delay(300);                              // let the player let go of the file
        bool deleted = RecycleBin.Send(path);
        App.Window?.ShowClips();                            // going back clears any old message, so show the new one after
        if (deleted) App.Window?.ShowStatus("Moved to the Recycle Bin.", false);
        else App.Window?.ShowStatus("The clip could not be deleted. Is it open in another program?", true);
    }
}

/// <summary>Moves a file to the Recycle Bin instead of deleting it for good.</summary>
internal static class RecycleBin
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct SHFILEOPSTRUCT
    {
        public IntPtr hwnd;
        public uint wFunc;
        public string pFrom;
        public string? pTo;
        public ushort fFlags;
        [MarshalAs(UnmanagedType.Bool)] public bool fAnyOperationsAborted;
        public IntPtr hNameMappings;
        public string? lpszProgressTitle;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern int SHFileOperation(ref SHFILEOPSTRUCT op);

    public static bool Send(string path) => SendMany(new[] { path });

    /// <summary>Moves several files to the Recycle Bin in one go.</summary>
    public static bool SendMany(IEnumerable<string> paths)
    {
        string from = string.Concat(paths.Select(p => p + "\0")) + "\0";
        if (from.Length <= 1) return true;
        const uint FO_DELETE = 3;
        // FOF_WANTNUKEWARNING: a file too big for the Recycle Bin (a long recording) would be deleted for good, so Windows asks first
        const ushort FOF_WANTNUKEWARNING = 0x4000, FOF_SILENT = 0x0004, FOF_NOCONFIRMATION = 0x0010, FOF_ALLOWUNDO = 0x0040, FOF_NOERRORUI = 0x0400;
        var op = new SHFILEOPSTRUCT
        {
            wFunc = FO_DELETE,
            pFrom = from,
            hwnd = App.Window is { } win ? WinRT.Interop.WindowNative.GetWindowHandle(win) : IntPtr.Zero,
            fFlags = (ushort)(FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOCONFIRMATION | FOF_ALLOWUNDO | FOF_NOERRORUI),
        };
        return SHFileOperation(ref op) == 0 && !op.fAnyOperationsAborted;
    }
}
