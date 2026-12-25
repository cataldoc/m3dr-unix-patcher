# CLAUDE.md

Notes for Claude Code (and people) working on this repository.

## What this is

`m3dr-patcher` installs the Windows game Match3D Reborn into Lutris on Linux, with Wine 11.23 and
a patch (a patched `ntdll.dll` for the runner, `rebornmf.dll` and registry settings for the prefix,
a TV download helper). Patch 1.0 used Wine 8.3 instead; entries on it can stay there, with
`ncrypt.dll`. `macos/m3dr-patcher-macos` does the same on a Mac without Lutris (test version: runs on
Apple Silicon, with darker lighting). [README.md](README.md) is the user guide;
[docs/how-it-works.md](docs/how-it-works.md) explains every fix. Read that first before changing a
fix. [docs/macos.md](docs/macos.md) covers the Mac setup and its limits.

## Layout

- `m3dr-patcher`: the patcher, bash. Runs with `set -uo pipefail`. Every run starts with
  `self_update`: if the latest release's `m3dr-patcher.sha256` differs from this file and the
  release's script has a higher `PATCHER_VERSION`, it replaces itself (or, if it can't, saves the
  new one in `$M3DR_HOME`) and restarts with the same arguments. Never in a git checkout (it
  warns instead), with `--offline` or with `M3DR_NO_SELF_UPDATE=1`. `macos/m3dr-patcher-macos` has
  the same function.
- `tools/m3dr_tool.py`: its helper (Python standard library; PyYAML if present). Subcommands:
  `lutris-paths`, `lutris-find`, `lutris-add`, `lutris-remove`, `lutris-check`, `lutris-set`
  (updates an existing entry's config), `runtime`, `reg-file`, `tv-handlers`, `tick-font` and
  `webview2` (read the prefix's registry; `webview2 --reg-out` also writes WebView2's settings),
  `log-summary`, `tv-lookup` (one YouTube lookup with the game's
  yt-dlp under the entry's Wine, for `check` and `report`; Linux only, it finds its processes in
  `/proc`), `vercmp`, and for getting the game (both
  patchers; it runs after `get_patch`): `find-game` (full game or launcher-only ZIPs and
  folders), `game-zip-url` (the full game's link, from the newest launcher on the update server),
  `free-space`, `unpack-game`, and `update-channel` (moves a game stuck on version 303 to the
  current update server). Run `python3 tools/m3dr_tool.py -h`.
  [docs/how-it-works.md](docs/how-it-works.md) sections 8 and 9 explain the last five.
- `tools/build.sh`: builds `ntdll.dll` and `mmdevapi.dll` from the Wine source (downloaded into
  `cache/`, which is git-ignored), `rebornmf.dll` and `ncrypt.dll` with MinGW, and packs
  `dist/m3dr-linux-patch.tar.gz` (what the patcher downloads from the latest release). The packed
  `manifest.json` gains the built `ntdll.dll`'s and `mmdevapi.dll`'s SHA-256, which the patchers
  check. `dist/` also
  gets both patcher scripts and their `.sha256` (for `self_update`): everything in it becomes a
  release asset, and the install commands in the README download
  `releases/latest/download/m3dr-patcher` and `m3dr-patcher-macos`. The patch keeps a copy of
  `m3dr-patcher` too: patchers before 1.2.0 update themselves only from there.
- `.github/release-notes.md`: the text of a release that CI creates (the one-line installs).
- `manifest.json`: the Wine runner, the Wine source for `ntdll.dll` and `mmdevapi.dll`, DXVK,
  Microsoft's WebView2 installer (`webview2` in both patchers, optional; on a Mac `wv2mirror.c`
  draws its page in the game, works on the test Mac), with SHA-256, and `tested_runtime`,
  the game builds the patch was tested with.
- `src/rebornmf/`: `rebornmf.c` (scheme handlers, TV backend switch, http via the helper),
  `d3dbridge.c` (shared-texture bridge, with its own keyed mutex where DXVK-macOS has none; media
  engine hooks: seeking, and restarting a live stream when AVPro asks or after a Twitch ad,
  keeping AVPro's picture size and scaling the stream into it after that),
  `wasd.c` (WASD fixes), `texlimit.c` (Unity's texture limit from `REBORN_TEXTURE_LIMIT`),
  `livestream.c` (plays a live stream's growing recording and marks Wine's media source as
  live, or a video's growing
  download), `tvscratch.c` (deletes the `_ME*.tmp` folders a cut-off TV lookup leaves in the
  launcher's yt-dlp folder, which stop every later lookup), `social.c` (without WebView2 the
  Reborn Social button opens the site in the browser; with it, the game window leaves room for
  the Social and Browse poses views), `wv2mirror.c` (on a Mac, Wine can't show WebView2 inside or
  over the game window: the game draws the page from Edge's DevTools screencast, sends the mouse
  back, and sets the WebView2 policy `--in-process-gpu --disable-gpu ...` for the game),
  `winhttp.c` (WinHTTP connects with `ConnectEx`, past the
  runtime's socket filter, so Browse poses can download a picked pose),
  `httpstream.c` (streams a plain video straight from the server when it answers Range requests:
  0 B on disk, instant seeks; HLS and servers without Range fall through to the helper). `tests/` holds small
  Windows programs that exercise the DLL under Wine:
  `bridgetest.c` shares video frames the way AVPro does (run it with DXVK-macOS's `d3d11.dll` in
  a test prefix to test the Mac path on Linux),
  `texlimittest.c` runs `texlimit.c` against `fakeunity.c`, a stand-in `UnityPlayer.dll`,
  `socialtest.c` runs `social.c` against `fakesocial.c`, a stand-in `Match3D.Native.dll` (use a
  scratch prefix whose `WineBrowser` `Browsers` setting only records the link),
  `wv2mirrortest.c` runs `wv2mirror.c` with the real WebView2 runtime in a stand-in game window,
  its views on a second thread as in the game (needs a prefix with WebView2 and a display nobody
  looks at, e.g. a headless gnome-shell's Xwayland: its windows take clicks and keys),
  `winhttptest.c` runs `winhttp.c` behind a stand-in socket filter (it needs a local web server:
  `python3 -m http.server` and `WINHTTP_TEST_PORT`),
  `httpstreamtest.c` runs `httpstream.c` against `rangeserver.py`, a one-file server that answers
  Range requests, and against `python3 -m http.server`, which doesn't (the ports and the file come
  from the environment; how to start everything is at the top of the test),
  `fakewv2.c` stands in for Microsoft's WebView2 installer, to test the patchers' `webview2`
  steps without the 295 MB download (how to use it is at its top),
  `tvscratchtest.c` runs `tvscratch.c` against a stand-in game folder (copy the program to
  `GAME/Data/Game/` in an empty scratch folder first),
  `livetest.c` plays a URL through Wine's media engine as AVPro does and times its shutdown (run a
  test helper with `REBORN_TV_HELPER_PORT` and `REBORN_TV_CACHE` set, and the same
  `REBORN_TV_HELPER_PORT` for the DLL; `FAKE_UNITY=1`, with `fakeunity.c` built next to it, puts the
  DLL's media engine hooks in, and `AVPRO_RELOAD=1` then restarts a live stream as AVPro does). A
  live stream to test with: ffmpeg's `hls` muxer on a `lavfi` source with `-re`, served by
  `python3 -m http.server`. A video file served that way needs `-movflags +faststart`: that server
  ignores byte ranges, so ffmpeg can't jump to an index at the end.
- `src/ntdll/`: two changes to Wine's `dlls/ntdll/loader.c`, applied in this order. LGPL.
  `skip-tls-callbacks.diff` skips the TLS callbacks of the DLLs in `WINE_SKIP_TLS_CALLBACKS`.
  `aligned-dll-cache.diff` maps DLLs of 8 MB or more whose sections aren't page-aligned in the file
  from page-aligned copies in the folder `WINE_ALIGNED_DLL_CACHE` names, instead of Wine reading
  them into private memory.
- `src/mmdevapi/`: `follow-default-device.diff`, the change to Wine's `dlls/mmdevapi/devenum.c`
  that re-reads the audio driver's devices once a second and tells programs when the default
  output changes. Only the Mac patcher installs it (Wine's macOS driver doesn't follow the
  default; the Linux ones do). LGPL.
- `src/ncrypt/`: Wine 11.23's `dlls/ncrypt/main.c`, unmodified, plus build shims. Only for entries
  on Wine 8.3. LGPL; don't change `main.c`.
- `tv/reborn_tv_helper.py`: localhost helper that downloads a TV URL with ffmpeg and remuxes it
  to MP4, or records a live stream or an HLS video into a growing file while the DLL plays it.
  A Twitch stream goes through `TwitchFeed`, a copy of its playlist without the ads.
- `macos/m3dr-patcher-macos`: the Mac patcher. It uses the same patch, Gcenx's Wine 11.23 for macOS
  and DXVK-macOS, and writes its own prefix, launcher and apps instead of a Lutris entry.
  It asks in Mac windows (`osascript`; `gui_dialog`, `gui_bg` for windows that stay open while it
  works) unless `--no-gui`, `--yes` or ssh, and installs the app "Match3D Reborn Setup", which
  runs the copy saved in `$M3DR_HOME` with `--gui` (that copy updates itself first).
  `macos/README.md` is its guide (the development notes are in `docs/macos.md`). It must run on macOS's bash 3.2 with BSD tools: no
  `${x,,}`, `mapfile`, `declare -A`, `readlink -f` or `sha256sum` (use `shasum -a 256`); expand
  arrays that may be empty as `${a[@]+"${a[@]}"}`; no heredoc inside `$(...)`; Python snippets must
  run on Python 3.8. Write `${var}` when a non-ASCII character follows a variable: bash 3.2 in a
  UTF-8 Terminal reads `$var•` or `$var”` as a longer, unset name (`set -u` then stops the script).
  In `${var//pattern/repl}`, a `/` inside a quoted pattern still ends the pattern; use `case` and
  `${var%%"$pat"*}` / `${var#*"$pat"}` instead.

## Build and test

```bash
sh tools/build.sh
bash -n m3dr-patcher
bash -n macos/m3dr-patcher-macos
python3 -m py_compile tools/m3dr_tool.py tv/reborn_tv_helper.py
```

The build needs MinGW-w64 12+, python3, and for `ntdll.dll` and `mmdevapi.dll` gcc, make, bison,
flex, patch and curl. The first build downloads and configures Wine (about a minute); later builds
reuse `cache/wine/` while the source and the diffs stay the same. `ntdll.dll`'s bytes depend on the MinGW
version, so a CI build differs from a local one; the patch's manifest always carries the checksum
of the DLL it contains.

Running a patcher from this checkout never replaces it (`self_update` sees `.git` and only warns
when a newer release is out). A copy elsewhere does update itself: set `M3DR_NO_SELF_UPDATE=1` to
keep it as it is. To test `self_update`, point `M3DR_LATEST_URL` at a folder laid out like a
release (`file:///path`, with `m3dr-patcher` and `m3dr-patcher.sha256`); the patch download uses
it too.

`check` changes nothing, so it's safe against a real install. It reads files, and runs one
YouTube lookup with the game's yt-dlp in the entry's prefix (in a temporary folder in `/tmp`);
`--offline` leaves that out. To test `tv-lookup`'s messages, put a stand-in `yt-dlp.exe` (any
MinGW program that prints yt-dlp's error lines) into `Data/MediaTools` of an empty folder and pass
that folder as `--game-dir`, with a scratch prefix.

```bash
./m3dr-patcher check --patch-dir build/m3dr-linux-patch --offline
```

**Don't run `install`, `update` or `uninstall` against the user's real Lutris without asking.**
Test them in an isolated Lutris instead: point the XDG folders and `M3DR_HOME` at a scratch
directory and seed a Lutris database there.

```bash
T=/path/to/scratch
export XDG_DATA_HOME=$T/data XDG_CONFIG_HOME=$T/config XDG_CACHE_HOME=$T/cache M3DR_HOME=$T/m3dr
./m3dr-patcher install --yes --game-dir GAME --prefix $T/prefix --patch-dir build/m3dr-linux-patch
```

`--wine-tarball FILE` saves downloading the runner each time. A Wine 11.23 runner is about 1 GB
and a prefix about 400 MB, so with a small `/tmp`, share one runner folder between test setups
(symlink it into `$T/data/lutris/runners/wine/`).

Gotchas in the isolated setup:

- If Lutris is open, `lutris --list-games` is answered by the running instance, which reads the
  real database, not the isolated one.
- A fresh `pga.db` needs Lutris's schema. Run `lutris --list-games` once with the XDG variables
  set while Lutris is closed, or create the `games` table yourself.
- To check that Lutris reads a written config, load it with Lutris's own code:
  `from lutris.config import LutrisConfig`.
- `update` asks how to move a Wine 8.3 entry (`choose`), and `check` without `--yes` may run
  `update` by itself. Use `--yes` for unattended runs, or a pseudo-terminal
  (`script -qec "./m3dr-patcher update ..." /dev/null`) to answer the questions.
- `update` and `install` wait for Lutris to close before they change an entry's config. With the
  real Lutris open, put a fake `pgrep` that exits 1 first in `PATH`.

The DLL fixes can only be fully tested in the game: start it from Lutris, then read
`<prefix>/drive_c/users/$USER/AppData/Local/Temp/rebornmf.log` (Wine 8.3:
`<prefix>/drive_c/users/$USER/Temp/rebornmf.log`) or run `./m3dr-patcher check`, which summarises
that log.

`check_deps` (what the game needs from the distribution) can be tested for other distributions
without one: load the functions with `head -n $(( $(grep -n '^while \[ \$# -gt 0 \]; do' m3dr-patcher |
cut -d: -f1) - 1 )) m3dr-patcher > lib.sh` and `source lib.sh` in a subshell, set `PM`
(`apt-get`, `dnf`, `pacman`, ...), `LUTRIS_KIND=native`, `CMD=install`, `ASSUME_YES=1`, and put
stand-ins first in `PATH`: `sudo`/`su` that only print, `ldconfig` that prints the real
`ldconfig -p` minus some libraries, `gst-inspect-1.0` and `apt-cache policy` that know a fixed
list. `M3DR_TEST_SYSROOT` points the graphics-card and Vulkan-driver lookups (`/sys/class/drm`,
`/sys/module/nvidia`, the `icd.d` folders, `/etc/os-release`) at a fake root folder.

Getting the game can be tested without the 8.7 GB download: put a small stand-in ZIP (a
`Match3D Reborn.exe` and a `Data/` folder) on a local server and set `M3DR_GAME_ZIP_URL` to its
link, shaped like the real one (`.../client/<release>/<16 hex>/Match3D-Reborn-Client.zip`). The
server must answer `HEAD` with `Content-Length` and support byte ranges (`python3 -m http.server`
does neither), and can drop connections to test resuming. Use a scratch `HOME`: the patchers
download into `~/Downloads` and unpack into `~/Games`.

The Mac patcher has a Linux test mode: `M3DR_TEST_LINUX=1` skips the macOS checks and
`--wine-dir` takes a Linux Wine 11.23 instead of downloading the Mac build. Use a scratch `HOME`:

```bash
M3DR_TEST_LINUX=1 HOME=/path/to/scratch bash macos/m3dr-patcher-macos install --yes \
  --patch-dir build/m3dr-linux-patch --game-dir GAME --wine-dir /path/to/wine-11.23
```

That tests the prefix, patch and launcher steps, not macOS itself: Gatekeeper, Rosetta, MoltenVK,
the windows' look and bash 3.2 only show up on a Mac. Put a stand-in `pkill` first in `PATH`:
`apply_patches` stops every running TV helper, the real game's too. To test WebView2's steps
(either patcher), use `src/rebornmf/tests/fakewv2.c` in place of Microsoft's installer.

To test the windowed flow, add `M3DR_GUI=1` and put a stand-in `osascript` first in `PATH`: a
script that appends each call's arguments to a log and prints an answer (the default button, which
the patcher passes as the second argument after the message, or one picked by matching the
message). Windows the patcher keeps open while it works (`gui_bg`: downloading, waiting for the
game) must block until killed, like `exec sleep 600`. To test the private ffmpeg download on Linux,
use a `PATH` without `ffmpeg` in it.

## Keep these in sync

| If you change | Also change |
| --- | --- |
| The WASD code patterns at the top of `wasd.c` (`move_layouts[]`, `slot_info[]`, `FLAG_FN`, `STOP_HEAD`, `STOP_AFTER`) | `WASD_LAYOUTS`, `WASD_SLOTS`, the other `WASD_*` and `wasd_sites` in `tools/m3dr_tool.py` |
| The videoApi site in `rebornmf.c` (`match_site`, `parse_store`, `parse_xor_self`) | `TV_SITE`, `tv_site`, `tv_store` and `tv_xor_self` in `tools/m3dr_tool.py` |
| A log message in the DLL | the parser in `log_summary` in `tools/m3dr_tool.py` |
| The helper's replies (`/prepare` with `&live=1&grow=1` answering `LIVE <id> <path>` or `GROW <id> <seconds> <path>`, `/hold` sending `end`, `wait` during a Twitch ad break and `restart` after an ad a TV started with) | `prepare()` in `rebornmf.c`, the hold thread in `livestream.c` and `restart_live` in `d3dbridge.c` (installs update both together; the patchers stop a running helper) |
| The launcher's yt-dlp folder (`TvRunner312` in `Match3D.Runtime.dll`: `extract-312`, `extract-312.lock`, `Match3DReborn-TV312`, the `_MEI` names it accepts) | `tvscratch.c` and section 4 of [docs/how-it-works.md](docs/how-it-works.md). After a launcher update, check that `strings -el Match3D.Runtime.dll` still has `extract-312`: another number means the launcher moved its folder |
| The CLSIDs in `rebornmf.c` | `HTTP_CLSID` / `FILE_CLSID` in `tools/m3dr_tool.py`; a replaced CLSID goes into `OLD_HTTP_CLSIDS` so installs and uninstalls remove it |
| Wine version | `manifest.json`: `wine` (URL and SHA-256), `ntdll` (`wine_version`, source URL and SHA-256) and `mmdevapi` (`wine_version`); check that the diffs in `src/ntdll/` and `src/mmdevapi/follow-default-device.diff` still apply; `WINE_LIBS` and `WINE_LIB_PKGS` in `m3dr-patcher` (the Linux libraries the runner's `lib/wine/x86_64-unix/*.so` link to or load: `readelf -d`, `strings`); the version in `tools/build.sh`'s comment and in the docs; `MAC_WINE_*` in `macos/m3dr-patcher-macos` (the Mac Wine must be the same version as `ntdll.wine_version`) |
| DXVK version | `manifest.json` (URL and SHA-256), and the docs that name the version. DXVK-macOS (`MAC_DXVK_*` in `macos/m3dr-patcher-macos`) is a separate build with its own version |
| The ntdll change (`src/ntdll/`) | nothing else: the build reconfigures Wine and the manifest checksum follows. Test in game: without it the game freezes before its window appears |
| The DLL copies' folder `C:/ProgramData/m3dr-dll-cache` | `ALIGNED_DIR` in `tools/m3dr_tool.py`, `WINE_ALIGNED_DLL_CACHE` in the Mac launcher (`write_launcher`), `check_prefix` and the uninstall in both patchers. The copies' names end in `-1-<DLL name>` (`aligned-dll-cache.diff`); the checks count `*-1-*.dll`, so a new name format must keep that or change them too. To measure the change, load the DLLs in a small program (`LoadLibraryEx` with `DONT_RESOLVE_DLL_REFERENCES`, then read every page) and compare `Anonymous` in `/proc/PID/smaps_rollup` with and without the variable |
| The mmdevapi change (`src/mmdevapi/`) | nothing else (as for ntdll). `check` in the Mac patcher recognises a patched `mmdevapi.dll` by its trace text `new default: `; keep that string. To test on Linux, give a test build a fake device list (default index, hidden device) and run a program that registers an `IMMNotificationClient`; Wine loads builtin DLLs from its own folder, so swap the DLL in a full copy of the runner (symlinked copies resolve back to the original) |
| The Mac's private Python (`MAC_PY_*` in `macos/m3dr-patcher-macos`) | both archives' SHA-256 from the python-build-standalone release's `SHA256SUMS`, the version in `docs/macos.md` (sources) |
| The Mac's private ffmpeg (`MAC_FF_*`) | both ZIPs' SHA-256 (the `.sha256` next to each on ffmpeg.martin-riedl.de), the version in `macos/README.md` and in the window texts (`show_plan`) |
| WebView2 version (`webview2` in `manifest.json`) | URL, SHA-256 and size of Microsoft's standalone x64 installer (`https://go.microsoft.com/fwlink/?linkid=2124701` redirects to the newest; pin the redirect's target, and check its Microsoft signature). Test it in game (Reborn Social and Browse poses draw and a picked pose plays) and update the version in [docs/how-it-works.md](docs/how-it-works.md) section 10 and the README. The settings it needs (`WV2_*`, `EDGE_*` in `tools/m3dr_tool.py`) are tested on Wine 11.23 only |
| The update server's links or keys (`CHANNEL_*`, `OLD_CHANNEL_*` in `tools/m3dr_tool.py`) | [docs/how-it-works.md](docs/how-it-works.md) section 9 |
| The full game's link known at release (`GAME_ZIP_URL`) | nothing else; `game-zip-url` reads the newest link from the launcher first. Update it when the developers publish a new full game ZIP, so a patcher whose lookup fails still gets a working link |
| Anything users download | `PATCHER_VERSION` in `m3dr-patcher` (the release tag must be `v` + that); `PATCHER_VERSION` in `macos/m3dr-patcher-macos` when the Mac script changes. A release for a Mac-only change still needs `m3dr-patcher`'s version raised, since CI checks the tag against it. Installed patchers update themselves only to a higher `PATCHER_VERSION`, so a release whose script changed must raise it. Docs that describe an unreleased change say "isn't released yet" / "Not released yet": remove those notes in the release commit |

## When a game update breaks a fix

`./m3dr-patcher check` names the fix whose code moved. The DLL then skips that fix and logs
"runtime changed" or "runtime build differs".

1. Find the new location in the new `Data/Runtime/native/Match3D.Native.dll`. Search for the old
   instruction bytes and their surroundings, and confirm with a disassembler (for example
   `objdump -d` from MinGW binutils). The WASD fix finds its code by byte patterns, so it only
   breaks when that code itself changed: compare the new code (`objdump -d`) with the patterns at
   the top of `wasd.c` and update them and `WASD_*` in `tools/m3dr_tool.py` together. If the
   compiler laid the function out differently, add a layout to `move_layouts[]` (and
   `WASD_LAYOUTS`) rather than replacing one, so older builds keep working. The TV sites are read
   as instructions (`match_site`): a new form of the three stores usually needs only a new case
   there and in `tv_site`.
   `src/rebornmf/tests/wasdtest.c` runs `wasd.c` against a `Match3D.Native.dll` under Wine (build
   line at its top).
2. Update the DLL source and `tools/m3dr_tool.py` together (table above).
3. Build, install into a test prefix (`update --patch-dir build/m3dr-linux-patch`), and confirm in
   the game: `rebornmf.log` shows each fix applied, and the fix itself works (WASD in a room you
   host; a TV with a YouTube link, seeking).
4. Add the new build to `tested_runtime` in `manifest.json`. `python3 tools/m3dr_tool.py runtime
   --game-dir GAME` prints its release and `native_sha256`.
5. Bump `PATCHER_VERSION`, commit, tag `vX.Y.Z` and push the tag. CI builds and publishes the
   release.

## Rules

- **Privacy.** Never commit logs, reports, captures, user names, account data or personal paths
  (`/home/<name>/...`). Use `~` or placeholders in docs. `m3dr-patcher report` output belongs to
  the user, not the repo.
- The patch changes game code **in memory only**. Never modify files in the game folder. One
  exception: a game stuck on version 303 gets the developers' own fix, two values in
  `Data/projectchat.client.json` (`update-channel`), only after the player says yes, with a copy
  of the old file, by renaming, while the game is closed. Putting the game into an empty or
  launcher-only folder (`unpack-game`) isn't a change to the game. Another exception: while the
  game runs, `rebornmf.dll` deletes the `_ME*.tmp` folders a cut-off TV lookup leaves in
  `.local/tv-tools-cache/extract-312` (temporary files the launcher deletes itself on Windows),
  only while the launcher's lock on that folder is free (`tvscratch.c`).
- Every memory patch checks the exact bytes first and does nothing if they don't match. Keep it
  that way.
- Replace files in a prefix only while nothing runs in it (`wait_prefix_free`), and replace them
  by renaming (`install_file`), never by writing over a loaded DLL. The runner's `ntdll.dll` is
  replaced by renaming too.
- The Lutris entry must never disable `mscoree`: the launcher dies without it on Wine 11.23. The
  patcher disables it only for its own `wineboot` and `reg` runs (`wine_in`).
- Registry: import `.reg` files with `/reg:64`. Wine 8.3's `wine` runs the 32-bit `reg.exe`, which
  otherwise writes to the 32-bit view, where the 64-bit game doesn't look (patch 1.0's bug).
- Bash: with `pipefail`, `cmd | grep -q` can fail when `grep` exits early. Use `grep >/dev/null`,
  `[[ ... ]]` or a temp file. Snippets in `python3 -c '...'` can't contain an apostrophe.
- User-facing messages: plain language, say what to do next.
- The guides (`README.md`, `macos/README.md`) are for players, many of them not technical: short
  steps first, plain words, a "how the fixes work" table in everyday terms. Technical details go
  into `docs/` or into the collapsed "For advanced users" sections.
