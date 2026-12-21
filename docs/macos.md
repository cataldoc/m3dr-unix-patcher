# Match3D Reborn on macOS

December 2026. There is a Mac patcher, [`macos/m3dr-patcher-macos`](../macos/m3dr-patcher-macos),
but it's a **test version**. Its first test, on an Apple Silicon Mac (A18 Pro), got the game
running: it logs in and rooms load, but their lighting is darker than on Linux and the game
stutters. This page explains what the patcher does and why, and the other ways to play on a Mac.
Each claim is marked as *verified* (checked in the files named, or backed by a source listed at
the end), *verified on Linux*, *tested on a Mac*, or *expected* (our reasoning).

## Summary

The game freezes at startup on almost every Wine. WineHQ bug 57162 (3DXChat, same anti-tamper)
reports that the game fails on Wine 7.0, 7.0.2 and 7.22, hangs on 8.4 and 9.17, and works only on
8.3 *(verified)*. The Wine source explains why. Commit `a30a5287` (first in Wine 8.1) inverted a
check in `MODULE_InitDLL`, so Wine 8.1, 8.2 and 8.3 skipped every DLL TLS callback, the
anti-tamper's included. Commit `1833887` (Wine 8.4, bug 54539) fixed that *(verified)*. Every
packaged Wine for macOS is outside 8.1–8.3, so all of them freeze as shipped.

The Linux patch runs the game on Wine 11.23 with an `ntdll.dll` that skips only
`GameAssembly.dll`'s TLS callbacks (`src/ntdll/`) *(verified on Linux, in game)*. The Mac patcher
puts that same `ntdll.dll` into the WineHQ build of Wine 11.23 for macOS. It has the same 1,481
exports and the same system call numbers as that build's own `ntdll.dll` *(verified)*, so it
should fit. It does: with it, the game starts and runs under macOS and Rosetta 2 *(tested on a
Mac)*.

| Route | Intel Mac | Apple Silicon | Expected result |
|---|---|---|---|
| **Mac patcher** (Wine 11.23, patched `ntdll.dll` and `mmdevapi.dll`, DXVK-macOS) | yes | yes (Rosetta 2) | Runs *(tested on Apple Silicon)*. Lighting darker than on Linux, stutters; up to patch 1.1.0 no TV picture (see [Known limits](#known-limits)) |
| Boot Camp + Windows 10/11 | yes | no | Works. One 3DXChat user report; the safest option on Intel |
| Parallels Desktop (Windows VM) | PD 26 only | PD 27, Windows 11 ARM | Expected to work. DX 11.1 virtual GPU. Untested |
| VMware Fusion (Windows VM) | yes | yes, Windows 11 ARM | Expected to work. DX11. Untested |
| CrossOver 26.x (current) | yes (last version for Intel) | yes | Freezes (TLS callback) |
| CrossOver 23.x | yes | yes | Freezes (Wine 7.x–8.0 fail too) |
| CrossOver 27 (due early 2027) | no | yes | Freezes unless CodeWeavers changes the loader |
| Whisky (archived 2025) | no | yes | Freezes (CrossOver 22.1.1, Wine 7.7) |
| Apple Game Porting Toolkit / D3DMetal | no | yes | Freezes (CrossOver 22.1.1, Wine 7.7) |
| Sikarugir (ex Kegworks / Wineskin) | yes | yes | Freezes with stock engines (≤ Wine 9.0, 10.0, 11.0) |
| UTM / VirtualBox | no | no | No usable D3D11 acceleration |

## The Mac patcher (test version)

### Get it and run it

You need macOS 10.15 or newer (11 or newer is better for MoltenVK), an Intel Mac or an Apple
Silicon Mac with Rosetta 2, about 21 GB of free space and an internet connection. Open Terminal,
paste this line and press Enter:

```bash
curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher-macos && bash m3dr-patcher-macos
```

From there it asks everything in Mac windows (since Mac patcher 1.2.0; 1.1.0 asked in Terminal). The
first one lists what it will add to the Mac and what's there already, with the disk space needed;
nothing changes before you click **Set up**. It then downloads the game itself (9 GB) from the
developers' server, after a window asking **Download** or **I have it already…** (since Mac patcher
1.3.0; before, it opened the game's website, whose **Download for Windows** ZIP now holds only the
launcher). The patcher downloads the newest patch from this repository's releases (patch 1.1.0 or
newer: patch 1.0 has no files for Wine 11). The last window offers to start the game. Later, start
it from the app **Match3D Reborn**, and check, update, report or remove the setup with the app
**Match3D Reborn Setup** (both in `~/Applications`, found by Launchpad and Spotlight).
[macos/README.md](../macos/README.md) is the guide: what your Mac needs, what to look at, and what
to send back.

Terminal is needed once because of Gatekeeper: an app downloaded from the web must be notarized
by Apple (a paid developer account), or the user has to allow it in System Settings > Privacy &
Security first. `curl` doesn't mark its downloads as quarantined, and the apps the patcher writes
on the Mac aren't either *(expected)*.

### What it does

1. Checks the macOS version and, on Apple Silicon, Rosetta 2, and shows what it will add (Rosetta
   2, Python, Wine, DXVK, ffmpeg, the patch, the prefix, the apps, the game), what the Mac has
   already, and the free disk space. It goes on only after **Set up**. Then it offers to install
   Rosetta 2 (`softwareupdate --install-rosetta --agree-to-license` through macOS's password
   window; installing it agrees to Apple's license for it).
2. Checks for python3. macOS has none until Apple's Command Line Tools are installed (before
   that, `/usr/bin/python3` only opens their installer), and that installer's window didn't open
   on the test Mac *(tested on a Mac)*. So the patcher downloads a private Python 3.13
   (python-build-standalone, 25 MB, checksum-pinned, arm64 or x86_64) into its own folder: no
   installer, no password. It also takes Homebrew's, python.org's or Apple's python3, and offers
   Apple's installer if the download fails.
3. Finds the game: the full game's ZIP in Downloads, or the folder Safari unpacked it into
   (`m3dr_tool.py find-game`; a ZIP or folder with only the launcher doesn't count). If there's
   none, it offers to download the full game's ZIP (9 GB) from the developers' server into
   Downloads, resumable, under `caffeinate -i`; the user can also pick a ZIP or
   `Match3D Reborn.exe`. It unpacks the ZIP to `~/Games/Match3D-Reborn` and offers to delete the
   ZIP. A game folder with only the launcher in it gets the game the same way, from `check` and
   `update`. See [how-it-works.md](how-it-works.md#8-getting-the-game). Before 1.3.0 it opened
   the website and waited for the download.
4. Downloads Gcenx's `wine-devel-11.23-macos-x64.tar.xz` (226 MB, checksum-pinned) and keeps only
   `Wine Devel.app/Contents/Resources/wine`. That folder is self-contained (its libraries are
   found relative to it), and a plain folder doesn't register itself as an app for `.exe` files.
   The patch's `ntdll.dll` and `mmdevapi.dll` replace the ones in it (see
   [Sound output](#sound-output) for the second), and GStreamer's `applemedia` and `vulkan`
   plugins are moved aside: `applemedia` loads GStreamer's own, older MoltenVK, so the game ran
   with two MoltenVK builds *(seen on a Mac)*. libav decodes video instead, as on Linux.
5. Downloads DXVK-macOS 1.10.3 (checksum-pinned).
6. If the Mac has no ffmpeg (TVs need it to play links; nothing else does), downloads a private
   ffmpeg 9.1: Martin Riedl's static build (ffmpeg.martin-riedl.de), signed,
   checksum-pinned, arm64 or x86_64. It needs macOS 12; on older macOS the patcher offers
   Homebrew's.
7. Creates the Wine prefix `~/Games/match3d-reborn-prefix`, copies `rebornmf.dll` and DXVK's
   `d3d11.dll` and `d3d10core.dll` into it, imports the same registry settings as on Linux
   (`m3dr_tool.py reg-file`, 64-bit view) and maps a drive letter to the game's folder.
8. Writes a launcher script, the app **Match3D Reborn** and the app **Match3D Reborn Setup**, and
   runs the same checks as `m3dr-patcher check`. The game app is a shell script that becomes the
   launcher (`exec`), so it runs as long as the game's launcher does. Up to 1.1.0 it started the
   launcher in the background and quit, and the game never opened from it *(seen on a Mac)*,
   most likely because macOS ends what an app leaves running when it quits. The Setup app runs the patcher in windows: check
   (it also asks GitHub whether there's a newer patch), start, report, remove. Like every run of
   the patcher, it first updates the patcher itself to the newest release.

Questions and progress come as Mac dialogs through `osascript`; `--no-gui` asks in Terminal
instead. Commands: `install`, `run`, `check`, `update`, `renderer`, `uninstall`, `report` (see
`bash m3dr-patcher-macos help`). It never changes the game folder (except for the switch of a
game stuck on version 303 to the current update server, after asking, as on Linux: see
[how-it-works.md](how-it-works.md#9-games-stuck-on-version-303); and the DLL deleting what a
cut-off TV lookup leaves in `.local`: [how-it-works.md](how-it-works.md#4-tvs-never-play)), and it
doesn't change a file in the prefix while the game runs: it checks the lock the prefix's
wineserver holds in `/tmp/.wine-<uid>/server-<device>-<inode>/`, because macOS has no `/proc` to
look for the game's processes.

### What it writes where

| What | Where |
| --- | --- |
| Wine 11.23 with the patched `ntdll.dll` and `mmdevapi.dll` | `~/Library/Application Support/m3dr-unix-patcher/wine-11.23-m3dr/` |
| DXVK-macOS | `~/Library/Application Support/m3dr-unix-patcher/dxvk-macos-1.10.3-async/` |
| Patch files, TV helper, settings (`config`), launcher | `~/Library/Application Support/m3dr-unix-patcher/` |
| Logs (Wine's output, DXVK) | `~/Library/Application Support/m3dr-unix-patcher/logs/` |
| Private Python (only if the Mac had no python3) | `~/Library/Application Support/m3dr-unix-patcher/python/` |
| Private ffmpeg (only if the Mac had none) | `~/Library/Application Support/m3dr-unix-patcher/ffmpeg/` |
| The patcher's copy, which the Setup app updates and runs | `~/Library/Application Support/m3dr-unix-patcher/m3dr-patcher-macos` (its output: `logs/setup.log`) |
| DXVK settings (rewritten on install and update) | `~/Library/Application Support/m3dr-unix-patcher/dxvk-macos.conf` |
| Your own settings for the game | `~/Library/Application Support/m3dr-unix-patcher/extra-env`, one `NAME=value` per line; they override the launcher's |
| Wine prefix | `~/Games/match3d-reborn-prefix/` by default |
| Page-aligned copies of the game's big DLLs (about 850 MB) | `<prefix>/drive_c/ProgramData/m3dr-dll-cache/`, made at the game's first start |
| Apps | `~/Applications/Match3D Reborn.app` and `~/Applications/Match3D Reborn Setup.app` |
| Patch DLL log | `<prefix>/drive_c/users/<you>/AppData/Local/Temp/rebornmf.log` |
| TV download helper log and cache | `~/.cache/match3d-reborn-tv/` |

### How the game is started

The launcher runs Wine on `Match3D Reborn.exe` with:

- `WINE_SKIP_TLS_CALLBACKS=GameAssembly.dll`: the patched `ntdll.dll` skips that DLL's TLS
  callbacks. Without it the game freezes as on stock Wine.
- `WINE_ALIGNED_DLL_CACHE=C:/ProgramData/m3dr-dll-cache`: the patched `ntdll.dll` maps the game's
  big DLLs from page-aligned copies in that folder of the prefix, instead of reading each one into
  memory (see [how it works](how-it-works.md#6-wine-holds-a-private-copy-of-every-big-dll)). Since patch
  1.2.0. `WINE_ALIGNED_DLL_CACHE=` in `extra-env` turns it off.
- `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1` and `DOTNET_EnableWriteXorExecute=0`, as on Linux.
- `REBORN_TEXTURE_LIMIT=1` on Macs with 8 GB or less (`sysctl hw.memsize`): textures at half size
  (see [how it works](how-it-works.md#7-textures-take-more-memory-than-a-small-mac-has)). Since patch
  1.2.0.
- `VK_ICD_FILENAMES` and `VK_DRIVER_FILES` pointing at the MoltenVK that comes with Wine, and
  `MVK_CONFIG_RESUME_LOST_DEVICE=1`.
- For DXVK: `DXVK_ASYNC=0`, `DXVK_CONFIG_FILE` pointing at `dxvk-macos.conf`, and MoltenVK
  settings. See [Lighting](#lighting).
- `PATH` with Homebrew's folders and `REBORN_TV_FFMPEG`, because apps started from the Dock don't
  get Homebrew in `PATH`.
- DLL overrides for the renderer. `bash m3dr-patcher-macos renderer NAME` switches it for the next
  start:

| Renderer | How the game draws | Overrides |
| --- | --- | --- |
| `dxvk` (default) | DXVK-macOS: Direct3D 11 on Vulkan, Vulkan on Metal (MoltenVK) | `d3d11,d3d10core=n,b` |
| `wined3d` | Wine's own Direct3D on OpenGL. Doesn't work: the game stops with a graphics error (macOS has only OpenGL 4.1) *(tested on a Mac)* | `d3d11,d3d10core,dxgi=b` |
| `wined3d-vulkan` | Wine's own Direct3D on Vulkan (MoltenVK) | the same, plus `WINE_D3D_CONFIG=renderer=vulkan` |

With DXVK-macOS, `dxgi.dll` stays Wine's own. Its release notes say d3d9 and dxgi were removed
"as they shouldn't be used on macOS". DXVK's `d3d11.dll` implements `IWineDXGISwapChainFactory`,
the interface Wine's `dxgi.dll` uses to create swap chains for another `d3d11.dll` *(verified in
the DLL)*.

### Known limits

- **TV picture.** AVPro Video shares each frame through a texture locked with `IDXGIKeyedMutex`,
  and `rebornmf.dll`'s picture bridge uses that lock's calls as its signal. DXVK-macOS 1.10.3
  doesn't implement `IDXGIKeyedMutex` (its `d3d11.dll` doesn't contain the interface's ID)
  *(verified)*, so up to patch 1.1.0 the bridge didn't install, and TVs played sound without a
  picture *(seen on a Mac)*. Patch 1.2.0 supplies the lock: where `d3d11.dll`
  has none, the bridge hooks the texture's `QueryInterface` and hands out its own keyed mutex,
  whose calls only signal the bridge, and bridges every shared texture. Tested on Linux with
  DXVK-macOS's `d3d11.dll` and a program that shares video frames the way AVPro does. On a Mac
  the login video moves and TVs show their picture *(tested on a Mac)*.
- **DXMT** (Direct3D 11 straight on Metal) **doesn't work with this Wine build.** Its
  `winemetal.so` looks up `macdrv_functions`, `macdrv_view_create_metal_view` and other
  `winemac.so` functions with `dlsym`, and Gcenx's `winemac.so` exports only
  `__wine_unix_call_funcs` and `__wine_unix_call_wow64_funcs` *(verified)*. Sikarugir's Wine
  engines may export them, but their Wine versions need their own `ntdll.dll` build.
- **Lighting is darker than on Linux**, and the game **stutters** on the test Mac (A18 Pro).
  See [Lighting](#lighting).
- **Memory**: on the 8 GB test Mac the game process uses 7 to 9 GB, and in a room with 16
  avatars macOS kept 4.8 GB of it compressed or swapped out, so the game waits for memory
  *(seen on a Mac)*. Most of that is the game's own data. Wine used to add about 1 GB of private
  copies of the game's big DLLs; patch 1.2.0 maps them from page-aligned
  copies on disk instead. The launcher shrank from 1021 to 653 MB and the game's DLLs stay
  mostly on disk, but the stutter remained *(tested on a Mac)*. Half-size textures (on 8 GB Macs,
  patch 1.2.0) shrink the room's textures but not the avatars', and didn't stop it either *(tested
  on a Mac)*. Quitting other apps, browsers above all, frees more.
- **The first start is slow**: Rosetta translates Wine, and DXVK compiles shaders.
- **Sound and headphones**: with Wine's own `mmdevapi.dll`, the game's sound stayed on the speakers
  when headphones were plugged in or connected while it ran *(seen on a Mac)*. The patch's
  `mmdevapi.dll` fixes that *(tested on a Mac)*; see [Sound output](#sound-output).
- **Seeking** needs no hook: Wine 11 seeks TV videos by itself *(verified on Linux)*.
- **Rosetta 2**: Apple says macOS 27 is the last version with full Rosetta (see below).

### Lighting

On the first Mac test (Apple A18 Pro, Metal 4), rooms were almost black apart from a few lights,
whatever the game's graphics settings. Characters and the interface were lit normally. Neither
DXVK nor MoltenVK logged failed shaders or textures, and wined3d doesn't run the game at all
*(tested on a Mac)*. These settings together brought back most of the lighting, so the launcher
sets them *(tested on a Mac)*:

| Setting | Where | What it does |
| --- | --- | --- |
| `d3d11.zeroInitWorkgroupMemory = True` | `dxvk-macos.conf` | clears compute shaders' shared memory, which Metal leaves as it was |
| `d3d11.forceTgsmBarriers = True` | `dxvk-macos.conf` | synchronises every access to that memory |
| `d3d11.relaxedBarriers = False` | `dxvk-macos.conf` | keeps all of DXVK's barriers (the default, stated) |
| `d3d11.constantBufferRangeCheck = True` | `dxvk-macos.conf` | reads past a constant buffer's end return 0, as in Direct3D; Metal has no buffer robustness |
| `d3d11.enableRtOutputNanFixup = True` | `dxvk-macos.conf` | invalid colour values (NaN) don't reach the image |
| `MVK_CONFIG_USE_MTLHEAP=0` | launcher | no MTLHeaps, so Metal makes later work wait for earlier writes by itself |
| `MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1` | launcher | submits work in order |
| `MVK_CONFIG_FAST_MATH_ENABLED=0` | launcher | precise shader maths |
| `MVK_CONFIG_LOG_LEVEL=1` | launcher | errors only: descriptor-pool warnings came 800,000 times a session |
| `DXVK_ASYNC=0` | launcher | with async on, objects are left out until their shaders are compiled |

Which of them matter hasn't been narrowed down. Turning off Metal argument buffers
(`MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0`) made it darker. The room is still darker than on
Linux *(open)*. Together with Rosetta and three translation layers (DXVK, MoltenVK, Metal), the
settings cost speed: the game stutters, more while new shaders compile. Lower graphics settings
help; `DXVK_ASYNC=1` in `extra-env` stutters less but leaves objects out at first.

### Sound output

Windows programs get their sound devices from Wine's `mmdevapi.dll`, which asks the platform's
driver (`winecoreaudio` on a Mac). Wine lists the devices once, when a program first uses sound,
and the macOS driver opens each stream on one CoreAudio device and reports no changes. So the game
kept the output that was the Mac's default when it started: headphones plugged in or connected
later stayed silent *(seen on a Mac)*. On Linux, Wine's PulseAudio driver plays to "the default
device", which PulseAudio or PipeWire moves by itself.

`src/mmdevapi/follow-default-device.diff` changes Wine 11.23's `mmdevapi`: while a program is
registered for device notifications (the game's audio engine is: its `UnityPlayer.dll` implements
`IMMNotificationClient`), Wine asks the driver for its devices once a second. When they change, it
updates the device list and the default, and sends `OnDeviceStateChanged` and
`OnDefaultDeviceChanged`, as Windows does. The game then reopens its sound on the new default. A
device chosen in winecfg still wins. Tested on Linux with a faked device list: notifications
arrive for each change, the default is already the new one inside the callback, and a stream opens
on it *(tested on Linux)*. On the test Mac, the game's sound now moves to wired and wireless
headphones connected while it runs *(tested on a Mac)*.

## Other routes

### Boot Camp (Intel only)

Real Windows on the Mac, so none of the fixes are needed: the anti-tamper, the shared textures
and AVPro's WinRT video backend behave as on a Windows PC. Apple supports Windows 10 only; Windows
11 needs a TPM workaround, and Windows 10 is out of mainstream support. A CodeWeavers forum user
ran 3DXChat on Windows 10 through Boot Camp "with no performance issues" *(verified, 3DXChat)*.

### Parallels Desktop / VMware Fusion (Windows VM)

- **Apple Silicon:** Windows 11 ARM runs x64 programs through Microsoft's emulator. Parallels
  states 3D support "at the level of DirectX 11.1" and warns that some recent AAA games won't start
  *(verified)*. Parallels Desktop 27 runs on Apple Silicon only. VMware Fusion advertises DirectX
  11 for Windows 11 on Arm guests *(verified)*. The game needs DX11 with Shader Model 5.0
  (3DXChat's requirement), which is within those limits.
- **Intel:** Parallels Desktop 26 (the last version for Intel) or VMware Fusion with Windows 10/11
  x64.
- The anti-tamper sees the real Windows kernel, so it should behave *(expected)*. Nobody has
  reported 3DXChat or Match3D Reborn under x64 emulation on Windows ARM *(not found)*. A
  CodeWeavers forum user found VirtualBox very slow *(verified, 3DXChat)*.

### CrossOver (CodeWeavers, paid)

| Version | Wine base | Mac support |
|---|---|---|
| 22.1 | 7.7 | Intel + Apple Silicon |
| 23.x | 8.0.1 | Intel + Apple Silicon; D3DMetal added in 23.5 |
| 24.x | 9.0 | Intel + Apple Silicon |
| 25.x | 10.0 | adds DXMT and D3DMetal 2.1 |
| 26.x (current, 26.3.0) | 11.0 | Intel + Apple Silicon; D3DMetal 3.0, DXMT 0.72 |
| 27 (preview, release expected early 2027) | not published | Apple Silicon + macOS 14 or newer only, 64-bit bottles only, native ARM64 builds |

None of these use Wine 8.1–8.3, so all are expected to freeze. Wine 8.0 has the same check as 7.x,
which bug 57162 shows failing. CodeWeavers lists 3DXChat as "Unrated" on Mac *(verified)*. A
patched `ntdll.dll` would have to be built from CrossOver's own sources, and editing the signed app
might trip Gatekeeper *(open)*.

### Whisky, Game Porting Toolkit, Sikarugir

- **Whisky** is archived (April 2025). It used CrossOver 22.1.1 (Wine 7.7) plus GPTK, Apple
  Silicon and macOS 14+ only *(verified)*. Expected to freeze.
- **Apple's Game Porting Toolkit** is built from the CrossOver 22.1.1 sources (Wine 7.7), Gcenx's
  binary releases too (3.0-3, March 2026) *(verified)*. D3DMetal is closed source and ships only
  inside CrossOver, GPTK and Sikarugir. Expected to freeze.
- **Sikarugir** (formerly Kegworks, successor of Wineskin) makes app wrappers. It requires macOS
  14.6+ and Rosetta 2 on Apple Silicon, offers DXMT, DXVK and D3DMetal, and its engines are
  CrossOver 19.0.2–24.0.7 (≤ Wine 9.0), Sikarugir 10.0 and 11.0 *(verified)*. All expected to
  freeze as shipped. A wrapper is a plain folder, so it could hold a custom engine with a patched
  `ntdll.dll`.

### Wine builds for macOS

- Gcenx publishes the official WineHQ macOS builds. They're x86_64 and run under Rosetta 2 on
  Apple Silicon. The releases page holds only 11.x builds; no 8.x build is published there or on
  dl.winehq.org, which stops at 5.7 *(verified)*.
- The wine-devel build is upstream Wine plus one win32u Vulkan patch *(verified)*, so a
  `ntdll.dll` built from upstream sources fits. It needs macOS 10.15 or newer and bundles MoltenVK,
  the Vulkan loader, GStreamer (with the libav, isomp4, playback and applemedia plugins) and Wine
  Mono *(verified in the 11.23 archive)*. Nothing else needs installing for videos. Its
  `applemedia` plugin links GStreamer's own, older MoltenVK, so the game ended up with two
  MoltenVK builds loaded; the patcher disables `applemedia` and `vulkan`, and libav decodes
  instead *(seen on a Mac)*.
- Homebrew disabled the `wine-stable`, `wine@devel` and `wine@staging` casks on 2026-09-01
  because they fail the Gatekeeper check *(verified)*. Downloads made with `curl` aren't
  quarantined; a browser download needs `xattr -dr com.apple.quarantine`.
- **Self-built Wine 8.3** would start the game without a patched `ntdll.dll`. Current Xcode needs
  at least the "Fix macOS build errors with Xcode 16" backport (Wine MR 5871) *(verified that the
  fix exists; expected that 8.3 needs it)*. Not needed now that Wine 11.23 has a route.

### D3D11 options on macOS

| Backend | Intel | Apple Silicon | Notes |
|---|---|---|---|
| DXVK-macOS 1.10.3 (Gcenx fork) + MoltenVK | yes | yes | What the Mac patcher uses. Pinned at 1.10.3: DXVK 2.x needs Vulkan features MoltenVK lacks (geometry shaders, transform feedback). No `IDXGIKeyedMutex` (the picture bridge supplies its own). Regressions with Wine ≥ 10.7 / MoltenVK 1.3 on some GPUs (bug 58265) |
| DXMT (Metal) | experimental: AMD 5000/6000, UHD 630, Iris Plus | yes | Needs macOS 14+ and `winemac.so` functions that Gcenx's build doesn't export (see above) |
| D3DMetal (Apple) | no | yes | Only inside CrossOver, GPTK and Sikarugir, whose Wine freezes |
| wined3d (OpenGL) | no | no | macOS stops at OpenGL 4.1, below full feature level 11; the game stops with a graphics error *(tested on Apple Silicon)*. The patcher's `renderer wined3d` |
| wined3d (Vulkan) | yes | yes | Through MoltenVK. The patcher's `renderer wined3d-vulkan` |
| KosmicKrisp (Mesa Vulkan on Metal 4) | no | macOS 26+ | Vulkan 1.3/1.4 conformant. No reports of DXVK 2.x on it yet *(open)* |

### Rosetta 2 and the Intel cutoff

All Wine options above run x86_64 Wine through Rosetta 2 on Apple Silicon; CrossOver 27's ARM64
build is the exception. Apple: "macOS 27: Final release to support Rosetta". After that only "older,
unmaintained gaming titles that rely on Intel-based frameworks" keep it *(verified)*. Whether
x86_64 Wine qualifies is unclear. macOS 26 Tahoe is the last macOS for Intel Macs. CrossOver 27 and
Parallels 27 have dropped Intel *(verified)*.

## What carries over from Linux

| Linux fix | Mac patcher | Windows VM / Boot Camp |
|---|---|---|
| Patched `ntdll.dll` (Wine 11.23 + `src/ntdll/`, `WINE_SKIP_TLS_CALLBACKS=GameAssembly.dll`, `WINE_ALIGNED_DLL_CACHE`) | the same file in Gcenx's Wine 11.23 (same exports and system call numbers) | not needed |
| (Linux doesn't use it) | patched `mmdevapi.dll` (Wine 11.23 + `src/mmdevapi/`): sound follows the Mac's output | not needed |
| `ncrypt.dll` (only for Wine 8.3) | not needed: Wine 11.23 has what it added *(verified on Linux)* | not needed |
| `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1`, `DOTNET_EnableWriteXorExecute=0` | set by the launcher | not needed |
| Launcher reports Windows 8.1 | the same registry setting | not needed |
| Fonts added to Tahoma's font link (the launcher's checkbox tick) | the same registry setting; Wine takes the tick from Apple Symbols or Arial Unicode MS *(not tested on a Mac)* | not needed |
| Game folder on a drive letter other than Z: | the same `dosdevices` link | not needed |
| DXVK 2.6.2 | DXVK-macOS 1.10.3 instead | not needed |
| `rebornmf.dll` WinRT→MF switch for AVPro, WASD fixes | the same DLL (in-memory patches, Windows code) | not needed |
| `rebornmf.dll` picture bridge | the same, with its own keyed mutex (DXVK-macOS has none), since patch 1.2.0 | not needed |
| MediaFoundation playback through GStreamer | GStreamer comes with Gcenx's Wine | not needed |
| ffmpeg/python TV download helper | the same script, with the patcher's private ffmpeg and Python (or the Mac's own) | not needed |
| `rebornmf.dll` Reborn Social in the browser, Browse poses downloads | the same DLL; Reborn Social opens in the Mac's browser | not needed |
| Microsoft Edge WebView2 (`m3dr-patcher webview2`: Reborn Social and Browse poses inside the game) | offered (`bash m3dr-patcher-macos webview2`, the Setup app's menu; a new install asks, default no), with the same pinned installer and settings. Wine for macOS can't show WebView2 inside or over the game window, so `rebornmf.dll` (patch 1.4.1) draws Edge's page in the game from pictures Edge sends through WebView2's DevTools channel ([how-it-works.md](how-it-works.md#10-the-reborn-social-button-does-nothing)); without that, a Mac showed invisible views that took every click, and Edge's window floated over the game stayed behind a full-screen game. Works on the test Mac (build 367). Not released yet | WebView2 comes with Windows |

## Doing it by hand

What the Mac patcher does, for a Wine setup of your own (paths as in the Gcenx archive):

1. Apple Silicon: `softwareupdate --install-rosetta --agree-to-license`.
2. Unpack `wine-devel-11.23-macos-x64.tar.xz` and use `Wine Devel.app/Contents/Resources/wine`.
   Replace `lib/wine/x86_64-windows/ntdll.dll` and `mmdevapi.dll` in it with the patch's
   `dlls/ntdll.dll` and `dlls/mmdevapi.dll`. The Wine versions must match exactly; use wine-devel,
   not wine-staging, which changes `ntdll`.
3. Create the prefix with Wine Mono and Gecko off:
   `WINEPREFIX=~/m3dr WINEDLLOVERRIDES="mscoree,mshtml=" wine wineboot -u`. Link the folder that
   holds the game as a drive: `ln -s ~/Games "$WINEPREFIX/dosdevices/m:"`.
4. Copy DXVK-macOS's `x64/d3d11.dll` and `x64/d3d10core.dll` into the prefix's `system32`.
5. Copy the patch's `rebornmf.dll` into `system32`. Write the registry file with
   `python3 tools/m3dr_tool.py reg-file --out FILE --helper 'Z:\path\to\python3 "/path/to/reborn_tv_helper.py"'`
   and import it with `wine reg import FILE /reg:64`.
6. Start the game from its folder with `WINE_SKIP_TLS_CALLBACKS=GameAssembly.dll
   DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 DOTNET_EnableWriteXorExecute=0
   WINEDLLOVERRIDES="d3d11,d3d10core=n,b"`, and `VK_ICD_FILENAMES` set to Wine's
   `share/vulkan/icd.d/MoltenVK_icd.json`. Don't disable `mscoree` for the game: the launcher dies
   with `0xe0434352` without it *(verified on Linux)*. Add
   `WINE_ALIGNED_DLL_CACHE=C:/ProgramData/m3dr-dll-cache` for about 1 GB less memory.

## Development notes

Details for working on the Mac patcher (see also [CLAUDE.md](../CLAUDE.md)).

- Windows: the patcher asks through `osascript` (`display dialog`, `choose file`,
  `choose from list`). Texts go to AppleScript as `argv`, never inside the script, so they need
  no quoting. Windows that stay open while it works (busy, waiting for the download) are
  `osascript` processes in the background that the patcher kills. If `osascript` fails (an ssh
  session), it asks in Terminal instead. Windows are on by default on a Mac, off with `--no-gui`,
  `--yes` or over ssh.
- Rosetta 2 installs through `do shell script … with administrator privileges`, so macOS's own
  password window asks, not `sudo` in Terminal.
- Self-update (`self_update`, the first thing every run does): it downloads
  `m3dr-patcher-macos.sha256` from the latest release and compares it with its own file. If they
  differ, it downloads the script, checks it against that checksum and with `bash -n`, and takes
  it only if its `PATCHER_VERSION` is higher (a test build isn't replaced by an older release).
  It replaces its own file by renaming, or, if it can't, saves the new one in
  `~/Library/Application Support/m3dr-unix-patcher`, then starts it with the same arguments. It
  doesn't touch a git checkout. `M3DR_SELF_CHECKED` stops the restarted run from checking again.
- The Setup app (`~/Applications/Match3D Reborn Setup.app`) is a shell script: it runs the saved
  copy `~/Library/Application Support/m3dr-unix-patcher/m3dr-patcher-macos` with `--gui`, its
  output going to `logs/setup.log`. That copy updates itself first. Apps the patcher writes on the
  Mac aren't quarantined, so Gatekeeper doesn't stop them.
- Wine: `wine-devel-11.23-macos-x64.tar.xz` from Gcenx/macOS_Wine_builds. Only
  `Wine Devel.app/Contents/Resources/wine` is kept (its libraries are found relative to it). It
  bundles MoltenVK, the Vulkan loader, GStreamer (with libav, isomp4, applemedia) and Wine Mono, so
  nothing else needs installing.
- The patch's `ntdll.dll` (MinGW build of Wine 11.23 plus `src/ntdll/`) matches Gcenx's own
  `ntdll.dll`: the same 1481 exports and the same system call numbers.
- The patch's `mmdevapi.dll` (Wine 11.23 plus `src/mmdevapi/`): Wine's macOS audio driver opens
  each stream on one CoreAudio device and reports no changes, and Wine lists the devices once per
  process, so the game kept the output it started with. The patched one asks the driver for its
  devices once a second while a program is registered for device notifications (the game's audio
  engine is), updates the list and the default, and sends `OnDeviceStateChanged` and
  `OnDefaultDeviceChanged`. The game then reopens its sound on the new default, as on Windows. A
  device chosen in winecfg still wins. Works on the test Mac with wired and wireless headphones.
- DXMT doesn't work with this Wine build: `winemetal.so` looks up `macdrv_functions`,
  `macdrv_view_create_metal_view` and others with `dlsym`, and this build's `winemac.so` exports
  only `__wine_unix_call_funcs`. Sikarugir's engines may export them.
- DXVK-macOS 1.10.3's release notes: d3d9 and dxgi were removed "as they shouldn't be used on
  macOS", so DXVK's `d3d11.dll` runs with Wine's `dxgi.dll` (`d3d11,d3d10core=n,b`).
- python3: the patcher's private copy (`$M3DR_HOME/python`, python-build-standalone, pinned as
  `MAC_PY_*`) comes first, then Homebrew's, python.org's (`/usr/local/bin/python3`) and Apple's
  (Command Line Tools). Its path goes into the prefix's registry for the TV helper. Apple's
  installer window didn't open on the test Mac, hence the private copy. python.org's has no CA
  certificates until its "Install Certificates" step runs, so the TV helper loads macOS's
  `/etc/ssl/cert.pem` itself for its https playlist checks.
- ffmpeg: the private copy (`$M3DR_HOME/ffmpeg/ffmpeg`, pinned as `MAC_FF_*`) is Martin Riedl's
  static build from ffmpeg.martin-riedl.de (signed; arm64 or x86_64; needs macOS 12). The site
  stops making Intel release builds in January 2027; the pinned 9.1 build is unaffected.
  The configured one comes first, then the private one, Homebrew's and `PATH`.
- GStreamer's `applemedia` plugin links the framework's own, older `libMoltenVK.dylib`, so once a
  video played, two MoltenVK builds were loaded (macOS logs "Class MVKBlockObserver is
  implemented in both"). The patcher moves `applemedia` and `vulkan` to
  `lib/gstreamer-1.0-disabled`; libav decodes the videos instead.
- The prefix's wineserver holds a lock in `/tmp/.wine-UID/server-DEV-INODE/lock`; the patcher
  checks it to see whether the game is running (there is no `/proc` on macOS).
- On Wine 11, `rebornmf.log` is in `drive_c/users/USER/AppData/Local/Temp`. `m3dr_tool.py
  log-summary` still looks in `users/USER/Temp`, so the Mac patcher shows it a copy there.
- Linux test mode: `M3DR_TEST_LINUX=1 HOME=SCRATCH bash macos/m3dr-patcher-macos install --yes
  --patch-dir build/m3dr-linux-patch --game-dir GAME --wine-dir LINUX_WINE_11.23` runs everything
  except the macOS-only parts. `--wine-tarball` with the Mac tarball tests the unpacking (it stops
  when Wine has to run). `M3DR_GUI=1` turns the windows on; with a stand-in `osascript` first in
  `PATH` that logs each window and answers it, the whole windowed flow runs on Linux. See
  CLAUDE.md.

## Open questions

- Why are rooms darker than on Linux, and why does the game stutter, on the test Mac (A18 Pro)?
  The Mac's GPU, MoltenVK, or DXVK-macOS 1.10? Tests on other Macs would tell. (The game itself
  starts and runs with the patched `ntdll.dll` under Rosetta 2 *(tested on a Mac)*.)
- How does it run on Intel Macs? Untested.
- The picture bridge copies every video frame through the CPU (the login video is 2560×1440):
  does that add to the stutter on an 8 GB Mac?
- Do the patcher's windows and the Setup app work on macOS as intended? They were tested on Linux
  with a stand-in for `osascript` only.
- Parallels/VMware: do keyed-mutex shared textures (AVPro TV) work on their virtual GPU drivers?
  Does the anti-tamper run under x64 emulation on Windows ARM?
- 3DXChat has no official Mac support: its FAQ says macOS isn't supported.

## Sources

- WineHQ bug 57162, 3DXChat fails on Wine 8.4+: https://bugs.winehq.org/show_bug.cgi?id=57162
- WineHQ bug 54539, TlsIndex regression fixed in 8.4: https://bugs.winehq.org/show_bug.cgi?id=54539
- Wine commit a30a5287 (in 8.1): https://github.com/wine-mirror/wine/commit/a30a5287f06ccf56a1d7184e8c22ea9e79e9efaf
- Wine commit 1833887 (in 8.4): https://github.com/wine-mirror/wine/commit/1833887428f7539681ebbc1c893a4ec85cc1ea88
- `loader.c` at wine-7.7 / 8.0 / 8.1 / 8.3 / 8.4 / 9.0 tags: https://github.com/wine-mirror/wine/blob/wine-8.3/dlls/ntdll/loader.c
- Gcenx WineHQ macOS builds (wine-devel 11.23): https://github.com/Gcenx/macOS_Wine_builds/releases/tag/11.23
- Gcenx MacPorts overlay (wine-devel Portfile): https://github.com/Gcenx/macports-wine
- DXVK-macOS 1.10.3 repack (d3d9 and dxgi removed): https://github.com/Gcenx/DXVK-macOS/releases/tag/v1.10.3-20230507-repack
- DXMT requirements: https://github.com/3Shain/dxmt/wiki/Device-System-Runtime-Specifications
- DXMT install guide: https://github.com/3Shain/dxmt/wiki/DXMT-Installation-Guide-for-Geeks
- WineHQ bug 58265, DXVK-macOS on Wine ≥ 10.7: https://bugs.winehq.org/show_bug.cgi?id=58265
- CrossOver versions and Wine bases: https://en.wikipedia.org/wiki/CrossOver_(software)
- CrossOver 26 (Wine 11.0, D3DMetal 3.0, DXMT 0.72): https://phoronix.com/news/crossover-26
- CrossOver 27 plans: https://www.codeweavers.com/blog/mjohnson/2026/6/11/whats-in-and-whats-out-for-crossover-27
- CrossOver ARM64 preview: https://www.iphonote.com/actu/386041/crossover-27-arm64-natif-mac-apple-silicon
- CrossOver 3DXChat page (Mac: Unrated): https://www.codeweavers.com/compatibility/crossover/3dxchat
- CrossOver 3DXChat forum (Boot Camp / VirtualBox reports; read through search excerpts only): https://www.codeweavers.com/compatibility/crossover/forum/3dxchat?msg=269158
- Whisky repo (archived, CrossOver 22.1.1): https://github.com/Whisky-App/Whisky
- Whisky shutdown: https://www.macrumors.com/2025/04/23/whisky-ends-mac-gaming-tool-crossover/
- Apple GPTK formula (crossover-sources-22.1.1): https://github.com/apple/homebrew-apple/blob/2bc44284e24d39ed64d6f492a0e1f4c47a5ced08/Formula/game-porting-toolkit.rb
- Gcenx GPTK binary releases: https://github.com/Gcenx/game-porting-toolkit/releases
- Sikarugir: https://github.com/Sikarugir-App/Sikarugir
- Sikarugir engines: https://github.com/Sikarugir-App/Engines
- Homebrew wine-stable cask (disabled): https://formulae.brew.sh/cask/wine-stable
- WineHQ bug 58946, Homebrew casks disabled: https://bugs.winehq.org/show_bug.cgi?id=58946
- MacPorts Xcode 16 build fix (MR 5871): https://github.com/macports/macports-ports/commit/d2b0ec2f4f49
- WineHQ macOS package pool (ends at 5.7): https://dl.winehq.org/wine-builds/macosx/pool/
- KosmicKrisp: https://docs.mesa3d.org/drivers/kosmickrisp.html
- python-build-standalone 20261201 (the Mac patcher's private Python): https://github.com/astral-sh/python-build-standalone/releases/tag/20261201
- Martin Riedl's static ffmpeg builds for macOS (the private ffmpeg): https://ffmpeg.martin-riedl.de/
- Apple Rosetta notice: https://developer.apple.com/news/?id=w5ngl9k2
- Parallels limitations on Apple Silicon (DirectX 11.1): https://kb.parallels.com/en/129497
- Parallels Desktop 27 drops Intel: https://kb.parallels.com/en/131175
- VMware Fusion DX11 on Windows 11 Arm: https://blogs.vmware.com/teamfusion/?p=3072
- Apple Boot Camp (Windows 10): https://support.apple.com/102622
- 3DXChat FAQ (macOS not supported) and requirements: https://www.3dxchat.com/ , https://3dxchat.com/support/
