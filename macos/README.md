# Match3D Reborn on a Mac

This sets up the Windows version of [Match3D Reborn](https://match3d.top/) on your Mac. You paste
one line into Terminal; after that, everything happens in Mac windows.

> [!IMPORTANT]
> **This is a test version.** The game runs, the TVs show video, and the sound follows your
> headphones. But rooms look darker than on a PC, and the game stutters, most of all on Macs
> with 8 GB of memory.

**On this page:** [What you need](#what-you-need) · [Install](#install) · [Play](#play) ·
[Check, update or remove](#check-update-or-remove) ·
[What it does and how it works](#what-it-does-and-how-it-works) · [Known problems](#known-problems) ·
[If something goes wrong](#if-something-goes-wrong) · [For advanced users](#for-advanced-users)

## What you need

- **macOS 10.15 (Catalina) or newer**; 11 or newer is better.
- **Any Intel Mac, or an Apple Silicon Mac** (M1 or newer). On Apple Silicon the setup installs
  Rosetta 2, Apple's tool for running Intel programs, if it's missing.
- **About 22 GB of free space** while setting up. The game itself takes about 12 GB.
- **An internet connection.**

## Install

1. **Open Terminal** (in Applications > Utilities), paste this line and press Enter:

   ```bash
   curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher-macos && bash m3dr-patcher-macos
   ```

   This is the only time you need Terminal.

2. **A window lists what the setup will add** to your Mac and how much space it needs. Nothing
   changes before you click **Set up**.

3. **Download the game.** Click **Download**: the setup downloads Match3D Reborn (about 9 GB)
   from the developers' server. That takes a while. If the download stops, open the setup again:
   it goes on where it stopped. If macOS asks whether Terminal may access your Downloads folder,
   click **Allow**.

   Already have the game? Click **I have it already…** and pick its ZIP or `Match3D Reborn.exe`.

4. **On Apple Silicon without Rosetta 2:** click **Yes** to install it. macOS asks for your
   password. This is the only step that needs it.

5. **Wait 5 to 15 minutes.** Windows show what the setup is doing. When it has unpacked the game,
   it offers to delete the ZIP.

6. **Click Start the game** in the last window, then log in as usual.

> [!TIP]
> Set up with version 1.1.0 or older? Paste the same line again: it updates the setup, with the
> TV picture, the headphones fix and the windows.

## Play

Start the game with the app **Match3D Reborn**: find it in Launchpad, or search for it with
Spotlight.

- **The first start is slow.** The game's graphics get prepared, and on Apple Silicon, Rosetta
  translates Wine. Later starts are faster.
- **For smoother play,** quit other apps while you play, web browsers above all. The game needs a
  lot of memory. On Macs with 8 GB, the setup already loads textures at half size to save some.
- Lowering the game's graphics settings helps a little.

## Check, update or remove

Open the app **Match3D Reborn Setup** (Launchpad or Spotlight). It first gets the newest version
of itself, then offers:

- **Check for problems and updates**: checks the setup and offers to repair what's wrong or to
  install a newer patch.
- **Start Match3D Reborn**.
- **Reborn Social inside the game (WebView2)**: installs Microsoft Edge WebView2 into the game's
  Windows folder, so Reborn Social and Browse poses open in the game. A 295 MB download from
  Microsoft. New on the Mac (see Known problems). Not released yet.
- **Make a bug report**: saves the logs in one file in your home folder.
- **Remove Match3D Reborn**: asks about each part. Your game folder is never touched.

## What it does and how it works

Match3D Reborn is made for Windows. The setup runs it with
[Wine](https://www.winehq.org/), which lets Windows programs run on a Mac, plus fixes for the
problems Wine has with this game. These are the same fixes as on Linux; the
[main guide](../README.md#how-the-fixes-work) explains each one.

What the setup adds:

| What | Why | Size |
| --- | --- | --- |
| Rosetta 2 (Apple Silicon only), from Apple | Wine is an Intel program. Installing it means agreeing to Apple's license for it | |
| Python, a private copy (only if your Mac has none) | runs the setup's helpers and the TV download helper | 25 MB |
| Wine 11.23 for macOS, with the patch's fixes | runs the game | 226 MB download, 1 GB |
| DXVK-macOS 1.10.3 | turns the game's Windows graphics (Direct3D 11) into Mac graphics (Metal) | 3 MB |
| ffmpeg, a private copy (only if your Mac has none) | downloads the videos for the in-game TVs. Needs macOS 12; on older macOS, install it with Homebrew | 30 MB |
| The Match3D Reborn patch | the fixes that make the game work under Wine | 1 MB |
| A Windows folder for the game, `~/Games/match3d-reborn-prefix` | your login and settings, and disk copies of the game's biggest files that save memory | about 1.4 GB |
| The apps **Match3D Reborn** and **Match3D Reborn Setup** | start the game; check, update or remove the setup | |
| Microsoft Edge WebView2, only if you say yes (a test on the Mac; not released yet) | opens Reborn Social and Browse poses inside the game | 295 MB download, about 1.3 GB |
| Match3D Reborn itself | the setup downloads it from the developers' server (9 GB) and unpacks it to `~/Games/Match3D-Reborn` | about 11 GB |

Everything except Rosetta stays in your home folder, and Python, ffmpeg, Wine and DXVK stay in
`~/Library/Application Support/m3dr-unix-patcher`, so they don't change your other programs.
The game's own files are never changed, with one exception that the setup asks about first: a
game stuck on version 303 gets the developers' own fix for that. The setup changes two lines in
the game's `Data/projectchat.client.json` and keeps a copy of the old file; the game then updates
itself. While you play, the patch also deletes the temporary files a cut-off TV lookup leaves in
the game's hidden `.local` folder, because they stop every TV.

Fixes only the Mac needs:

- **Sound follows your headphones.** Wine for macOS kept the game's sound on the speakers when
  you plugged in headphones. The patch's sound component follows the Mac's sound output.
- **TV picture.** The Mac's graphics layer lacks a feature the game uses to pass video frames
  along, so TVs played sound only. The patch now passes the frames itself.
- **Less memory.** On Macs with 8 GB, textures load at half size.
- **The game app starts the game.** In version 1.1.0 it opened nothing.

[docs/macos.md](../docs/macos.md) has the technical details and compares other ways to play on a
Mac, such as Boot Camp or Parallels Desktop.

## Known problems

- **Rooms are darker than on a PC.** The setup already uses the graphics settings that helped
  most on the test Mac.
- **The game stutters**, most of all in busy rooms and on Macs with 8 GB. The game needs more
  memory than such a Mac has, so macOS keeps moving parts of it out of the way. Quitting other
  apps helps.
- **Every TV says "video unavailable"**, whatever the link: a TV lookup that was cut off (the game
  closed during it, or it took longer than 45 seconds) left a folder behind, and the game's
  launcher won't look up any link while it's there. The patch deletes that folder by itself
  within a few seconds while the game runs; a patch older than 1.3.0 doesn't, so open **Match3D
  Reborn Setup** to update it. To delete it by hand, quit the game, open the game folder in
  Finder, press Cmd+Shift+. to show hidden folders, open `.local/tv-tools-cache/extract-312` and
  delete the folder whose name starts with `_ME` and ends in `.tmp`.
- **Wine's other graphics mode** (OpenGL) doesn't work: the game stops with a graphics error.
- **Reborn Social opens in your web browser, and Browse poses does nothing.** Both need Microsoft
  Edge WebView2 in the game's Windows folder. The setup can install it: open **Match3D Reborn
  Setup** and choose **Reborn Social inside the game (WebView2)**. Wine for macOS can't show their
  pages by itself, so on a Mac the patch draws them in the game. A page takes a few seconds to show
  the first time. This is new on the Mac: if a page stays empty, sits in the wrong place, doesn't
  take clicks or typing, or the game has trouble, please make a bug report. Not released yet.

## If something goes wrong

1. Open **Match3D Reborn Setup** and choose **Check for problems and updates**. Lines with ✗
   say what's wrong, and the setup offers to repair it. This also fixes a game folder that has
   only the game's launcher (from the website's **Download for Windows** ZIP: the game then says
   **You must install .NET to run this application**), and a game stuck on version 303.
2. If the game still doesn't start or looks wrong, choose **Make a bug report** and
   [open an issue](https://github.com/kinragiez/m3dr-unix-patcher/issues) with the file attached.

> [!WARNING]
> Look through the report before you share it. It can contain your Reborn user name, room names
> and folder names.

## For advanced users

<details>
<summary><b>Terminal commands</b></summary>

Every step also works in Terminal. Run `cd ~` first: that's where the install line saved the
patcher. `bash m3dr-patcher-macos help` lists the commands: `install`, `run`, `check`, `update`,
`renderer`, `webview2`, `uninstall`, `report`. `--no-gui` asks in Terminal instead of windows,
and `--yes` takes every suggested answer without asking.

Every run first updates the patcher itself: if the latest release has a newer
`m3dr-patcher-macos`, it replaces the file and starts again with the same command. `--offline`
skips that, and `M3DR_NO_SELF_UPDATE=1` turns it off.

</details>

<details>
<summary><b>Graphics modes, settings and logs</b></summary>

The game draws with DXVK by default. Wine's own Direct3D through OpenGL doesn't work, because
macOS has only OpenGL 4.1; its Vulkan variant is untested:

```bash
bash m3dr-patcher-macos renderer wined3d-vulkan
```

```bash
bash m3dr-patcher-macos renderer dxvk
```

The second one switches back to DXVK.

Extra settings for the game go into
`~/Library/Application Support/m3dr-unix-patcher/extra-env`, one `NAME=value` per line. They
override the setup's own, and the last line for a name wins. Some useful ones:

| Setting | What it does |
| --- | --- |
| `REBORN_TEXTURE_LIMIT=0` | full-size textures (`1` half, the default on 8 GB Macs; `2` quarter; `3` an eighth). It shrinks rooms' textures, not avatars' |
| `DXVK_ASYNC=1` | stutters less, but leaves objects out until their graphics are ready |
| `DXVK_HUD=fps` | shows the frame rate |
| `WINE_ALIGNED_DLL_CACHE=` | turns off the disk copies of the game's biggest files |

The log of the last start is `logs/wine.log` in that folder (and `wine.log.1` for the start
before). The Setup app's own output is `logs/setup.log`. If rooms stay dark whatever the game's
settings, see [Lighting](../docs/macos.md#lighting): the setup already uses the DXVK and MoltenVK
options that helped on the test Mac. If you try others, note which ones change the room.

</details>

<details>
<summary><b>Test kits</b></summary>

A test kit is a ZIP with a newer `m3dr-patcher-macos`, often with a patch file and its own
`HOW-TO-TEST.txt`, which has the exact line to paste. In general: unpack it, open Terminal, type
`bash ` (with a space), drag `m3dr-patcher-macos` from the kit into the window and press Enter.
A kit's patcher and patch are newer than the release, so `check` doesn't replace them with the
released ones. Add ` install` before Enter to see the first window (what gets added) on a Mac
that's set up already.

</details>

<details>
<summary><b>With Claude Code on the Mac</b></summary>

Start Claude Code in your home folder and ask it to run `bash m3dr-patcher-macos check --no-gui`
and read the logs it names. Run the install yourself, or with `--yes` (takes the suggested
answers). Never give Claude your game password: log in to the game yourself.

</details>

For people working on the setup itself: [docs/macos.md](../docs/macos.md#development-notes) has
the development notes.
