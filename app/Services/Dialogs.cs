using Microsoft.UI;
using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace Papyrus.Services;

/// <summary>
/// Papyrus's dialogs and their building blocks: a title in the title font, big rounded buttons, an optional red
/// button for things that delete, and option cards (a whole tile you click instead of a small round radio dot).
/// </summary>
public static class Dialogs
{
    // The window can be dark while Windows is light (or the other way round), so theme colours are read from
    // the dictionary for the theme the window is actually showing.
    private static object Res(string key)
    {
        var r = Application.Current.Resources;
        bool light = ((App.Window?.Content as FrameworkElement)?.ActualTheme ?? ElementTheme.Dark) == ElementTheme.Light;
        if (r.ThemeDictionaries.TryGetValue(light ? "Light" : "Dark", out object? d) && d is ResourceDictionary td
            && td.TryGetValue(key, out object? v)) return v;
        return r[key];
    }

    /// <summary>A dialog with large buttons. danger = the main button is red and Enter does not press it.</summary>
    public static ContentDialog Create(XamlRoot root, string title, object content, string primary,
                                       string close = "Cancel", bool danger = false, double width = 480)
    {
        var d = new ContentDialog
        {
            XamlRoot = root,
            Title = new TextBlock
            {
                Text = title, FontSize = 22, FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap,
                FontFamily = (FontFamily)Res("PapyrusTitleFontFamily"),
            },
            Content = content,
            PrimaryButtonText = primary,
            CloseButtonText = close,
            DefaultButton = danger ? ContentDialogButton.None : ContentDialogButton.Primary,
            PrimaryButtonStyle = BigButton((Style)Res("AccentButtonStyle")),
            CloseButtonStyle = BigButton((Style)Res("DefaultButtonStyle")),
            RequestedTheme = (root.Content as FrameworkElement)?.ActualTheme ?? ElementTheme.Default,
        };
        // Windows restyles the button Enter presses, which drops our rounding: put the shape back once it is on screen.
        d.Opened += (_, _) => Reshape(d);
        d.Resources["ContentDialogMaxWidth"] = Math.Max(width, 320);
        d.Resources["ContentDialogMinWidth"] = Math.Min(width, 480);
        d.Resources["ContentDialogPadding"] = new Thickness(28, 24, 28, 24);
        if (danger)
        {
            var red = Windows.UI.Color.FromArgb(255, 0xD9, 0x4B, 0x4B);
            d.Resources["AccentButtonBackground"] = new SolidColorBrush(red);
            d.Resources["AccentButtonBackgroundPointerOver"] = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0xE5, 0x5D, 0x5D));
            d.Resources["AccentButtonBackgroundPressed"] = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0xC2, 0x40, 0x40));
            d.Resources["AccentButtonForeground"] = new SolidColorBrush(Colors.White);
            d.Resources["AccentButtonForegroundPointerOver"] = new SolidColorBrush(Colors.White);
            d.Resources["AccentButtonForegroundPressed"] = new SolidColorBrush(Colors.White);
            d.Resources["AccentButtonBorderBrush"] = new SolidColorBrush(red);
            d.Resources["AccentButtonBorderBrushPointerOver"] = new SolidColorBrush(red);
        }
        return d;
    }

    private static void Reshape(DependencyObject o)
    {
        if (o is Button { Name: "PrimaryButton" or "CloseButton" } b)
        {
            b.CornerRadius = new CornerRadius(21);
            b.MinHeight = 42;
            b.Padding = new Thickness(18, 10, 18, 11);
            return;
        }
        int n = VisualTreeHelper.GetChildrenCount(o);
        for (int i = 0; i < n; i++) Reshape(VisualTreeHelper.GetChild(o, i));
    }

    public static Style BigButton(Style basedOn)
    {
        var s = new Style(typeof(Button)) { BasedOn = basedOn };
        s.Setters.Add(new Setter(FrameworkElement.MinHeightProperty, 42.0));
        s.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(18, 10, 18, 11)));
        s.Setters.Add(new Setter(Control.FontSizeProperty, 14.0));
        s.Setters.Add(new Setter(Control.CornerRadiusProperty, new CornerRadius(21)));
        s.Setters.Add(new Setter(FrameworkElement.HorizontalAlignmentProperty, HorizontalAlignment.Stretch));
        return s;
    }

    /// <summary>A short message with a round icon beside it (warning for deletes).</summary>
    public static FrameworkElement Message(string glyph, string text, bool danger = false)
    {
        var grid = new Grid { ColumnSpacing = 14 };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var chip = new Border
        {
            Width = 40, Height = 40, CornerRadius = new CornerRadius(20), VerticalAlignment = VerticalAlignment.Top,
            Background = danger ? new SolidColorBrush(Windows.UI.Color.FromArgb(0x2E, 0xD9, 0x4B, 0x4B)) : (Brush)Res("PapyrusAccentSoftBrush"),
            Child = new FontIcon
            {
                Glyph = glyph, FontSize = 18,
                Foreground = danger ? new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0xE5, 0x6B, 0x6B)) : (Brush)Res("PapyrusAccentBrush"),
            },
        };
        var tb = new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, FontSize = 14, VerticalAlignment = VerticalAlignment.Center, LineHeight = 21 };
        Grid.SetColumn(tb, 1);
        grid.Children.Add(chip);
        grid.Children.Add(tb);
        return grid;
    }

    /// <summary>
    /// A list of option cards: one selected at a time, the selected one outlined in the accent colour with a tick.
    /// Returns the panel; read the chosen card's Tag through <paramref name="selected"/>.
    /// </summary>
    public static StackPanel OptionCards(IEnumerable<(string Glyph, string Title, string Detail, object Tag)> options, out Func<object?> selected)
    {
        var panel = new StackPanel { Spacing = 8 };
        var cards = new List<(Border Card, FontIcon Tick, object Tag)>();
        int chosen = 0;

        void Paint()
        {
            for (int i = 0; i < cards.Count; i++)
            {
                bool on = i == chosen;
                cards[i].Card.BorderBrush = on ? (Brush)Res("PapyrusAccentBrush") : (Brush)Res("PapyrusBorderBrush");
                cards[i].Card.Background = on ? (Brush)Res("PapyrusAccentSoftBrush") : (Brush)Res("PapyrusInsetBrush");
                cards[i].Tick.Opacity = on ? 1 : 0;
            }
        }

        foreach (var o in options)
        {
            int index = cards.Count;
            var grid = new Grid { ColumnSpacing = 14 };
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            grid.Children.Add(new Border
            {
                Width = 36, Height = 36, CornerRadius = new CornerRadius(10), Background = (Brush)Res("PapyrusAccentSoftBrush"),
                VerticalAlignment = VerticalAlignment.Center,
                Child = new FontIcon { Glyph = o.Glyph, FontSize = 16, Foreground = (Brush)Res("PapyrusAccentBrush") },
            });
            var text = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
            text.Children.Add(new TextBlock { Text = o.Title, FontSize = 14, FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap });
            text.Children.Add(new TextBlock { Text = o.Detail, Style = (Style)Res("CaptionStyle"), TextWrapping = TextWrapping.Wrap });
            Grid.SetColumn(text, 1);
            grid.Children.Add(text);
            var tick = new FontIcon { Glyph = "\uE73E", FontSize = 16, Foreground = (Brush)Res("PapyrusAccentBrush"), VerticalAlignment = VerticalAlignment.Center };
            Grid.SetColumn(tick, 2);
            grid.Children.Add(tick);

            var card = new Border
            {
                Child = grid, Padding = new Thickness(14, 12, 14, 12), CornerRadius = new CornerRadius(18),
                BorderThickness = new Thickness(1.5),
            };
            AutomationPropertiesHelper(card, o.Title);
            card.Tapped += (_, _) => { chosen = index; Paint(); };
            card.PointerEntered += (_, _) => { if (index != chosen) card.Background = (Brush)Res("ButtonBackgroundPointerOver"); };
            card.PointerExited += (_, _) => Paint();
            cards.Add((card, tick, o.Tag));
            panel.Children.Add(card);
        }
        Paint();
        selected = () => cards.Count == 0 ? null : cards[chosen].Tag;
        return panel;
    }

    private static void AutomationPropertiesHelper(FrameworkElement e, string name) =>
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(e, name);

    /// <summary>A setting row inside a dialog: text on the left, a switch on the right.</summary>
    public static (Border Row, ToggleSwitch Switch) SwitchRow(string title, string detail, bool on)
    {
        var sw = new ToggleSwitch { IsOn = on, OnContent = "", OffContent = "", MinWidth = 0, VerticalAlignment = VerticalAlignment.Center };
        var grid = new Grid { ColumnSpacing = 12 };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var text = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        text.Children.Add(new TextBlock { Text = title, FontSize = 14, TextWrapping = TextWrapping.Wrap });
        if (detail.Length > 0) text.Children.Add(new TextBlock { Text = detail, Style = (Style)Res("CaptionStyle"), TextWrapping = TextWrapping.Wrap });
        grid.Children.Add(text);
        Grid.SetColumn(sw, 1);
        grid.Children.Add(sw);
        var row = new Border
        {
            Child = grid, Padding = new Thickness(14, 10, 10, 10), CornerRadius = new CornerRadius(18),
            Background = (Brush)Res("PapyrusInsetBrush"), BorderBrush = (Brush)Res("PapyrusBorderBrush"), BorderThickness = new Thickness(1),
        };
        return (row, sw);
    }
}
