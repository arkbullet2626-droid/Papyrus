# Papyrus Privacy Policy

Papyrus by Opifex Studios · Version 0.22.0 · Effective December 27, 2026
Privacy contact: Rythm, support@opifexstudios.ca

## The short version

- Papyrus records your game so you can save the last few seconds as a clip, or a full recording when you ask for one. Everything it records and saves stays on your PC. **Papyrus makes no internet connections at all, and we don't have servers that receive your data.**
- No accounts, no analytics, no usage stats, no crash reports, no update checks.
- Nothing is kept unless you save it: while clipping, Papyrus only holds the last few seconds (30 by default) and keeps overwriting them. A clip is written to your PC only when you press your save hotkey or click "Save clip now". A full recording is written only between the moment you press Record and the moment it stops.
- Papyrus never hooks into, injects into or reads the memory of your games.
- Papyrus is open source, so anyone can check exactly what it does: github.com/arkbullet2626-droid/Papyrus

## What Papyrus records, and when

Nothing is recorded until you click **Start clipping** or **Record**, press your record hotkey (Ctrl+Shift+F10 unless you change it), or turn on **Always on** in Settings. While clipping or recording is on:

- **Picture:** in "Fullscreen games" mode (the default), only the window of the fullscreen game you're playing, and only while it's open. In "Whole screen" mode, everything on your main monitor, including other apps, notifications and anything else visible.
- **Sound:** only the game, Spotify and Discord, each on its own track, plus your **microphone** if you turn it on in Settings (it's off by default). No other app's sound is recorded.
  - **Discord sound includes the voices of the people you're talking to.** If you share clips, make sure the people in them are happy with that.
- **The replay buffer:** the recording is kept only as the last few seconds (15 seconds to 2 minutes, your choice), compressed, and constantly overwritten. It's held in memory, or, if you choose "SSD" in Settings (or it's chosen automatically for long or 4K clips), in one hidden file that's deleted when clipping stops or Papyrus closes.
- **Full recordings:** when you press **Record**, everything from then on is written to a file on your PC, with the same picture and sound as above, until you stop it. In "Fullscreen games" mode it also stops by itself when the game closes. It stops by itself after 12 hours or when the disk is almost full. If your PC crashes while recording, Papyrus repairs the unfinished file the next time it starts.
- **Game names:** to name your clips and recordings (for example "Rocket League 2026-12-20 15-11-31"), Papyrus reads the name of the fullscreen program that's open. To pick out the game, Spotify and Discord, it looks at the names of running programs. This stays on your PC.

## What stays on your PC

Opifex Studios can't see any of these.

- **Clips:** `Videos\Papyrus`, or another folder on your PC that you choose in Papyrus, as MP4 files. Full recordings go to a `Recordings` folder inside it, and exports to an `Exports` folder. They stay until you delete them. Uninstalling Papyrus never deletes them.
- **Settings and logs:** `%LOCALAPPDATA%\Opifex\Papyrus`:
  - `settings.ini`: your choices in Papyrus.
  - `clip-games.txt`: which game a clip belongs to, for clips you've renamed in Papyrus.
  - `logs\`: what the recorder did, for troubleshooting: performance figures, errors, your graphics card's name, and the names of saved clips and recordings (which include the game's name). Nothing is sent to us; if you report a problem, you choose whether to share a log.
  - `buffer\`: the SSD replay buffer file, only while clipping with the SSD option, deleted when clipping stops.
  - `preview\` and `export-temp\`: short-lived copies the editor uses to play each sound track and to make exports. They're replaced or deleted as you go.
- **Windows' own copies:** like with any video file, Windows may keep thumbnails of your clips in its thumbnail cache. If you use **Export** with "Copy to the clipboard", the file is put on the Windows clipboard; if you've turned on Windows clipboard history or clipboard sync across devices, Windows handles it as its settings say.

## What Papyrus changes on your PC

- **Always on** (off by default): adds an entry named "Papyrus" to your Windows startup list, so Papyrus starts when you sign in and starts clipping. Turning it off removes the entry.
- **Your clips:** Papyrus only renames, moves or deletes clips when you tell it to. Deleting moves them to the Recycle Bin (if a file is too big for it, Windows asks before deleting it for good).

## What goes online

**Nothing, from Papyrus itself.** It makes no network connections, not even to check for updates.

- **Downloads.** Papyrus's installer is hosted on GitHub. When you download it, from our website or from GitHub, GitHub receives your IP address under GitHub's privacy statement.
- **Links.** A few links open websites in your browser when you click them: "Join our Discord" (discord.gg), "Get the AV1 Video Extension" (the Microsoft Store), and "Read the full privacy policy" (GitHub). Those sites follow their own privacy policies.
- **Sharing.** Clips only leave your PC when you share them yourself, for example by pasting an export into Discord. Those services' own privacy policies apply.

## Deleting your data

- **Clips:** delete them in Papyrus (right-click to select, then Delete) or in your clips folder (`Videos\Papyrus` unless you chose another).
- **Settings and logs:** exit Papyrus (right-click its tray icon, Exit Papyrus), then delete `%LOCALAPPDATA%\Opifex\Papyrus`.
- **Uninstalling:** Windows Settings > Apps > Installed apps > Papyrus > Uninstall. This removes the program, its Start menu entries and its startup entry. Choose **Yes** when asked "Also delete Papyrus's settings and logs?" to delete `%LOCALAPPDATA%\Opifex\Papyrus` too. Your clips are kept either way.

## Security

Papyrus's files are protected by your Windows account: anyone who can sign in to your Windows account can open your clips and settings. Papyrus runs as a normal user and doesn't need administrator rights.

## Young people

Papyrus is for people **13 and older**. It has no accounts and doesn't send us any personal information, but you must be at least 13 to install and use it.

## Changes

This policy describes Papyrus version 0.22.0. If a new version changes what Papyrus records, stores or sends, we'll update this policy and the date at the top before that version is released.

## Contact

Questions about Papyrus and privacy? Rythm is responsible for privacy at Opifex Studios. Email `support@opifexstudios.ca`. You can also contact the Office of the Information and Privacy Commissioner of Alberta. For how the website handles your information, see our website privacy policy.
