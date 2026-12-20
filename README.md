# Match3D Reborn Unix Patcher

Play the Windows game [Match3D Reborn](https://match3d.top/) on **Linux**, and, as a test
version, on a **Mac**. You paste one line, and the patcher sets up everything else: the game, the
software it needs, and the fixes that make it work.

**With the patch:**

- ✅ the game starts (without it, it freezes on current Wine and Proton);
- ✅ the launcher installs game updates;
- ✅ in-game TVs play YouTube and other links, with seeking and synced positions (YouTube
  sometimes refuses the game's lookups for a while; see
  [If something goes wrong](#if-something-goes-wrong));
- ✅ WASD movement works, also in rooms you host.

> [!NOTE]
> This project is not made by or affiliated with the Match3D Reborn developers.

**On this page:** [Install on Linux](#install-on-linux) ·
[Install on a Mac](#install-on-a-mac) · [What the patcher does](#what-the-patcher-does) ·
[How the fixes work](#how-the-fixes-work) · [After a game update](#after-a-game-update) ·
[If something goes wrong](#if-something-goes-wrong) · [Uninstall](#uninstall) ·
[For advanced users](#for-advanced-users)

## Install on Linux

**You need:** a 64-bit Linux PC, a graphics driver with Vulkan (Mesa for AMD and Intel, or
NVIDIA's own driver; most PCs have one), about 22 GB of free disk space and an internet
connection.

1. **Open a terminal, paste this line and press Enter:**

   ```bash
   curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher && bash m3dr-patcher
   ```

2. **Let the patcher download the game.** It asks first, then downloads Match3D Reborn (about
   9 GB) from the developers' server and unpacks it. That takes a while. If the download stops,
   paste the line again: it goes on where it stopped. If the game's ZIP is already in your
   Downloads folder, the patcher uses that one.

3. **Answer the patcher's questions.** Pressing Enter takes the suggested answer. It asks before
   it installs anything on your system, such as Lutris, and may ask for your password for that.

4. **Play.** At the end the patcher offers to start the game. Later, start **Match3D Reborn**
   from [Lutris](https://lutris.net/), the game library app. The first start installs the
   game's updates, then shows the login. Reborn needs its own account: create it on the game's
   login screen.

> [!TIP]
> Paste the same line again any time: once the game is set up, it checks your setup and offers
> newer fixes. The patcher also keeps itself up to date.

It was tested with game release `reborn-2026.12.04.297` on Ubuntu 26.10. It knows how to install
packages on Ubuntu, Debian, Mint, Pop!_OS, Fedora, Arch, Manjaro, openSUSE, Void and Solus, and
uses the Lutris Flatpak on the Steam Deck (see [Linux distributions](#linux-distributions)).

## Install on a Mac

**Test version.** The game runs on a Mac, but rooms look darker than on Linux, and it stutters,
most of all on Macs with 8 GB of memory.

Open **Terminal** (Applications > Utilities), paste this line and press Enter:

```bash
curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher-macos && bash m3dr-patcher-macos
```

That's the only thing you type. Everything after it happens in Mac windows, and nothing changes
before you click **Set up**. The **[Mac guide](macos/README.md)** walks you through it.

## What the patcher does

It does these steps for you, and asks before each bigger one:

1. **Downloads the newest patch** from this project's releases and checks that it arrived
   intact.
2. **Gets the game** if it isn't on your PC yet: downloads it from the developers' server and
   unpacks it to `~/Games/Match3D-Reborn`.
3. **Installs Lutris** if you don't have it, and the system packages the game needs, for example
   for playing videos.
4. **Installs Wine for this game.** [Wine](https://www.winehq.org/) runs Windows programs on
   Linux. The patcher adds its own copy of Wine 11.23 to Lutris, with the patch's fixes in it.
   Your other Wine versions and games stay as they are.
5. **Creates a Windows folder for the game** (a "Wine prefix", in `~/Games/match3d-reborn-prefix`)
   and puts the patch's files and settings into it.
6. **Offers Microsoft Edge WebView2**, if you want it: with it, Reborn Social and Browse poses
   open inside the game. It's a 295 MB download from Microsoft and takes about 1.3 GB.
7. **Adds Match3D Reborn to Lutris**, ready to start.
8. **Checks everything** and prints a summary: ✓ means fine, **!** is worth a look, ✗ needs
   fixing (the line says how).

It never changes the game's own files, with one exception that it asks about first: a game stuck
on version 303 gets the developers' own fix for that (see
[If something goes wrong](#if-something-goes-wrong)). While you play, the patch also deletes the
temporary files a cut-off TV lookup leaves in the game's hidden `.local` folder, because they stop
every TV.

## How the fixes work

Match3D Reborn is made for Windows. Wine lets Windows programs run on Linux and on a Mac, but with
this game, Wine on its own runs into a few problems. Here is each one, and what the patch does
about it:

| Without the patch | What the patch does |
| --- | --- |
| **The game freezes before its window opens.** | When the game loads its main file, a copy-protection routine in it runs. On current Wine that routine never finishes, and the game waits forever. Older Wine versions (8.1 to 8.3) didn't run it, and the game worked. The patch's version of Wine skips that routine for this one file. |
| **The launcher can't install game updates.** | The game's updater refuses to work from the drive Wine normally uses for your files (Z:). The patcher gives the game folder its own drive letter, and sets a few Windows settings the launcher needs. |
| **TVs stay on "Loading video…"** | The game asks for a Windows 10 video player that Wine doesn't have. While the game runs, the patch switches it to the video player Wine does support. That player can't stream YouTube-style links, so a small helper program downloads each video with [ffmpeg](https://ffmpeg.org/) first and hands the game an ordinary video file. |
| **TVs play sound but no picture.** | The video player passes each frame to the game through shared graphics memory, which Wine can't share. The patch copies each frame across instead. |
| **WASD doesn't move you in rooms you host.** | The game's own movement code doesn't run while you host the room you're in. The patch skips that check. It also ignores Ctrl and Alt keys that Wine forgot to release, which blocked WASD too. |
| **The Reborn Social button does nothing.** | Reborn Social opens inside the game in a Microsoft Edge view (WebView2), which isn't part of Wine. Since 1.3.2 the patch opens Reborn Social in your normal web browser instead; log in there once. **Browse poses** in the pose window needs that view too, and a browser can't stand in for it. Since 1.4.0 the patcher can install WebView2 for the game (it asks; `./m3dr-patcher webview2` does it later), with the Windows setting Wine needs to draw it. Then Reborn Social and Browse poses open inside the game, and the poses you pick play. |
| **Wine uses more memory than it needs.** | Wine loads the game's biggest files completely into memory, about 1 GB. The patch's Wine uses copies laid out so that the system can leave the unused parts on disk. |
| **Mac:** sound stays on the speakers when you plug in headphones. | The patch adds a fixed sound component to the Mac's Wine, which follows the Mac's sound output. |
| **Mac with 8 GB:** the game needs more memory than there is. | The patch loads the room's textures at half size. |

The fixes inside the game happen in memory while it runs: the game's files on disk stay
untouched. Each fix first checks that the game's code is exactly what it expects. If a game
update changed that code, that one fix switches itself off, and the rest of the game keeps
working.

For the technical details, see [docs/how-it-works.md](docs/how-it-works.md), and for the Mac,
[docs/macos.md](docs/macos.md).

## After a game update

The game's launcher updates the game by itself. Most updates don't affect the patch. To make
sure, run the patcher again (paste the install line, or run `./m3dr-patcher` in the game folder,
where the patcher keeps a copy of itself). Look at the part **"Checking the game build against
the patches"**:

- **"tested with this patch"**: all good.
- **"not one the patch was tested with, but the code it patches is unchanged"**: a new game
  build, but the patch should keep working.
- **A ✗ line**: the update changed something a fix needs. That fix switches itself off; the game
  still works without it. Wait for a new patch (the patcher offers it when it's out), or
  [tell us](https://github.com/kinragiez/m3dr-unix-patcher/issues).

The part **"Last game session"** shows what the patch did the last time you played: TVs, WASD,
how many TV links played. On Linux, the part **"YouTube lookups"** looks up one YouTube video the
way a TV does, and says whether YouTube answers.

## If something goes wrong

1. **Run the patcher again** and read the ✗ lines. Most of them say what to do.
2. **Look for your problem here:**

   | Problem | What to do |
   | --- | --- |
   | On the first start, a window says **You must install .NET to run this application**, or the launcher says **Action needed: Choose the game folder or original ZIP** | The game folder has only the game's launcher: the website's **Download for Windows** ZIP has nothing else in it since December 2026. Paste the install line again and let it fix the problems: it downloads the game into that folder. |
   | The game stays on version 303 and never updates | The game still asks the developers' old update server for updates. Paste the install line again and let it fix the problems. After you say yes, it makes the developers' own fix: it changes two lines in the game's `Data/projectchat.client.json` and keeps a copy of the old file. The next start updates the game. |
   | The game freezes before its window appears | Run `./m3dr-patcher update`. Lutris probably isn't using the patch's Wine (`wine-11.23-amd64-m3dr`) for the game any more. |
   | TVs show the link but stay black, or say "video unavailable" | Wait a few seconds: a video starts while it downloads, and live streams (Twitch, YouTube live) play too. A patch older than 1.3.0 starts a video only once it's downloaded, says "video unavailable" when that takes longer than 45 seconds, and plays no live streams: paste the install line again to update it. If no TV ever plays, the patcher's check lists what's missing. |
   | **YouTube** links on TVs say "video unavailable", but Twitch links play | YouTube is refusing the game's video lookups from your internet connection for now: it asks the game to "confirm you're not a bot". That's YouTube's side, not the patch: the game looks links up with its own tool, and players on Windows on the same connection get the same. Some popular videos still play. It usually goes away by itself, but that can take more than a day; restarting your router can help if your internet provider then gives you a new address. On Linux, the patcher's check tests this: run the patcher again and look at the part **"YouTube lookups"**. |
   | A Twitch TV freezes in its first half minute, or later at an ad | Twitch shows its ads at a different picture size, and Wine's video player stops where the size changes. Since 1.3.1 the patch handles Twitch's ads: a TV started during an ad shows it and then switches to the stream by itself, and during an ad break later on the TV keeps its picture and goes on afterwards. With an older patch, put the link on the TV again once the ad is over, or paste the install line again to update it. |
   | **Every** TV says "video unavailable", whatever the link | A TV lookup that was cut off (the game closed during it, or it took longer than 45 seconds) left a folder behind, and the game's launcher won't look up any link while it's there. The patch deletes that folder by itself within a few seconds while the game runs; a patch older than 1.3.0 doesn't, so paste the install line again to update it. To delete it by hand, close the game, open the hidden folder `.local/tv-tools-cache/extract-312` in the game folder (Ctrl+H shows hidden folders in most file managers) and delete the folder whose name starts with `_ME` and ends in `.tmp`. |
   | **Reborn Social** opens in your web browser, or **Browse poses** does nothing | Microsoft Edge WebView2 isn't installed for the game. Close the game, then run `./m3dr-patcher webview2` in the game folder: it downloads WebView2 from Microsoft (295 MB) and installs it (about 1.3 GB). After that both open inside the game. |
   | The launcher's **Play automatically after updating** box never shows a tick | The box works, but Wine couldn't draw its tick, so it looks empty whether it's on or off. Paste the install line again and let it update: the patch adds fonts that have the tick. If it still looks empty, install the DejaVu fonts (`fonts-dejavu-core`, `dejavu-sans-fonts` or `ttf-dejavu`). |
   | The launcher closes with error 0xe0434352 | In Lutris, open the game's Wine options and remove the DLL override for `mscoree`. |
   | The launcher shows a crypto or update error | Run `./m3dr-patcher update`. |
   | "Match3D Reborn is running" during an update | Close the game and its launcher first. |

3. **Still stuck?** Run `./m3dr-patcher report`. It saves the patcher's checks and the game's
   logs in one file in your home folder. [Open an issue](https://github.com/kinragiez/m3dr-unix-patcher/issues)
   and attach it.

> [!WARNING]
> Look through the report before you share it. It can contain your Reborn user name, room names
> and folder names.

## Uninstall

```bash
./m3dr-patcher uninstall
```

It asks about each part separately: the patch, the game's Windows folder, the Lutris entry, the
patcher's Wine and its downloads. The game folder itself is never deleted; remove it yourself if
you want. WebView2, if you installed it, goes with the game's Windows folder.

## For advanced users

<details>
<summary><b>What the patcher does, in technical terms</b></summary>

1. Downloads the newest patch (`m3dr-linux-patch.tar.gz`) from this repository's releases and
   checks its SHA-256.
2. Finds the game: a folder with `Match3D Reborn.exe` and `Data/` next to the patcher, or a ZIP
   of the full game in the current folder or Downloads. ZIPs and folders with only the launcher
   (the website's ZIP since December 2026) don't count. Otherwise it downloads the full game's
   ZIP from `downloads.match3d.top`, with the link it finds in the newest launcher on the
   developers' update server, into Downloads (resumable), and unpacks it into a temporary folder
   next to the target, checking each file's CRC. See
   [docs/how-it-works.md](docs/how-it-works.md#8-getting-the-game).
3. Finds Lutris (native or Flatpak). If neither is installed, it offers to install it with your
   package manager or from Flathub, or to let you install it yourself.
4. Checks for `python3`, `ffmpeg`, the GStreamer plugins for MP4 video, the Linux libraries
   Wine loads (window, fonts, secure downloads, sound), the Vulkan loader and a Vulkan driver
   for each graphics card, and offers to install what's missing.
5. Installs Kron4ek's `wine-11.23-amd64` into Lutris's Wine runners as `wine-11.23-amd64-m3dr`
   (checksum-pinned) and replaces its `ntdll.dll` with the patch's, which can skip one DLL's TLS
   callbacks and maps the game's big DLLs from page-aligned copies (less memory). DXVK 2.6.2 goes
   into Lutris's runtime folder if Lutris doesn't have it.
6. Creates a Wine prefix (default `~/Games/match3d-reborn-prefix`), copies `rebornmf.dll` into it,
   writes the registry settings and maps a drive letter to the game's folder.
7. If you say yes (the default is no), installs Microsoft Edge WebView2 159 into the prefix with
   Microsoft's standalone installer (checksum-pinned), and keeps Microsoft Edge Update from
   running there. See
   [docs/how-it-works.md](docs/how-it-works.md#10-the-reborn-social-button-does-nothing).
8. Adds a **Match3D Reborn** entry to Lutris: `wine-11.23-amd64-m3dr`, DXVK on,
   `WINE_SKIP_TLS_CALLBACKS=GameAssembly.dll`, `WINE_ALIGNED_DLL_CACHE` (the folder for those
   copies) and two .NET environment variables. Lutris's game list is backed up first.
9. Switches a game on version 303 to the developers' current update server after asking
   (see [docs/how-it-works.md](docs/how-it-works.md#9-games-stuck-on-version-303)).
10. Checks the game files against the patch and prints a summary.

</details>

<details>
<summary><b>Linux distributions</b></summary>

The patcher knows the package names for these package managers. On others it tells you what to
install.

| Distribution | Package manager | Notes |
| --- | --- | --- |
| Ubuntu, Debian, Linux Mint, Pop!_OS, Zorin | `apt` | Tested on Ubuntu 26.10. Debian has Lutris in its `contrib` section, which is off by default: the patcher then suggests the Lutris Flatpak. Without `sudo` (Debian installed with a root password), it asks for the root password instead |
| Fedora, Nobara | `dnf` | H.264 video comes from `gstreamer1-plugin-openh264` (Cisco's repository, on by default). Full H.264/AAC video may need [RPM Fusion](https://rpmfusion.org/Configuration) (`ffmpeg`, `gstreamer1-libav`). NVIDIA cards: RPM Fusion's driver |
| Arch, Manjaro, EndeavourOS, CachyOS | `pacman` | If `pacman` can't download a package, update the system first (`sudo pacman -Syu`) |
| openSUSE | `zypper` | Codecs may need the Packman repository |
| Void | `xbps` | |
| Solus | `eopkg` | |
| Fedora Silverblue/Kinoite, Bazzite, SteamOS (Steam Deck) | none (immutable) | Uses the Lutris Flatpak. TVs need `python3` and `ffmpeg` on the host |

The Wine build the patcher installs uses Linux libraries from your system (for the window, fonts,
secure downloads and sound), as your distribution's own Wine package would. Most desktops have
them; the patcher installs the ones that are missing. For each graphics card without a Vulkan
driver it installs Mesa's (on Arch `vulkan-radeon`, `vulkan-intel` or `vulkan-nouveau`). NVIDIA's
own driver it leaves to you, as it differs per distribution; only on Arch it adds the Vulkan part
(`nvidia-utils`) when that's missing.

The Flatpak Lutris works too (`--lutris flatpak`), but it hasn't been tested as much as the
native one.

</details>

<details>
<summary><b>Commands and options</b></summary>

```
m3dr-patcher [command] [options]
```

| Command | What it does |
| --- | --- |
| *(none)* | `install` if Match3D Reborn isn't in Lutris yet, otherwise `check` |
| `install` | sets everything up; downloads the game when it isn't on your PC yet |
| `check` | checks the setup and whether the current game build still matches the patch. Changes nothing |
| `update` | downloads the newest patch and applies it to every Match3D Reborn entry in Lutris, then checks. Asks before it moves an entry to another Wine version. Puts the game into a game folder that has only its launcher, and moves a game stuck on version 303 to the current update server, after asking |
| `webview2` | installs Microsoft Edge WebView2 into each Match3D Reborn entry's Wine prefix (295 MB download, about 1.3 GB), so Reborn Social and Browse poses open inside the game. Asks first |
| `uninstall` | removes what the patcher added, asking about each part. Never touches the game files |
| `report` | collects the check output and logs into `~/m3dr-report-<time>.tar.gz` for a bug report |
| `help` | shows the help |

| Option | Meaning |
| --- | --- |
| `--game-dir DIR` | the Match3D Reborn folder (default: the patcher's folder, then the current folder; without one, `install` looks for the game's ZIP in Downloads or downloads the game) |
| `--prefix DIR` | Wine prefix for a new install (default `~/Games/match3d-reborn-prefix`) |
| `--lutris native\|flatpak` | which Lutris to use (default: whichever is installed) |
| `--patch-dir PATH` | use a local patch folder or `.tar.gz` instead of downloading one |
| `--wine-tarball FILE` | use a local `wine-11.23-amd64.tar.xz` instead of downloading it |
| `--offline` | don't download anything, not even a newer patcher; use what was downloaded before |
| `-y`, `--yes` | answer every question with its default |
| `--version` | print the version |

**The patcher updates itself.** Every run first asks the latest release whether there's a newer
`m3dr-patcher`. It compares checksums, so it downloads the script only when it has changed. A
newer one replaces the file and starts again with the same command; if the file can't be
replaced, the new one is saved in `~/.local/share/m3dr-linux-patcher` and runs from there. A
newer copy, such as a test build, is never replaced by an older release, and a git checkout isn't
touched (it says to `git pull`). `--offline` skips the check; `M3DR_NO_SELF_UPDATE=1` turns it off.
Patchers before 1.2.0 update themselves only when the newest patch brings a newer patcher, and
ask first.

**Smaller textures.** `REBORN_TEXTURE_LIMIT=1` (half size), `2` (quarter) or `3` (an eighth) in
the Lutris entry's environment variables (Configure > System options) makes Unity load the
game's textures smaller. It shrinks rooms' textures, not avatars'. The Mac sets `1` by itself on
Macs with 8 GB.

</details>

<details>
<summary><b>Coming from patch 1.0 (Wine 8.3)</b></summary>

Patch 1.0 ran the game on Wine 8.3, the last Wine where it starts without help. From 1.1 on the
patch uses Wine 11.23 with a patched `ntdll.dll` instead. Run `./m3dr-patcher update`. For an
entry still on Wine 8.3 it asks what to do:

1. **Switch to Wine 11.23 with a new Wine prefix** (the default). The old prefix stays as it is,
   so you can go back by setting the entry's Wine version and prefix back in Lutris. Delete the
   old prefix when you don't need it any more.
2. **Switch to Wine 11.23 and upgrade the current prefix.** Wine 11.23 converts the prefix when it
   first runs there; Wine 8.3 can't use it afterwards.
3. **Stay on Wine 8.3 for now.** The entry gets the new patch, with `ncrypt.dll` as before.

Patch 1.0 also had a bug: it registered `rebornmf.dll` for 32-bit programs only, so the 64-bit
game never loaded it in a prefix the patcher set up (no TV video, no WASD fixes). `check` shows
this as a ✗. Any of the three choices fixes it.

</details>

<details>
<summary><b>Log files and more problems</b></summary>

`check` changes nothing. It reads files, and for the part "YouTube lookups" it runs the game's
own yt-dlp once under the game's Wine, as a TV does, which contacts YouTube; `--offline` leaves
that out. Run it while the game is closed if you want the "last game
session" part to include your latest session.

| Log | Where |
| --- | --- |
| Patch DLL (TV, WASD, textures) | `<prefix>/drive_c/users/<you>/AppData/Local/Temp/rebornmf.log` (Wine 8.3: `<prefix>/drive_c/users/<you>/Temp/rebornmf.log`) |
| TV download helper | `~/.cache/match3d-reborn-tv/helper.log` |
| Launcher | `<game folder>/.local/launcher/launcher.log` |
| Lutris | start Lutris from a terminal with `lutris -d` |

- **The game freezes before its window appears**: the Lutris entry doesn't use
  `wine-11.23-amd64-m3dr`, its `ntdll.dll` was replaced (for example by reinstalling the runner),
  or the environment variable `WINE_SKIP_TLS_CALLBACKS` is missing. `check` says which. Run
  `./m3dr-patcher update`.
- **The launcher shows a crypto or update error**: on an entry still on Wine 8.3, `ncrypt.dll` or
  its DLL override is missing. `./m3dr-patcher update` puts both back, or moves the entry to Wine
  11.23, which doesn't need them.
- **The launcher closes with error 0xe0434352**: the DLL `mscoree` is disabled in the entry's
  Wine options (DLL overrides). The launcher needs it; remove that override.
- **TVs show the link but stay black**: `ffmpeg` or the GStreamer plugins are missing (`check`
  lists them), or the video is a live stream (Twitch, YouTube live) and the patch is older than
  1.3.0, which plays no live streams. A live TV stops for about 3 seconds right after it starts.
  With patch 1.3.0 a Twitch ad shows a grey or garbled picture until the stream comes back, or the
  TV freezes where the ad ends (Twitch's ads come at a different picture size). Since 1.3.1 the
  patch leaves Twitch's ads out.
- **A TV says "video unavailable"** with a long video: the game gives up on a TV after 45 seconds.
  Since 1.3.0 the patch plays a video while it downloads; older patches first download the whole
  video.
- **Every TV says "video unavailable"**, whatever the link: the launcher looks up each TV link
  with the game's own yt-dlp, which unpacks itself into a folder in
  `<game>/.local/tv-tools-cache/extract-312`. Under Wine that folder is called `_ME….tmp`, not
  `_MEI…` as on Windows. When a lookup is cut off, the folder stays, and the launcher refuses every
  later lookup until it's gone. Since 1.3.0 the patch deletes it by itself as soon as no lookup is
  running; with an older patch, delete it while the game is closed.
- **YouTube links say "video unavailable"**, while Twitch links play: the game looks up each
  link with its own `Data/MediaTools/yt-dlp.exe`, without cookies. When YouTube distrusts an
  internet connection, it answers such lookups with "Sign in to confirm you're not a bot"
  (yt-dlp issue [#15865](https://github.com/yt-dlp/yt-dlp/issues/15865)), while a browser on the
  same connection still plays the video. The TV gives up before the patch ever sees the link.
  `check` looks up YouTube's first video, "Me at the zoo", that way and shows YouTube's answer,
  and `report` saves it as `tv-lookup.txt`.
- **"Match3D Reborn is running"** during `update` or `uninstall`: replacing the DLLs while the
  game runs could crash it, so the patcher waits.

</details>

<details>
<summary><b>Other ways to play on a Mac</b></summary>

[docs/macos.md](docs/macos.md) explains the Mac setup and compares the other options:

- **Intel Mac:** Boot Camp with Windows 10 is the safest, then a Windows VM (Parallels Desktop 26
  or VMware Fusion).
- **Apple Silicon:** Parallels Desktop with Windows 11 on ARM, which runs the x64 game through
  emulation, or VMware Fusion.
- **Other Wine-based options** (CrossOver, Whisky, Game Porting Toolkit, Sikarugir) freeze at
  startup as shipped: their Wine lacks the `ntdll.dll` change (`src/ntdll/`).

</details>

<details>
<summary><b>Using Claude Code with this project</b></summary>

[Claude Code](https://claude.com/claude-code) is Anthropic's coding assistant for the terminal. It
can read this repository, run the patcher's checks, read the logs and explain what went wrong. It
can also update the patch after a game update changes the code the patch relies on.
[CLAUDE.md](CLAUDE.md) tells it how the project is laid out and what to keep in sync.

**Install it** (see the [setup guide](https://code.claude.com/docs/en/setup) for
other options):

```bash
curl -fsSL https://claude.ai/install.sh | bash
```

**Start it in a copy of this repository:**

```bash
git clone https://github.com/kinragiez/m3dr-unix-patcher.git
```

```bash
cd m3dr-unix-patcher && claude
```

Claude Code asks before it runs commands or changes files. Example requests:

- *"Run `./m3dr-patcher check --game-dir ~/Games/Match3D-Reborn` and explain any ✗ lines."*
- *"TVs stay black in Match3D Reborn. Read my rebornmf.log and the TV helper log and tell me why."*
- *"The game updated and check says the WASD host check isn't where expected. Find the new
  location in Match3D.Native.dll and update wasd.c and tools/m3dr_tool.py."*
- *"Build the patch with tools/build.sh and test it with `--patch-dir build/m3dr-linux-patch`."*
- *"On my Mac: run `bash macos/m3dr-patcher-macos check --no-gui`, read the logs it names and
  tell me why the game doesn't start."* (`--no-gui` keeps the patcher's questions in the
  terminal, where Claude Code sees them.)

Logs and reports can contain your Reborn user name and local folder names. Claude Code reads them
on your computer, but check what you paste into issues or share elsewhere.

</details>

<details>
<summary><b>Building the patch</b></summary>

You need the MinGW-w64 cross compiler, version 12 or newer (`gcc-mingw-w64-x86-64` on
Debian/Ubuntu, `mingw64-gcc` on Fedora, `mingw-w64-gcc` on Arch), Python 3, and for `ntdll.dll`
and `mmdevapi.dll` also `gcc`, `make`, `bison`, `flex`, `patch` and `curl`. Ubuntu 24.04's
MinGW-w64 11 is too old: it lacks `mfmediaengine.h`.

```bash
sh tools/build.sh
```

This downloads the Wine 11.23 source (about 47 MB, checksum-pinned in `manifest.json`) into
`cache/`, applies the diffs in `src/ntdll/` and `src/mmdevapi/` and builds only the 64-bit
`ntdll.dll` and `mmdevapi.dll` from it. `WINE_SOURCE=FILE` uses a source tarball you already
have. It also builds `rebornmf.dll` and `ncrypt.dll` (with no build timestamps, so the same
sources and compiler give the same bytes) and writes `dist/`: `m3dr-linux-patch.tar.gz`, its
`.sha256`, `m3dr-patcher` and `m3dr-patcher-macos`, the files of a release. To test a local build
without publishing it:

```bash
./m3dr-patcher check --patch-dir build/m3dr-linux-patch
```

Releases are built by GitHub Actions when a `v*` tag is pushed (see
`.github/workflows/build.yml`). The tag must match `PATCHER_VERSION` in `m3dr-patcher`.

</details>

<details>
<summary><b>Repository layout</b></summary>

| Path | What |
| --- | --- |
| `m3dr-patcher` | the patcher (bash) |
| `tools/m3dr_tool.py` | its helper: Lutris database and config, game-file checks, registry file, log summary, finding, downloading and unpacking the game, the update server switch (Python standard library only) |
| `tools/build.sh` | builds the DLLs and the patch archive |
| `manifest.json` | Wine, Wine source and DXVK downloads with checksums, and the game builds the patch was tested with |
| `src/rebornmf/` | `rebornmf.dll`: TV backend switch, http/HLS, picture bridge, seeking, clearing what cut-off TV lookups leave, WASD fixes, texture size. `tests/` has small Windows test programs |
| `src/ntdll/` | the changes to Wine 11.23's `ntdll`: skip `GameAssembly.dll`'s TLS callbacks, map big DLLs from page-aligned copies (LGPL-2.1-or-later, see `COPYING.LIB`) |
| `src/mmdevapi/` | the change to Wine 11.23's `mmdevapi` that follows the default sound output when it changes, for the Mac (LGPL-2.1-or-later, see `COPYING.LIB`) |
| `src/ncrypt/` | `ncrypt.dll`: Wine 11.23's ncrypt as a native DLL, only for entries still on Wine 8.3 (LGPL-2.1-or-later, see `COPYING.LIB`) |
| `tv/reborn_tv_helper.py` | the TV download helper (ffmpeg remux to MP4) |
| `macos/` | `m3dr-patcher-macos`, the Mac patcher (test version), and its guide |
| `docs/` | how it works, and the Mac setup and other Mac options |

</details>

## License

`src/ncrypt/main.c` and `src/ncrypt/ncrypt.spec` come from Wine and are under the GNU LGPL 2.1 or
later ([src/ncrypt/COPYING.LIB](src/ncrypt/COPYING.LIB)). So are the patched `ntdll.dll` and
`mmdevapi.dll`: they're built from the Wine 11.23 source with the changes in
[src/ntdll/](src/ntdll/) ([src/ntdll/COPYING.LIB](src/ntdll/COPYING.LIB)) and
[src/mmdevapi/follow-default-device.diff](src/mmdevapi/follow-default-device.diff)
([src/mmdevapi/COPYING.LIB](src/mmdevapi/COPYING.LIB)). The rest of the repository doesn't have a
license yet.
