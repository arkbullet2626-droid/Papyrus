using Microsoft.UI.Xaml;

namespace Papyrus.Services;

/// <summary>
/// Changing where clips are saved, the same way from the Clips page and from Settings: pick a folder, check it,
/// offer to bring the existing clips along, then switch. New clips go there from the next save; clipping keeps
/// running and nothing in the replay buffer is lost.
/// </summary>
public static class ClipsFolder
{
    public static async Task ChangeAsync(XamlRoot root)
    {
        try
        {
            var picker = new Windows.Storage.Pickers.FolderPicker();
            picker.FileTypeFilter.Add("*");
            picker.SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.VideosLibrary;
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(App.Window!));
            var folder = await picker.PickSingleFolderAsync();
            if (folder == null) return;
            await SwitchAsync(root, folder.Path);
        }
        catch (Exception ex) { App.Window?.ShowStatus("Could not pick a folder: " + ex.Message, true); }
    }

    public static Task UseDefaultAsync(XamlRoot root) => SwitchAsync(root, Engine.DefaultClipsDir);

    private static async Task SwitchAsync(XamlRoot root, string newDir)
    {
        string oldDir = Engine.ClipsDir;
        if (string.Equals(Path.GetFullPath(oldDir).TrimEnd('\\'), Path.GetFullPath(newDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) return;
        if (Path.GetFullPath(newDir).StartsWith(Path.GetFullPath(Engine.DataDir), StringComparison.OrdinalIgnoreCase))
        {
            App.Window?.ShowStatus("That folder is where Papyrus keeps its settings. Pick another one for clips.", true);
            return;
        }

        if (Engine.ReadState().Rec >= 2)
        {
            App.Window?.ShowStatus("Stop the recording first, then change the folder.", true);
            return;
        }
        int count = Engine.ClipFiles(oldDir).Count;
        bool move = false;
        if (count > 0)
        {
            var dialog = Dialogs.Create(root, "Move your clips too?",
                Dialogs.Message("\uE8DE", $"You have {count} clip{(count == 1 ? "" : "s")} in {oldDir}. Move {(count == 1 ? "it" : "them")} to {newDir} so "
                    + $"{(count == 1 ? "it keeps" : "they keep")} showing in Papyrus? If you leave {(count == 1 ? "it" : "them")}, {(count == 1 ? "it stays" : "they stay")} where "
                    + $"{(count == 1 ? "it is" : "they are")}, just not in the list."),
                "Move my clips", "Leave them there", width: 520);
            move = await dialog.ShowAsync() == Microsoft.UI.Xaml.Controls.ContentDialogResult.Primary;
        }

        string? problem = Engine.SetClipsDir(newDir);
        if (problem != null) { App.Window?.ShowStatus(problem, true); return; }

        if (!move) { App.Window?.ShowStatus("New clips will be saved in " + Engine.ClipsDir + ".", false); return; }
        App.Window?.ShowStatus($"Moving {count} clip{(count == 1 ? "" : "s")}...", false);
        string target = Engine.ClipsDir;
        var (moved, skipped) = await Task.Run(() => Engine.MoveClips(oldDir, target));
        App.Window?.ShowStatus(skipped == 0
            ? $"Moved {moved} clip{(moved == 1 ? "" : "s")}. New clips will be saved in {target}."
            : $"Moved {moved}; {skipped} could not be moved (open in another program, or the name is taken) and stayed in {oldDir}.", skipped > 0);
    }
}
