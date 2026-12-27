using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Navigation;
using Papyrus.Services;
using Windows.Media.Core;
using Windows.Media.Playback;
using Windows.Storage;
using Windows.Storage.FileProperties;
using Windows.System;

namespace Papyrus.Pages;

/// <summary>
/// The clip library: a card per clip with its thumbnail. The list follows the clips folder by itself, so a clip
/// saved with the hotkey (or deleted in Explorer) shows up or disappears without a refresh.
/// Hovering a card for 1.5 seconds plays it silently inside the card. Clicking a card opens it in the editor.
/// Right-clicking a card selects it; while anything is selected, a click adds or removes a card instead.
/// </summary>
public sealed partial class ClipsPage : Page
{
    private sealed class Card
    {
        public string Path = "";
        public DateTime Written;
        public long Size;
        public Button Button = null!;
        public Border Frame = null!;
        public Grid PreviewHost = null!;
        public Image Thumb = null!;
        public TextBlock Detail = null!;
        public Border Badge = null!;
        public FontIcon Check = null!;
        public bool ThumbLoaded;
        public string Duration = "";
        public string Game = "";
        public bool Recording;                             // a full recording (Recordings folder), not a clip
    }

    private const string AllGames = "All games";

    private static SolidColorBrush Amber => Theme.AccentBrush;     // selection colour: the accent
    private static readonly SolidColorBrush Ink = new(Windows.UI.Color.FromArgb(255, 0x0B, 0x09, 0x06));
    private static readonly SolidColorBrush Shade = new(Windows.UI.Color.FromArgb(150, 0, 0, 0));
    private static readonly SolidColorBrush Cream = new(Windows.UI.Color.FromArgb(230, 0xF2, 0xEB, 0xDD));
    private static readonly SolidColorBrush Clear = new(Colors.Transparent);

    private readonly Dictionary<string, Card> _cards = new(StringComparer.OrdinalIgnoreCase);
    private readonly HashSet<string> _selected = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, DateTime> _firstSeen = new(StringComparer.OrdinalIgnoreCase);
    private readonly DispatcherTimer _hoverTimer = new() { Interval = TimeSpan.FromSeconds(1.5) };
    private readonly DispatcherTimer _syncTimer = new() { Interval = TimeSpan.FromMilliseconds(500) };
    private FileSystemWatcher? _watcher;
    private Card? _hoverCard;
    private MediaPlayer? _previewPlayer;
    private MediaPlayerElement? _previewElement;
    private int _generation;
    private bool _syncing, _syncAgain;
    private string? _bringIntoView;
    private List<Card> _all = new();                       // every clip, newest first; the grid shows the filtered part
    private string _game = AllGames;
    private bool _fillingGames;
    private int _kind;                                     // 0 everything, 1 clips, 2 recordings

    private bool Selecting => _selected.Count > 0;

    public ClipsPage()
    {
        InitializeComponent();
        _hoverTimer.Tick += HoverTimer_Tick;
        _syncTimer.Tick += (_, _) => { _syncTimer.Stop(); _ = SyncAsync(); };
        Recorder.LockChanged += PlaceRecorder;
        PlaceRecorder();
        ShowLocation();
        Unloaded += (_, _) => Shutdown();

        KeyboardAcceleratorPlacementMode = KeyboardAcceleratorPlacementMode.Hidden;   // no "Ctrl+A" tip under the pointer
        AddShortcut(VirtualKey.A, VirtualKeyModifiers.Control, () => { SelectAll(); return true; });
        AddShortcut(VirtualKey.Escape, VirtualKeyModifiers.None, () => { if (!Selecting) return false; ClearSelection(); return true; });
        AddShortcut(VirtualKey.Delete, VirtualKeyModifiers.None, () => { if (!Selecting) return false; _ = DeleteSelectedAsync(); return true; });
    }

    private void AddShortcut(VirtualKey key, VirtualKeyModifiers mods, Func<bool> action)
    {
        var accel = new KeyboardAccelerator { Key = key, Modifiers = mods };
        accel.Invoked += (_, args) => args.Handled = !Recorder.IsCapturingHotkey && action();   // keys meant for the hotkey box
        KeyboardAccelerators.Add(accel);
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        _bringIntoView = e.Parameter as string;
        Engine.ClipsDirChanged += OnClipsDirChanged;
        ShowLocation();
        StartWatching();
        _ = SyncAsync();
    }

    /// <summary>Locked: the recorder panel stays above the list. Unlocked: it is the first thing in the list and scrolls away.</summary>
    private void PlaceRecorder()
    {
        Border to = Recorder.Locked ? LockedHost : ScrollHost, from = Recorder.Locked ? ScrollHost : LockedHost;
        if (!ReferenceEquals(to.Child, Recorder)) { from.Child = null; to.Child = Recorder; }
        to.Visibility = Visibility.Visible;
        from.Visibility = Visibility.Collapsed;
    }

    private void ShowLocation() => LocationText.Text = "Right-click a clip to select it. Hover for a preview, click to edit.";

    /// <summary>The clips folder was changed on this page or in Settings: follow the new folder.</summary>
    private void OnClipsDirChanged()
    {
        if (_watcher != null) { _watcher.EnableRaisingEvents = false; _watcher.Dispose(); _watcher = null; }
        ClearSelection();
        StopPreview();
        StartWatching();
        _ = SyncAsync();
    }

    protected override void OnNavigatedFrom(NavigationEventArgs e)
    {
        base.OnNavigatedFrom(e);
        Shutdown();
    }

    private void Shutdown()
    {
        Engine.ClipsDirChanged -= OnClipsDirChanged;
        _generation++;
        _hoverTimer.Stop();
        _syncTimer.Stop();
        StopPreview();
        if (_watcher != null)
        {
            _watcher.EnableRaisingEvents = false;
            _watcher.Dispose();
            _watcher = null;
        }
    }

    // --- Following the clips folder ------------------------------------------------------------------------------
    private void StartWatching()
    {
        if (_watcher != null) return;
        try
        {
            Directory.CreateDirectory(Engine.ClipsDir);
            _watcher = new FileSystemWatcher(Engine.ClipsDir, "*.mp4")
            {
                NotifyFilter = NotifyFilters.FileName | NotifyFilters.LastWrite | NotifyFilters.Size,
                IncludeSubdirectories = true,               // Recordings is a folder inside it
            };
            _watcher.Created += (_, _) => SyncSoon();
            _watcher.Deleted += (_, _) => SyncSoon();
            _watcher.Renamed += (_, _) => SyncSoon();
            _watcher.Changed += (_, _) => SyncSoon();
            _watcher.Error += (_, _) => SyncSoon();          // too many changes at once: just look again
            _watcher.EnableRaisingEvents = true;
        }
        catch { _watcher = null; /* the list still loads; it just will not follow the folder */ }
    }

    /// <summary>Called from the watcher's thread: look at the folder again shortly, once the burst of changes is over.</summary>
    private void SyncSoon() => DispatcherQueue.TryEnqueue(() =>
    {
        _syncTimer.Stop();
        _syncTimer.Interval = TimeSpan.FromMilliseconds(500);
        _syncTimer.Start();
    });

    private static List<FileInfo> ListClips()
    {
        try
        {
            return Engine.ClipFiles(Engine.ClipsDir).Select(p => new FileInfo(p))
                .Where(f => string.Equals(f.Extension, ".mp4", StringComparison.OrdinalIgnoreCase))
                .OrderByDescending(f => f.LastWriteTime).ToList();
        }
        catch { return new List<FileInfo>(); }
    }

    /// <summary>True once nothing is writing the file any more (the recorder keeps it open for writing until it is done).</summary>
    private static bool IsFinished(string path)
    {
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            return fs.Length > 0;
        }
        catch { return false; }
    }

    /// <summary>Brings the cards in line with the folder: adds new clips, drops missing ones, keeps everything else as it is.</summary>
    private async Task SyncAsync()
    {
        if (_syncing) { _syncAgain = true; return; }
        _syncing = true;
        try
        {
            do
            {
                _syncAgain = false;
                int generation = _generation;
                List<FileInfo> files = await Task.Run(ListClips);
                if (generation != _generation) return;

                bool waiting = false;
                var order = new List<Card>();
                var present = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (var f in files)
                {
                    present.Add(f.FullName);
                    if (_cards.TryGetValue(f.FullName, out var card))
                    {
                        if (card.Size != f.Length || card.Written != f.LastWriteTime)
                        {
                            card.Size = f.Length;
                            card.Written = f.LastWriteTime;
                            card.ThumbLoaded = false;
                            card.Duration = "";
                            SetDetail(card);
                        }
                        order.Add(card);
                        continue;
                    }
                    // A clip that is still being written waits; one that stays locked for 10 s is shown anyway.
                    if (!_firstSeen.TryGetValue(f.FullName, out var first)) _firstSeen[f.FullName] = first = DateTime.UtcNow;
                    if (!IsFinished(f.FullName) && DateTime.UtcNow - first < TimeSpan.FromSeconds(10)) { waiting = true; continue; }
                    _firstSeen.Remove(f.FullName);
                    card = BuildCard(f);
                    _cards[f.FullName] = card;
                    order.Add(card);
                }

                foreach (var gone in _cards.Keys.Where(k => !present.Contains(k)).ToList())
                {
                    if (_hoverCard != null && string.Equals(_hoverCard.Path, gone, StringComparison.OrdinalIgnoreCase)) { _hoverTimer.Stop(); StopPreview(); _hoverCard = null; }
                    _cards.Remove(gone);
                    _selected.Remove(gone);
                }
                foreach (var stale in _firstSeen.Keys.Where(k => !present.Contains(k)).ToList()) _firstSeen.Remove(stale);

                _all = order;
                var shown = Arrange();
                EmptyText.Visibility = order.Count == 0 && !waiting ? Visibility.Visible : Visibility.Collapsed;

                if (_bringIntoView != null && _cards.TryGetValue(_bringIntoView, out var target))
                {
                    _bringIntoView = null;
                    target.Button.StartBringIntoView();
                }
                if (waiting)
                {
                    _syncTimer.Stop();
                    _syncTimer.Interval = TimeSpan.FromSeconds(1);
                    _syncTimer.Start();
                }

                await LoadThumbnailsAsync(shown, generation);
            }
            while (_syncAgain);
        }
        finally { _syncing = false; }
    }

    /// <summary>
    /// Puts the clips of the chosen game in the grid, newest first, and refreshes the game list.
    /// Only what changed is moved, so cards that stay keep their thumbnail and any running preview.
    /// </summary>
    private List<Card> Arrange()
    {
        // the game list: most recently recorded first
        if (_kind != 0 && !_all.Any(c => c.Recording)) { _kind = 0; KindBox.SelectedIndex = 0; }
        KindBox.Visibility = _all.Any(c => c.Recording) ? Visibility.Visible : Visibility.Collapsed;
        var ofKind = _kind == 0 ? _all : _all.Where(c => c.Recording == (_kind == 2)).ToList();
        var games = ofKind.Select(c => c.Game).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        if (_game != AllGames && !games.Contains(_game, StringComparer.OrdinalIgnoreCase)) _game = AllGames;
        _fillingGames = true;
        var wanted = new List<string> { AllGames };
        wanted.AddRange(games);
        if (!GameBox.Items.Cast<string>().SequenceEqual(wanted))
        {
            GameBox.Items.Clear();
            foreach (var g in wanted) GameBox.Items.Add(g);
        }
        GameBox.SelectedItem = GameBox.Items.Cast<string>().FirstOrDefault(g => string.Equals(g, _game, StringComparison.OrdinalIgnoreCase)) ?? AllGames;
        GameBox.Visibility = games.Count > 1 ? Visibility.Visible : Visibility.Collapsed;
        _fillingGames = false;

        var shown = _game == AllGames ? ofKind : ofKind.Where(c => string.Equals(c.Game, _game, StringComparison.OrdinalIgnoreCase)).ToList();
        for (int i = 0; i < shown.Count; i++)
        {
            var b = shown[i].Button;
            if (i < Cards.Children.Count && ReferenceEquals(Cards.Children[i], b)) continue;
            int at = Cards.Children.IndexOf(b);
            if (at >= 0) Cards.Children.RemoveAt(at);
            Cards.Children.Insert(i, b);
        }
        while (Cards.Children.Count > shown.Count) Cards.Children.RemoveAt(Cards.Children.Count - 1);

        // a clip that is filtered out cannot stay selected
        var visible = new HashSet<string>(shown.Select(c => c.Path), StringComparer.OrdinalIgnoreCase);
        _selected.RemoveWhere(p => !visible.Contains(p));
        UpdateSelectionLook();
        return shown;
    }

    private void KindBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (KindBox.SelectedIndex < 0 || KindBox.SelectedIndex == _kind) return;
        _kind = KindBox.SelectedIndex;
        _hoverTimer.Stop();
        StopPreview();
        var shown = Arrange();
        _ = LoadThumbnailsAsync(shown, _generation);
    }

    private void GameBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_fillingGames || GameBox.SelectedItem is not string game || game == _game) return;
        _game = game;
        _hoverTimer.Stop();
        StopPreview();
        var shown = Arrange();
        _ = LoadThumbnailsAsync(shown, _generation);
    }

    /// <summary>Thumbnails and lengths come from Windows; load them one by one so the page appears straight away.</summary>
    private async Task LoadThumbnailsAsync(List<Card> cards, int generation)
    {
        foreach (var card in cards)
        {
            if (generation != _generation) return;
            if (card.ThumbLoaded || !_cards.ContainsKey(card.Path)) continue;
            card.ThumbLoaded = true;
            try
            {
                StorageFile file = await StorageFile.GetFileFromPathAsync(card.Path);
                // SingleItem keeps the video's own shape; VideosView pads it with black bars
                using (StorageItemThumbnail thumb = await file.GetThumbnailAsync(ThumbnailMode.SingleItem, 640, ThumbnailOptions.ResizeThumbnail))
                {
                    if (thumb != null && generation == _generation)
                    {
                        var bmp = new BitmapImage();
                        await bmp.SetSourceAsync(thumb);
                        card.Thumb.Source = bmp;
                    }
                }
                var video = await file.Properties.GetVideoPropertiesAsync();
                if (generation == _generation && video.Duration > TimeSpan.Zero)
                {
                    var len = video.Duration;
                    card.Duration = len.TotalHours >= 1
                        ? string.Format(CultureInfo.InvariantCulture, "{0}:{1:00}:{2:00}", (int)len.TotalHours, len.Minutes, len.Seconds)
                        : string.Format(CultureInfo.InvariantCulture, "{0}:{1:00}", (int)len.TotalMinutes, len.Seconds);
                    SetDetail(card);
                }
            }
            catch { /* a clip without a thumbnail still opens */ }
        }
    }

    private static void SetDetail(Card card)
    {
        double mb = card.Size / 1048576.0;
        string size = mb >= 1000 ? string.Format(CultureInfo.CurrentCulture, "{0:0.0} GB", mb / 1024) : string.Format(CultureInfo.CurrentCulture, "{0:0} MB", mb);
        string basic = string.Format(CultureInfo.CurrentCulture, "{0:g}  ·  {1}", card.Written, size);
        card.Detail.Text = card.Duration.Length > 0 ? card.Duration + "  ·  " + basic : basic;
    }

    private Card BuildCard(FileInfo f)
    {
        var card = new Card { Path = f.FullName, Written = f.LastWriteTime, Size = f.Length, Game = ClipGames.Of(f.FullName), Recording = Engine.IsRecording(f.FullName) };

        card.Thumb = new Image { Stretch = Stretch.UniformToFill, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        card.PreviewHost = new Grid { Height = 180, Background = new SolidColorBrush(Colors.Black), CornerRadius = new CornerRadius(6) };
        card.PreviewHost.Children.Add(card.Thumb);

        // Selection mark in the top-left corner: an empty ring while selecting, an amber tick when selected
        card.Check = new FontIcon { Glyph = "", FontSize = 14, Foreground = Ink, Visibility = Visibility.Collapsed };
        card.Badge = new Border
        {
            Width = 26,
            Height = 26,
            CornerRadius = new CornerRadius(13),
            BorderThickness = new Thickness(2),
            Margin = new Thickness(8),
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Top,
            Child = card.Check,
            Visibility = Visibility.Collapsed,
            IsHitTestVisible = false,
        };
        Canvas.SetZIndex(card.Badge, 10);
        card.PreviewHost.Children.Add(card.Badge);

        if (card.Recording)
        {
            var tag = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            tag.Children.Add(new Microsoft.UI.Xaml.Shapes.Ellipse { Width = 8, Height = 8, Fill = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0xE6, 0x48, 0x48)), VerticalAlignment = VerticalAlignment.Center });
            tag.Children.Add(new TextBlock { Text = "Recording", FontSize = 12, Foreground = Cream });
            var tagBox = new Border
            {
                Child = tag, Padding = new Thickness(9, 3, 10, 4), CornerRadius = new CornerRadius(11), Margin = new Thickness(8), IsHitTestVisible = false,
                Background = new SolidColorBrush(Windows.UI.Color.FromArgb(190, 0, 0, 0)), HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Top,
            };
            Canvas.SetZIndex(tagBox, 10);
            card.PreviewHost.Children.Add(tagBox);
        }

        var name = new TextBlock { Text = System.IO.Path.GetFileNameWithoutExtension(f.Name), TextTrimming = TextTrimming.CharacterEllipsis, Margin = new Thickness(2, 8, 2, 0) };
        card.Detail = new TextBlock { Opacity = 0.65, FontSize = 12, Margin = new Thickness(2, 2, 2, 0) };
        SetDetail(card);

        var stack = new StackPanel();
        stack.Children.Add(card.PreviewHost);
        stack.Children.Add(name);
        stack.Children.Add(card.Detail);

        // The amber selection outline sits inside the button, so the button's own hover look never hides it.
        card.Frame = new Border { Child = stack, BorderThickness = new Thickness(2), BorderBrush = Clear, CornerRadius = new CornerRadius(8), Padding = new Thickness(4) };

        card.Button = new Button
        {
            Content = card.Frame,
            Padding = new Thickness(4),
            Margin = new Thickness(0, 0, 12, 12),
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
            HorizontalContentAlignment = HorizontalAlignment.Stretch,
            VerticalContentAlignment = VerticalAlignment.Top,
            Tag = card,
        };
        card.Button.Click += Card_Click;
        card.Button.RightTapped += Card_RightTapped;
        card.Button.PointerEntered += Card_PointerEntered;
        card.Button.PointerExited += Card_PointerExited;
        card.Button.PointerCanceled += Card_PointerExited;
        return card;
    }

    // --- Opening and selecting -----------------------------------------------------------------------------------
    private void Card_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Button b || b.Tag is not Card card) return;
        if (Selecting) { Toggle(card); return; }
        _hoverTimer.Stop();
        StopPreview();
        App.Window?.OpenEditor(card.Path);
    }

    private void Card_RightTapped(object sender, RightTappedRoutedEventArgs e)
    {
        e.Handled = true;
        if (sender is Button b && b.Tag is Card card) Toggle(card);
    }

    private void Toggle(Card card)
    {
        if (!_selected.Remove(card.Path)) _selected.Add(card.Path);
        UpdateSelectionLook();
    }

    private void SelectAll()
    {
        foreach (var b in Cards.Children.OfType<Button>()) if (b.Tag is Card c) _selected.Add(c.Path);
        UpdateSelectionLook();
    }

    private void ClearSelection()
    {
        _selected.Clear();
        UpdateSelectionLook();
    }

    private void UpdateSelectionLook()
    {
        bool selecting = Selecting;
        foreach (var card in _cards.Values)
        {
            bool on = _selected.Contains(card.Path);
            card.Frame.BorderBrush = on ? Amber : Clear;
            card.Badge.Visibility = selecting ? Visibility.Visible : Visibility.Collapsed;
            card.Badge.Background = on ? Amber : Shade;
            card.Badge.BorderBrush = on ? Amber : Cream;
            card.Check.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
        }
        SelectionBar.Visibility = selecting ? Visibility.Visible : Visibility.Collapsed;
        TitleBar.Visibility = selecting ? Visibility.Collapsed : Visibility.Visible;     // the bar takes the title's place
        int n = _selected.Count;
        SelectionText.Text = n == 1 ? "1 clip selected" : $"{n} clips selected";
        RenameButton.IsEnabled = n == 1;
    }

    private void SelectAll_Click(object sender, RoutedEventArgs e) => SelectAll();
    private void Done_Click(object sender, RoutedEventArgs e) => ClearSelection();
    private void Delete_Click(object sender, RoutedEventArgs e) => _ = DeleteSelectedAsync();

    private List<string> SelectedInOrder() =>
        Cards.Children.OfType<Button>().Select(b => (Card)b.Tag).Where(c => _selected.Contains(c.Path)).Select(c => c.Path).ToList();

    // --- Actions on the selected clips ---------------------------------------------------------------------------
    private async Task DeleteSelectedAsync()
    {
        var paths = SelectedInOrder();
        if (paths.Count == 0) return;
        var dialog = Dialogs.Create(XamlRoot,
            paths.Count == 1 ? "Delete this clip?" : $"Delete {paths.Count} clips?",
            Dialogs.Message("\uE74D", (paths.Count == 1 ? "It will be moved" : "They will be moved") + " to the Recycle Bin. You can get "
                + (paths.Count == 1 ? "it" : "them") + " back from there.", danger: true),
            "Move to Recycle Bin", danger: true);
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;

        _hoverTimer.Stop();
        StopPreview();
        await Task.Delay(200);                              // let a hover preview let go of its file
        bool ok = RecycleBin.SendMany(paths);
        int left = paths.Count(File.Exists);
        foreach (var p in paths) if (!File.Exists(p)) _selected.Remove(p);
        await SyncAsync();
        if (ok && left == 0) App.Window?.ShowStatus(paths.Count == 1 ? "Moved 1 clip to the Recycle Bin." : $"Moved {paths.Count} clips to the Recycle Bin.", false);
        else App.Window?.ShowStatus(left == 1 ? "1 clip could not be deleted. Is it open in another program?" : $"{left} clips could not be deleted. Are they open in another program?", true);
    }

    private async void Rename_Click(object sender, RoutedEventArgs e)
    {
        var paths = SelectedInOrder();
        if (paths.Count != 1) return;
        string oldPath = paths[0];
        string dir = System.IO.Path.GetDirectoryName(oldPath) ?? Engine.ClipsDir;
        var box = new TextBox
        {
            Text = System.IO.Path.GetFileNameWithoutExtension(oldPath), SelectionStart = 0, Header = "New name",
            FontSize = 15, Padding = new Thickness(12, 9, 12, 10), CornerRadius = new CornerRadius(10),
        };
        box.SelectAll();
        var error = new TextBlock
        {
            Visibility = Visibility.Collapsed, Margin = new Thickness(0, 8, 0, 0), TextWrapping = TextWrapping.Wrap,
            Foreground = new Microsoft.UI.Xaml.Media.SolidColorBrush(Windows.UI.Color.FromArgb(255, 0xE5, 0x6B, 0x6B)),
        };
        var panel = new StackPanel { Spacing = 4 };
        panel.Children.Add(box);
        panel.Children.Add(new TextBlock { Text = "The .mp4 ending is kept for you.", Style = (Style)Application.Current.Resources["CaptionStyle"] });
        panel.Children.Add(error);
        var dialog = Dialogs.Create(XamlRoot, "Rename clip", panel, "Rename");
        string? newPath = null;
        dialog.PrimaryButtonClick += (_, args) =>
        {
            string name = box.Text.Trim();
            if (name.EndsWith(".mp4", StringComparison.OrdinalIgnoreCase)) name = name[..^4].TrimEnd();
            string? problem = null;
            if (name.Length == 0) problem = "Type a name.";
            else if (name.IndexOfAny(System.IO.Path.GetInvalidFileNameChars()) >= 0) problem = "A name can't contain any of these: \\ / : * ? \" < > |";
            else
            {
                string candidate = System.IO.Path.Combine(dir, name + ".mp4");
                if (!string.Equals(candidate, oldPath, StringComparison.OrdinalIgnoreCase) && File.Exists(candidate)) problem = "A clip with that name already exists.";
                else newPath = candidate;
            }
            if (problem != null)
            {
                error.Text = problem;
                error.Visibility = Visibility.Visible;
                args.Cancel = true;
            }
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary || newPath == null) return;
        if (string.Equals(newPath, oldPath, StringComparison.Ordinal)) return;

        _hoverTimer.Stop();
        StopPreview();
        try
        {
            await Task.Delay(150);
            File.Move(oldPath, newPath);
            ClipGames.Carry(oldPath, newPath);              // keeps its place under its game
            _selected.Clear();                              // done with it: back to normal clicking
            await SyncAsync();
        }
        catch (Exception ex)
        {
            App.Window?.ShowStatus(ex is IOException ? "The clip could not be renamed. Is it open in another program?" : ex.Message, true);
        }
    }

    private void ShowInFolder_Click(object sender, RoutedEventArgs e)
    {
        var paths = SelectedInOrder();
        if (paths.Count == 0) return;
        // clips and recordings live in different folders: one Explorer window for each
        bool shown = true;
        foreach (var folder in paths.GroupBy(p => System.IO.Path.GetDirectoryName(p) ?? Engine.ClipsDir)) shown &= ShellSelect.Show(folder.Key, folder.ToList());
        if (!shown)
        {
            try { Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{paths[0]}\"") { UseShellExecute = true }); }
            catch (Exception ex) { App.Window?.ShowStatus(ex.Message, true); }
        }
        ClearSelection();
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

    // --- Hover preview -------------------------------------------------------------------------------------------
    private void Card_PointerEntered(object sender, PointerRoutedEventArgs e)
    {
        if (sender is not Button b || b.Tag is not Card card) return;
        if (!ReferenceEquals(_hoverCard, card)) StopPreview();
        _hoverCard = card;
        _hoverTimer.Stop();
        _hoverTimer.Start();                       // 1.5 seconds from now, if the pointer is still here
    }

    private void Card_PointerExited(object sender, PointerRoutedEventArgs e)
    {
        _hoverTimer.Stop();
        _hoverCard = null;
        StopPreview();
    }

    private void HoverTimer_Tick(object? sender, object e)
    {
        _hoverTimer.Stop();
        if (_hoverCard == null || _previewPlayer != null) return;
        try
        {
            _previewPlayer = new MediaPlayer { IsMuted = true, IsLoopingEnabled = true };
            _previewPlayer.Source = MediaSource.CreateFromUri(new Uri(_hoverCard.Path));
            _previewElement = new MediaPlayerElement { AreTransportControlsEnabled = false, Stretch = Stretch.UniformToFill, IsHitTestVisible = false };
            _previewElement.SetMediaPlayer(_previewPlayer);
            _hoverCard.PreviewHost.Children.Insert(1, _previewElement);     // above the thumbnail, under the selection mark
            _previewPlayer.Play();
        }
        catch { StopPreview(); }
    }

    private void StopPreview()
    {
        try
        {
            if (_previewElement != null)
            {
                if (_previewElement.Parent is Grid host) host.Children.Remove(_previewElement);
                _previewElement.SetMediaPlayer(null);
            }
            if (_previewPlayer != null)
            {
                _previewPlayer.Pause();
                _previewPlayer.Source = null;
                _previewPlayer.Dispose();
            }
        }
        catch { }
        _previewElement = null;
        _previewPlayer = null;
    }
}

/// <summary>Opens Explorer on a folder with several files already selected.</summary>
internal static class ShellSelect
{
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr ILCreateFromPathW(string path);

    [DllImport("shell32.dll")]
    private static extern void ILFree(IntPtr pidl);

    [DllImport("shell32.dll")]
    private static extern int SHOpenFolderAndSelectItems(IntPtr pidlFolder, uint cidl, IntPtr[] apidl, uint flags);

    public static bool Show(string folder, IReadOnlyList<string> files)
    {
        IntPtr dir = ILCreateFromPathW(folder);
        if (dir == IntPtr.Zero) return false;
        var items = files.Select(ILCreateFromPathW).Where(p => p != IntPtr.Zero).ToArray();
        try { return items.Length > 0 && SHOpenFolderAndSelectItems(dir, (uint)items.Length, items, 0) == 0; }
        finally
        {
            foreach (var p in items) ILFree(p);
            ILFree(dir);
        }
    }
}
