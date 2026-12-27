using Windows.ApplicationModel.DataTransfer;
using Windows.Media.MediaProperties;
using Windows.Media.Transcoding;
using Windows.Storage;

namespace Papyrus.Services;

/// <summary>
/// Export: a copy of a clip to share, in Videos\Papyrus\Exports. Either the clip as it is, or made smaller by
/// Windows' own video converter (hardware-accelerated, H.264 + AAC, which every phone, browser and Discord plays).
/// Nothing is uploaded anywhere; the finished file can be put on the clipboard to paste into Discord.
/// </summary>
public static class Exporter
{
    public static string ExportsDir => Path.Combine(Engine.ClipsDir, "Exports");

    /// <summary>One export choice: a size limit in MB, or 0 for the original quality.</summary>
    public sealed record Choice(string Label, string Detail, int LimitMb);

    public static readonly Choice[] Choices =
    {
        new("Original quality", "The clip exactly as it is. Nothing is re-encoded.", 0),
        new("Under 100 MB", "Smaller, still sharp. For Discord with Nitro and most sites.", 100),
        new("Under 50 MB", "Good for Discord with Nitro Basic, WhatsApp and email links.", 50),
        new("Under 10 MB", "Fits Discord without Nitro. Lower resolution.", 10),
    };

    /// <summary>
    /// Settings that land under the size limit: the bitrate that fills it (8 % kept spare for the file's own overhead),
    /// then the largest of 1440p / 1080p / 720p / 480p that bitrate can carry well, at 60 fps or less.
    /// </summary>
    public static MediaEncodingProfile ProfileFor(int limitMb, double seconds, int srcW, int srcH, int srcFps)
    {
        const uint audioBps = 128_000;
        double totalBps = limitMb * 1024.0 * 1024.0 * 8.0 * 0.92 / Math.Max(1.0, seconds);
        uint videoBps = (uint)Math.Max(250_000, totalBps - audioBps);
        int height = videoBps >= 14_000_000 ? 1440 : videoBps >= 6_000_000 ? 1080 : videoBps >= 2_500_000 ? 720 : 480;
        if (srcH > 0 && height > srcH) height = srcH;
        int width = srcH > 0 ? (int)Math.Round(height * (double)srcW / srcH / 2) * 2 : height * 16 / 9 / 2 * 2;
        int fps = Math.Min(srcFps > 0 ? srcFps : 60, videoBps >= 2_500_000 ? 60 : 30);

        var profile = MediaEncodingProfile.CreateMp4(VideoEncodingQuality.HD1080p);
        profile.Video.Width = (uint)width;
        profile.Video.Height = (uint)height;
        profile.Video.Bitrate = videoBps;
        profile.Video.FrameRate.Numerator = (uint)fps;
        profile.Video.FrameRate.Denominator = 1;
        profile.Video.PixelAspectRatio.Numerator = 1;
        profile.Video.PixelAspectRatio.Denominator = 1;
        profile.Audio = AudioEncodingProperties.CreateAac(48000, 2, audioBps);
        return profile;
    }

    /// <summary>False when the size limit would leave too little for a watchable picture (long recordings).</summary>
    public static bool Fits(int limitMb, double seconds) => limitMb * 1024.0 * 1024.0 * 8.0 * 0.92 / Math.Max(1.0, seconds) >= 450_000;

    public static string Describe(MediaEncodingProfile p) =>
        $"{p.Video.Width}x{p.Video.Height}, {p.Video.FrameRate.Numerator} fps, {p.Video.Bitrate / 1_000_000.0:0.0} Mbps";

    /// <summary>Converts source to dest with the profile. progress gets 0..100. Throws with a readable message on failure.</summary>
    public static async Task TranscodeAsync(string source, string dest, MediaEncodingProfile profile, IProgress<double> progress)
    {
        var src = await StorageFile.GetFileFromPathAsync(source);
        Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
        var folder = await StorageFolder.GetFolderFromPathAsync(Path.GetDirectoryName(dest)!);
        var dst = await folder.CreateFileAsync(Path.GetFileName(dest), CreationCollisionOption.ReplaceExisting);
        var transcoder = new MediaTranscoder { HardwareAccelerationEnabled = true };
        var prepared = await transcoder.PrepareFileTranscodeAsync(src, dst, profile);
        if (!prepared.CanTranscode)
        {
            try { await dst.DeleteAsync(); } catch { }
            throw new InvalidOperationException(prepared.FailureReason switch
            {
                TranscodeFailureReason.CodecNotFound => "Windows can't read this clip's video format. For AV1 clips, install the AV1 Video Extension (Settings).",
                TranscodeFailureReason.InvalidProfile => "Windows refused the export settings.",
                _ => "Windows could not convert this clip.",
            });
        }
        var op = prepared.TranscodeAsync();
        op.Progress = (_, p) => progress.Report(p);
        await op;
    }

    /// <summary>A name in Exports that is not taken yet: "name.mp4", "name (2).mp4", ...</summary>
    public static string FreeName(string baseName)
    {
        Directory.CreateDirectory(ExportsDir);
        string path = Path.Combine(ExportsDir, baseName + ".mp4");
        for (int n = 2; File.Exists(path); n++) path = Path.Combine(ExportsDir, $"{baseName} ({n}).mp4");
        return path;
    }

    /// <summary>Puts the file on the clipboard, so Ctrl+V in Discord or Explorer pastes it.</summary>
    public static async Task<bool> CopyToClipboardAsync(string path)
    {
        try
        {
            var file = await StorageFile.GetFileFromPathAsync(path);
            var data = new DataPackage { RequestedOperation = DataPackageOperation.Copy };
            data.SetStorageItems(new[] { file });
            Clipboard.SetContent(data);
            Clipboard.Flush();
            return true;
        }
        catch { return false; }
    }
}
