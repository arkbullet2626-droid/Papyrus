# Papyrus

An ultra-light instant-replay game clipper for Windows by Opifex Studios.

Papyrus keeps the last 30 seconds of your game as compressed video. Press **Ctrl+Shift+F9** and those 30 seconds are saved as an `.mp4`.

**Status: early development.** Works on NVIDIA, AMD and Intel graphics.

## Download

Get the latest `Papyrus-Setup-x.y.z.exe` from the [Releases page](https://github.com/arkbullet2626-droid/Papyrus/releases/latest).

The installer is not code-signed yet, so Windows SmartScreen shows "Windows protected your PC". Click **More info**, then **Run anyway**.

## Using it

Open **Papyrus** from the Start menu.

- **Clips:** click **Start clipping**, and choose what to record (fullscreen games only, or the whole screen), the save hotkey, clip length, quality and frame rate. Your clips appear below as thumbnails, newest first, and new ones show up by themselves. Click **Record** (or press Ctrl+Shift+F10) to keep everything until you stop, with clipping on or off. Rest the pointer on a clip to preview it, click it to open the editor, right-click to select clips (then rename, show in folder or delete). Filter by game at the top.
- **Editor:** shorten the clip frame by frame, switch sound tracks on or off, shorten them, change their volume, and save as a new clip. The picture is never re-encoded. **Export** makes a copy to share: the original, or under 100 / 50 / 10 MB for Discord, and can put it on the clipboard.
- **Settings:** the look (light, dark or match Windows, and an accent colour), Always on, what happens when a clip is saved, the video format (HEVC or AV1), the encoder, where the replay buffer is kept (memory or SSD), the microphone.

Clips go to `Videos\Papyrus` (or any folder you pick on the Clips page), named after the game; full recordings go to a `Recordings` folder inside it. Every clip and recording starts with an "All sound" track (everything blended), followed by the game, Spotify, Discord and microphone on their own tracks.

Closing the window does not stop recording: a small recorder stays in the tray near the clock. Right-click its icon and choose **Exit Papyrus** to quit.

## Privacy

Papyrus makes no internet connections, has no accounts and collects nothing. Clips, settings and logs stay on your PC. Papyrus is for ages 13 and up. Full details: [PRIVACY.md](PRIVACY.md).

## Requirements

- Windows 10 version 2004 or newer (Windows 11 recommended)
- A graphics card that can encode HEVC: NVIDIA GTX 10-series or newer (driver 570+), AMD Radeon RX 400-series / Ryzen with Radeon graphics or newer, Intel 7th-generation Core graphics, Iris Xe or Arc or newer
- AV1 needs NVIDIA RTX 40-series, AMD Radeon RX 7000-series or Intel Arc or newer

## How it works

- Capture: Windows Graphics Capture. No hooks, no DLL injection.
- Colour conversion on the GPU. Encoding on the card's own video encoder: NVENC directly on NVIDIA, Windows' hardware encoder (AMD AMF, Intel Quick Sync) on AMD and Intel. A raw frame never leaves the GPU.
- Sound is captured per app with WASAPI: the game, Spotify, Discord and an optional microphone each get their own AAC track. No other app is recorded.
- Only compressed packets are buffered, in one pre-allocated block of RAM, or in one file on the SSD.
- A full recording copies the same encoded stream to a file, so it adds no second encode. If the PC crashes, the next start repairs the file.
- Saving a clip copies packets into an MP4 without re-encoding.
- No network connections, no telemetry, no accounts.

The full design and the performance budgets are in [docs/SPEC.md](docs/SPEC.md).

## Building from source

Needs Python with `pip install ziglang`.

```
sh build.sh
```

This produces `dist/papyrus-engine.exe`. The Papyrus app is a WinUI 3 project in `app/` (`dotnet publish`, .NET 8). The setup wizard is built with Inno Setup 6 from `installer/papyrus.iss`; see `.github/workflows/release.yml`.

## Licence

Papyrus is released under the [MIT License](LICENSE). Copyright (c) 2026 Opifex Studios.

## Third-party

`third_party/nv-codec-headers/nvEncodeAPI.h` comes from [FFmpeg/nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) under the MIT licence.

The fonts [Nunito](https://github.com/googlefonts/nunito) and [Fredoka](https://github.com/hafontia/Fredoka-One) are used under the SIL Open Font License 1.1; the licence texts are in `app/Assets/Fonts` and are installed next to the fonts. The files in `app/Assets/Fonts/static` are fixed-weight copies made from the originals for the installer and the clip pop-up.
