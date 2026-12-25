# How it works

Match3D Reborn is a Windows game: a .NET 10 launcher (`Match3D Reborn.exe`) that updates and
starts a Unity game whose code lives in `Match3D.Native.dll` (IL2CPP) and `GameAssembly.dll`. On
Linux it runs under Wine, but out of the box five things go wrong, and Wine holds more of the
game's DLLs in memory than it needs to. On a Mac with 8 GB the game also needs more memory than
there is. This page explains each one and what the patch does about it. Sections 8 and 9 are
about getting the game itself and keeping it updating, and section 10 about the Reborn Social
button.

## 1. The game freezes at startup on current Wine and Proton

`GameAssembly.dll` has an anti-tamper TLS callback (the official 3DXChat has the same one, and
freezes the same way):

- It remaps its own image, locks the pages with `NtLockVirtualMemory` and removes itself from the
  loader's module list.
- Before doing that, it checks whether its pages are already locked, using the `Locked` bit of
  `MemoryWorkingSetExInformation`. Wine never reports that bit, and locking more than the 8 MB
  memlock limit fails anyway.
- Windows (and Wine 8.4 and newer) call TLS callbacks for DLLs loaded with `LoadLibrary` on every
  new thread. So the callback runs its whole routine again, then loops forever looking for its own
  (already removed) module-list entry while holding the loader lock. Every other thread waits.

Wine 8.1, 8.2 and 8.3 don't call TLS callbacks for DLLs loaded with `LoadLibrary`. Commit
`a30a5287` (Wine 8.1) inverted a check in `MODULE_InitDLL`. Commit `1833887` ("ntdll: Fix
inverted TlsIndex check", Wine 8.4, bug 54539) put it back. So the callback runs once and the game
starts. WineHQ bug 57162 reports the same pattern for 3DXChat: it works only on 8.3.

**What the patcher does:** it runs the game on Wine 11.23 with one change to Wine's `ntdll.dll`
([src/ntdll/skip-tls-callbacks.diff](../src/ntdll/skip-tls-callbacks.diff)): `MODULE_InitDLL`
doesn't call the TLS callbacks of the DLLs named in the environment variable
`WINE_SKIP_TLS_CALLBACKS` (base names, separated by commas, semicolons or spaces). The Lutris entry
sets it to `GameAssembly.dll`, so that one DLL gets what Wine 8.1–8.3 did for every DLL, and all
other DLLs keep Wine's normal behaviour. Without the variable the patched `ntdll.dll` behaves like
the stock one. When it skips a DLL, Wine prints
`wine: not calling TLS callbacks of L"GameAssembly.dll" (WINE_SKIP_TLS_CALLBACKS)` once.

- `tools/build.sh` (and CI) downloads the Wine 11.23 source (checksum pinned in `manifest.json`),
  applies the diffs in `src/ntdll/` (this one and the one in section 6), configures Wine for x86_64 only and builds just
  `dlls/ntdll/x86_64-windows/ntdll.dll`, the Windows (PE) half of ntdll. The patch's
  `manifest.json` carries that DLL's SHA-256.
- The patcher installs Kron4ek's `wine-11.23-amd64` build (checksum pinned) into Lutris under its
  own name, `wine-11.23-amd64-m3dr`, so it isn't mistaken for a stock 11.23, and replaces its
  `lib/wine/x86_64-windows/ntdll.dll` with the patch's. The PE and Unix halves of ntdll belong
  together, so the DLL must come from exactly the runner's Wine version; the patcher refuses a
  patch whose ntdll was built for another one.
- `check` compares the runner's `ntdll.dll` with the patch's and looks for the variable in the
  Lutris entry. `update` puts back a replaced `ntdll.dll`.

Patch 1.0 used Kron4ek's `wine-8.3-amd64` instead. An entry can stay on it (see section 2); `update`
asks before it moves an entry from 8.3 to 11.23, because Wine 11.23 converts the prefix and 8.3
can't use it afterwards. By default it makes a new prefix and leaves the old one alone.

A proper fix in Wine would be for `ntdll` to report `Locked` for pages locked with
`NtLockVirtualMemory`, and to tolerate `RLIMIT_MEMLOCK`.

## 2. On Wine 8.3, the launcher fails with crypto error 0x80090029

The launcher imports its EC P-256 update-signing key with `NCryptImportKey` and a curve-name
parameter. Wine supports that only from 11.20 on, so Wine 8.3 fails. Wine 11.23 has it, so this
part is only for Lutris entries that stay on Wine 8.3.

**What the patcher does there:** `src/ncrypt/main.c` is Wine 11.23's `dlls/ncrypt/main.c`,
unchanged, built as a native Windows DLL with MinGW (`shim/` holds two small headers that replace
Wine's internal ones). For an entry on Wine 8.3 the patcher copies it into the prefix's `system32`
and the entry sets the DLL override `ncrypt=n,b`. When an entry moves to Wine 11.23, the patcher
removes both (Wine's own `ncrypt.dll`, marked "Wine builtin DLL", is left alone). The patch still
contains `ncrypt.dll` for these entries, and because patcher 1.0 refuses a patch without it, so it
can still update itself.

## 3. A few prefix tweaks

| Setting | Why |
| --- | --- |
| `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1` | Wine 8.3 has no `icu.dll`; .NET can't start without it otherwise |
| `DOTNET_EnableWriteXorExecute=0` | otherwise the .NET runtime crashes on Wine 8.3 (0x80131506) |
| Launcher reports Windows 8.1 (`AppDefaults\Match3D Reborn.exe`) | WinForms otherwise calls `user32.GetThreadDpiHostingBehavior`, which Wine 8.3 lacks |
| `mscoree` stays enabled | Wine's loader needs it for the launcher's IL-only assemblies; without it the launcher dies with `0xe0434352` (seen on Wine 11.23). The patcher turns it off only for its own `wineboot` and `reg` runs, which skips Wine's Mono prompt |
| A drive letter for the folder that holds the game | from `Z:\` the updater refuses: "Update paths cannot cross symbolic links or junctions" |
| Fonts added to Tahoma's font link (`FontLink\SystemLink`) | the launcher draws its **Play automatically after updating** box as the characters ☐ and ☑ in Segoe UI. Wine has no Segoe UI and uses its Tahoma, which has neither character, so the box looks empty whether it's on or off (the click still works). The patcher adds DejaVu Sans, Noto Sans Symbols2, FreeSans, Apple Symbols and Arial Unicode MS to the end of Tahoma's list, and Wine takes the missing characters from the first one that's installed. `uninstall` takes them out again; Wine rewrites the list when the code page or DPI changes, and `update` adds them back |
| DXVK 2.6.2 | Direct3D 11 over Vulkan. The patcher installs it into Lutris's runtime folder if Lutris doesn't have it |

The first three were needed on Wine 8.3. They were also set in every Wine 11.23 test, where they're
harmless; whether 11.23 still needs them wasn't tested. The environment variables and DXVK version
are in the Lutris entry. The Windows version, the font link and the drive letter are in the prefix.

## 4. TVs never play

Reborn's in-game TVs (and the login background video) use AVPro Video.

1. The Reborn runtime tells AVPro to use its **WinRT** backend. That backend needs Windows 10 media
   classes (`Windows.Media.Playback.MediaPlayer`, `AdaptiveMediaSource`, `Windows.Web.Http`) that no
   Wine version has, so the TV stays on "Loading video..." forever.
2. AVPro's **MediaFoundation** backend works in Wine, but Wine 8.3 can't open `http://` URLs there
   (`MFCreateUrlmonSchemePlugin` is a stub), Wine 11.23's own http handler can't play these
   links, and no Wine version plays HLS (`.m3u8`), which is what YouTube links become.
3. AVPro hands every frame from its own D3D11 device to Unity's through a shared texture. On Wine
   8.3, DXVK can't create one (it needs `VK_KHR_external_memory_win32`), so the picture stays
   blank even when the video plays. On Wine 11.23 with DXVK 2.6.2 the texture is created, but
   Unity's device can't open it, and the game crashes at the login screen.
4. Reborn keeps every TV in a room at the same position by seeking. Wine 8.3's media engine doesn't
   support seeking (`SetCurrentTime` returns `E_NOTIMPL`). Wine 11.23's does.

**What the patcher does:** it installs `rebornmf.dll` (`src/rebornmf/`) and registers it as
MediaFoundation's first `file:` and `http:`/`https:` scheme handler, in the 64-bit registry view
(the game is 64-bit). MediaFoundation tries a scheme's handlers in CLSID order, so the CLSIDs are
chosen to sort first: `{1c6f0a8e-...}` before Wine's `{477ec299-...}` for `file:`, and
`{268a16b7-...}` before Wine 11's `{44cb442b-...}` for `http:`/`https:`. (Patch 1.0 used
`{5b1f2c3e-...}`, which sorts after Wine 11's handler, and wrote it to the 32-bit view on Wine 8.3,
where the game never looked; the patcher removes both.) Nothing in the game folder is changed,
except that the DLL deletes what a cut-off TV lookup leaves in `.local` (below).

- **Backend switch** (`rebornmf.c`). The `file:` handler passes every request on to Wine's own
  handler, but it makes the game load the DLL. Inside the game process the DLL waits for
  `Match3D.Native.dll` and changes the runtime's two "`videoApi = WinRT`" instructions to
  "`videoApi = MediaFoundation`" in memory. It patches only if it finds exactly those two
  instructions: `videoApi = 2` and two fields next to it set to 0, three stores to one object.
  The compiler has written those stores in three ways (zeros in the instructions; from build
  `.326` on a zeroed register; in `.355` another base register, which takes a prefix byte), so
  the DLL reads them as instructions rather than comparing fixed bytes, and all three forms
  count. After a runtime update that changes them, it logs a warning and does nothing.
- **http/HLS.** For each TV URL the `http:` handler asks `reborn_tv_helper.py` (on
  `127.0.0.1:47851`) for a local file. The helper downloads the URL once with ffmpeg and remuxes it
  into an MP4 without re-encoding (HLS, including separate audio and video playlists, and plain MP4).
  The DLL then opens that file with Wine's MP4 support (GStreamer). The helper answers only when
  the file is ready, which can take a minute for a long video, so the DLL waits up to 35 minutes
  for the answer. That needs `WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT`: `WinHttpSetTimeouts`
  doesn't set it, and Wine 11's winhttp otherwise gives up after 21 seconds (the patch before
  this fix did, so long videos failed the first time). The DLL starts the helper itself
  with the command stored in `HKCU\Software\Match3DRebornTV\HelperCommand` and waits up to
  30 seconds for it to answer. Before patch 1.2.0 it waited 10, and on a Mac the
  helper's first start took 13, so the first TV link failed *(seen on a Mac)*. Files are cached in
  `~/.cache/match3d-reborn-tv/` for a day (4 GB at most).
  The game gives up on a TV after 45 seconds, shows "video unavailable" and asks again with a new
  link, so before patch 1.3.0 a video that takes longer to download (a 35-minute YouTube video at
  720p is about 1 GB) never played. Now the DLL asks with `&grow=1`, and the helper downloads an HLS
  video the way it records a live stream (below): into a growing file, from the start, as fast as it
  can, answering `GROW <id> <seconds> <path>` once the first seconds are in, usually within 2
  seconds. ffmpeg leaves the length in the file's header 0 until it finishes, so the helper writes
  the playlist's total length there before it answers; the media engine then sees an ordinary video
  of that length that can be seeked. A seek past what's downloaded waits for the download *(tested:
  in a 3-minute video downloading at twice its playback speed, a seek to 1:00 played 22 seconds
  later)*. Each TV gets its own download, deleted when the TV closes, so nothing is cached.
- **Plain videos stream straight from the server** (`httpstream.c`). Before asking the helper, the
  DLL probes the TV URL with `Range: bytes=0-0`: when the server answers `206` with a
  `Content-Range` and the content type isn't a playlist, the video is streamed straight from the
  server — a 32 MB LRU cache in RAM, a background prefetch about 6 MB ahead of playback, instant
  seeks, nothing on disk. Current builds hand plain videos this way (the launcher's local
  `.../root.mp4` links), so they no longer get downloaded whole first. A server without Range
  support (and `.m3u8` playlists) still goes to the helper as before. Not released yet.
- **Live streams** (`livestream.c`; since patch 1.3.0). A live HLS stream (Twitch or YouTube
  live, which the game's runtime passes through its own proxy on `127.0.0.1`) never finishes
  downloading, so the
  helper used to refuse it. Now the DLL asks with `&live=1`, and the helper records the stream
  instead: ffmpeg copies it into a fragmented MP4 (`-movflags
  frag_keyframe+empty_moov+default_base_moof`, one fragment per keyframe) and the helper answers
  `LIVE <id> <path>` once the first fragment is in, usually within 2 seconds. The DLL plays the
  file while it grows. Wine's media source wants a seekable stream whose length is fixed when it
  opens, so the DLL's byte stream claims 1 TB, and a read past what's recorded waits for the
  recording. The media source takes its duration from the first fragment (2 seconds), so the DLL
  replaces that one source object's method table: it reports no duration, "live" and "can't
  seek", and the media engine then reports an infinite duration, as Windows does for a live
  stream. (Wrapping the source in another object doesn't work: the media session finds a stream's
  source by identity.) A hold connection (`GET /hold?id=`) keeps the recording going. When the TV
  closes, the DLL closes it without waiting, and the helper stops ffmpeg and deletes the file.
  The helper sends `end` when the stream itself ends; with no new data for 20 seconds the DLL
  also treats the stream as ended. A recording nobody holds stops after 30 seconds, any after 6
  hours. Each TV records from the live edge, about 6 seconds behind.
  Twitch stitches ads in with their own init segment (`#EXT-X-DISCONTINUITY` and a new
  `#EXT-X-MAP`), and at their own picture size: its ads and its "Commercial break in progress"
  screen come in 1080p while the game asks for 720p. Wine's video player stops for good where the
  size changes, so a Twitch TV started during an ad froze when the stream came back, and one
  playing froze at an ad *(seen in game: the play time stopped at the switch from 1920×1080 to
  1280×720 while the recording went on)*. Where the size stays, ffmpeg's MP4 demuxer keeps the
  first init segment ("Found duplicated MOOV Atom"), so an ad's picture decoded grey or garbled.
  Since patch 1.3.1 the helper leaves Twitch's ads out (`TwitchFeed`). For a Twitch playlist
  (`#EXT-X-TWITCH-` tags) ffmpeg reads the helper's own copy, `/twitch/<id>.m3u8`, which lists
  only the segments Twitch titles `live` (`#EXTINF:2.000,live`; an ad's say `Amazon|...`) outside
  an ad's `#EXT-X-DATERANGE` (`CLASS="twitch-stitched-ad"`, or a `twitch-stream-source` other than
  `live`), numbered on their own. During an ad break ffmpeg sees no new segments and waits; once
  the stream is back it closes the gap in the timestamps itself (HLS input, a jump of more than
  10 seconds). Wine's media engine holds the picture and the play time while its reads wait, then
  goes on *(tested with a made-up stream: a 30-second break under Wine 11.23)*. Meanwhile the
  helper sends `wait` on the hold connection every 5 seconds, and the DLL counts that as new data,
  so it doesn't end the stream after 20 seconds. An ad break of over 6 minutes ends the recording.
  A TV started during an ad can't wait for the stream: AVPro gives up on a TV that takes about
  half a minute to load and never presses play *(seen in game: ready after 34 seconds, left
  paused)*. So the helper records that ad as it is, and the TV shows it. Once Twitch's newest
  segment is the stream's own, the helper sends `restart` on the hold connection. The DLL's frame
  hook (`d3dbridge.c`; AVPro asks for a frame every rendered frame) then opens the link again, as
  for AVPro's `Load`, and the new recording starts with the stream. It does that only once the TV
  has finished loading, and while that restart loads, AVPro's own `Load` just presses play: two
  loads at once can leave Wine's media engine on the older one, stuck at 0 seconds *(seen with a
  made-up stream)*. The restart pauses before it opens the link, as AVPro does before its `Load`:
  Wine's `Play` does nothing while an earlier `Play` still counts as waiting (only `Pause` clears
  that), so without the pause the new recording never started and the TV kept the ad's last frame
  *(seen in game and with a made-up stream)*. The ad's picture is 1920×1080 and the stream the game
  asks for 1280×720, and after the restart the TV showed the stream cropped *(seen in game)*. So
  after a restart the DLL keeps reporting the size AVPro opened the TV with (`GetNativeVideoSize`),
  draws no frame while the restart loads (Wine would set its frame texture up at the old size and
  keep it), and makes Wine scale: Wine 11.23 copies a frame that fits pixel for pixel, unscaled, so
  the DLL asks for a frame region larger than the frame, with the target rectangle enlarged as
  much. That copy doesn't fit, and Wine's shader draws the whole frame over the whole picture
  *(tested with a made-up stream)*. A Twitch playlist that marks neither its ads nor its own
  segments is recorded as it is.
  Right after a live TV starts, AVPro pauses it and calls the media engine's `Load` to restart it
  at the live edge, then waits for it to start by itself (autoplay), and doesn't press play again.
  Wine 11.23's `Load` does nothing (`E_NOTIMPL`), and its media engine never acts on autoplay, so
  the TV stayed on its first frame. The DLL hooks `Load` (`d3dbridge.c`): for a live stream it
  opens the link again, which makes a new recording from the live edge, and presses play itself
  when autoplay is on or play was pressed within the last second. It restarts a TV at most 3
  times a minute. The picture stops for about 3 seconds while it restarts *(seen in game)*.
  It also reports what's recorded so far as the seekable range; Wine reports 0 to the duration,
  which is infinite for a live stream. Videos that aren't live are left alone.
- **Picture** (`d3dbridge.c`). The DLL first tests, on a test device, whether a shared texture can
  be opened on a second device. If it can't (Wine 11.23 with DXVK 2.6.2), it bridges every shared
  texture; otherwise only those DXVK can't create (Wine 8.3), which is none where sharing works, as
  on Proton or Windows. A bridged texture gets a stand-in handle, Unity's device gets its own texture,
  and the DLL copies each finished frame across, using AVPro's keyed-mutex calls as the signal.
  Copies go through three staging textures, so they don't stall the game, and unchanged frames
  aren't copied again. Only standard D3D11/DXGI calls are used. With DXVK 3.x the opening test
  might throw instead of failing, so stay on DXVK 2.6.2 until that's checked. DXVK-macOS (the Mac
  patcher) has no keyed mutex at all: there the DLL hooks the texture's `QueryInterface` and hands
  out its own, whose calls only signal the bridge, and bridges every shared texture (since patch
  1.2.0).
- **Seeking** (`d3dbridge.c`). The DLL hooks Wine's media engine: a seek stops the media session
  and restarts it at the new position, and the player reports "seeking", then "seeked", as on
  Windows. A seek after the video ended plays on from the new position, and joining a room whose
  video has finished shows its last frame. The hook checks Wine 8.3's media engine layout on a test
  engine first and stays off if it doesn't match. On Wine 11.23 it stays off ("seeking not added"),
  as it should: that media engine seeks by itself. The one difference there is that joining a room
  whose video has finished shows the first frame instead of the last.
- **Cut-off lookups** (`tvscratch.c`; since patch 1.3.0). Since build 312 the launcher looks up
  each TV link itself with the game's `Data/MediaTools/yt-dlp.exe`, with `TMP` set to
  `<game>/.local/tv-tools-cache/extract-312` (`%LOCALAPPDATA%\Match3DReborn-TV312\extract-312`
  when the game's path is long). yt-dlp is a PyInstaller program: it unpacks itself into a new
  folder there and deletes it when it exits. Before each lookup the launcher (`TvRunner312` in
  `Match3D.Runtime.dll`) deletes leftover folders named the way Windows names them, `_MEI` and
  digits, and refuses to run while anything else is there. Its local server then answers the game
  with 502 and the TV says "video unavailable". Wine's `GetTempFileName` names the folder `_ME`, up
  to 4 hex digits and `.tmp` instead. When a lookup is cut off (the launcher stops yt-dlp after 45
  seconds, or the game closes during one), that folder stays, and from then on every TV link
  fails, in every session, until it's deleted *(seen: one cut-off lookup stopped every TV for
  three days)*. In the game process the DLL looks for such folders every 2 seconds. When it finds
  one, it opens the launcher's lock, `extract-312.lock`, without sharing, as the launcher does
  for as long as a lookup runs, so it never touches a running lookup. It deletes the folder,
  without following links, and closes the lock. The log says `tv lookups: deleted _MEFF51.tmp`.
  After a failed lookup the launcher refuses the same link for 60 seconds.
- **YouTube's bot check** (nothing the patch can fix). The launcher runs yt-dlp with
  `--no-cookies` and Reborn's own `deno.exe` as its JavaScript runtime. When YouTube distrusts an
  internet connection, its player API answers every client yt-dlp tries with `LOGIN_REQUIRED`,
  "Sign in to confirm you're not a bot", while a browser on the same connection, not signed in,
  still plays the video (yt-dlp issue #15865) *(seen from one connection on 2026-12-18 and 19, for
  most videos; a few popular ones still resolved)*. The launcher's server then answers the game
  with 502 and the TV says "video unavailable"; the DLL never sees the link. Windows players on the
  same connection get the same, as they use the same yt-dlp. The patch doesn't look YouTube links
  up itself: that would need the player's Google cookies, which Reborn deliberately doesn't send,
  or a plugin that imitates a browser's tokens, and the lookups don't run in the game process,
  where the DLL is.
  Instead `check` runs one lookup the way the launcher does (`m3dr_tool.py tv-lookup`): the
  game's yt-dlp under the entry's Wine with the launcher's options, for YouTube's first video, "Me
  at the zoo". It goes through a batch file that sets `TEMP` and `TMP`, because Wine takes those
  from the prefix's registry whatever Linux says, and yt-dlp unpacks itself there: into a new
  folder in `/tmp`, deleted afterwards, never into `extract-312`. The answer tells a refusal
  ("not a bot"), no usable format, no connection, a lookup slower than the game waits, and a
  yt-dlp that doesn't start under Wine apart. After 60 seconds it stops the lookup's yt-dlp and
  deno processes, found by a variable in their environment (Wine passes it on to child
  processes) and by name, so a wineserver or Wine services that the lookup started keep running.
  The lookup's programs get no OpenGL driver (`__EGL_VENDOR_LIBRARY_FILENAMES` names a file that
  doesn't exist). They draw nothing, but under a Wine virtual desktop (Lutris's "Windowed
  (virtual desktop)") every program Wine starts sets up OpenGL, the first one being a 32-bit
  `start.exe`, and on an RX 9070 with Mesa 26.2 that aborted about one time in three
  (`std::bad_alloc`) before yt-dlp ran. If Wine still stops that early, the lookup runs once more,
  then says "not tested". The game starts yt-dlp itself, from a 64-bit program, without that step.
  `--offline` leaves the lookup out, and `report` saves its result as `tv-lookup.txt`.
  Two things to watch. The game's yt-dlp 2026.08.19 can't solve YouTube's current player
  (`a.addOnDisposeCallback is not a function` in deno; yt-dlp issue #18123, fixed in 2026.11.23).
  That doesn't matter while the stream the game picks, the visionOS client's 720p HLS, needs no
  solving. And yt-dlp 2026.12.12 doesn't start under Wine at all: "Security validation failure:
  unexpected name of application's home directory". Its PyInstaller checks the name of the folder
  it unpacks into, which Wine's `GetTempFileName` names `_ME….tmp`. If Reborn ships such a
  yt-dlp, every TV lookup fails under Wine, and `check` reports it as a ✗.

Limits: a plain MP4 link starts once its whole video is downloaded (usually a few seconds), and a
seek past what's downloaded of an HLS video waits for the download. Live streams stop for about 3
seconds right after they start and can't be seeked. A Twitch TV holds its picture during an ad
break; one started during an ad shows the ad, then stops for a few seconds and opens the stream.
With patch 1.3.0 Twitch ads showed grey or garbled, or the TV froze at the end of one. Before patch
1.3.0 every TV started only once its whole video was downloaded, a video that took longer than 45
seconds to download didn't play, and neither did live streams.

## 5. WASD doesn't move you (in rooms you host)

Two separate problems, both fixed in `wasd.c`:

- **Stuck modifier keys.** Reborn's WASD movement reads keys through Unity's `Input.GetKey` and
  doesn't move while Ctrl or Alt counts as held. Unity keeps its own key state, so a missed key
  release under Wine (Alt after Alt+Tab, for example) blocked WASD. The DLL wraps the runtime's
  pointers to these Unity functions: a Ctrl/Alt that Unity reports held while Wine says it's up is
  ignored, and a movement key Wine sees held (with the game window in front) counts as held.
- **Rooms you host.** The movement code also refuses to run unless a flag in the game's `login`
  class is set, and that flag is 0 while you host the room you are in. This is Reborn's own check,
  not a Wine problem, and it blocks both moving and stopping. Moving doesn't need it: WASD sends the
  same walk command as clicking the floor. The DLL skips the check in both places in memory, or in
  neither if the code doesn't match. To keep Reborn's check, start the game with
  `REBORN_WASD_HOSTFIX=0` in the environment (Lutris: Configure > System options > Environment
  variables).

The DLL finds this code by its bytes when the game starts, not at fixed addresses: game updates
have moved it and the pointers around without changing the code (builds `.298` and `.301` each
moved the data section). The byte patterns at the top of `wasd.c` leave out only the addresses
that move; everything else must match, so after an update that changes the code itself the DLL
logs "runtime build differs" and does nothing. Builds `.326` and `.355` compiled the movement
function differently (the same checks in other instructions), so `wasd.c` knows several layouts
and uses the first that matches. In `.326` the login check is a 7-byte compare that doesn't fit
into one 8-byte block, so the DLL turns the jump after it into one that never fires (`je` to `jo`)
instead. In `.355` the movement function calls the same login-flag function as the stop does, and
the same `je` to `jo` change skips the jump after that call. `.392` has `.355`'s code with a
bigger stack frame and longer jumps (the function grew after the login check), so it has a layout
of its own too (since patch 1.4.2).
`m3dr-patcher check` searches with the same patterns (`WASD_*` in `tools/m3dr_tool.py`).

## 6. Wine holds a private copy of every big DLL

Windows maps a DLL's sections from the file, so the system can drop their pages and read them
again when memory runs short. Wine does that only for sections that start on a page boundary
(4 KB) in the file. Most DLLs keep their sections at 512-byte steps, and Wine reads those into
private memory instead, whole, even the parts the game never uses (`map_image_into_view` in
`dlls/ntdll/unix/virtual.c`). For this game that's about 1 GB: `Match3D.Runtime.dll` (260 MB, in
each launcher process), `Match3D.Native.dll` (244 MB), `GameAssembly.dll` (115 MB),
`UnityPlayer.dll` (29 MB) and a few smaller ones. On a Mac with 8 GB, macOS compresses or swaps
them along with the rest.

**What the patcher does:** a second change to `ntdll.dll`
([src/ntdll/aligned-dll-cache.diff](../src/ntdll/aligned-dll-cache.diff), in `open_dll_file`)
keeps page-aligned copies of such DLLs (8 MB or more) in the folder the environment variable
`WINE_ALIGNED_DLL_CACHE` names, a Windows path. The Lutris entry and the Mac launcher set it to
`C:/ProgramData/m3dr-dll-cache`, a folder in the prefix; the game folder isn't touched.

- A copy holds each section at its address in the image, so Wine maps it from the file. Only the
  section table differs from the original, and the module keeps the original's name and path.
- The first load of a DLL makes its copy (under a temporary name, then renamed); later loads use
  it. Copies are named after the original's path, size and time stamp, so a game update makes a
  new one and the old one is deleted. Without the variable, or if a copy can't be made, Wine reads
  the DLL as before.
- Wine prints `wine: made a page-aligned copy of ...` or `wine: mapping ... from its page-aligned
  copy` (in the Mac's `logs/wine.log`, or Lutris's output).
- Pages Wine changes when it relocates a DLL stay private, but those are few.
- Measured on Linux, outside the game: the launcher's private memory went from 322 to 73 MB, and
  the six biggest game DLLs, with every page read, from 506 to 28 MB. On a Mac the game runs with
  the copies and maps its DLLs from them: of 925 MB of mapped files, 6.6 MB was in memory, and the
  launcher went from 1021 to 653 MB *(tested on a Mac)*. It didn't stop the stutter on the 8 GB
  test Mac, where the game's own data takes most of the memory (see [macOS](macos.md#known-limits)).
  Not yet tested in a game session on Linux.
- The copies take about 850 MB of disk. `check` counts them and warns when the Lutris entry lacks
  the variable (`update` adds it); removing the patches deletes them.

Since patch 1.2.0.

## 7. Textures take more memory than a small Mac has

The game has no texture-quality setting. Unity, the engine it's built with, has one: the
"master texture limit", which skips the largest mipmap levels of every texture (1 = half width and
height, a quarter of the memory). On a Mac with 8 GB the game needs more memory than there is, so
the patch can turn that setting on.

**What the patcher does:** `rebornmf.dll` ([src/rebornmf/texlimit.c](../src/rebornmf/texlimit.c))
reads the environment variable `REBORN_TEXTURE_LIMIT`: `0` full size (the default), `1` half,
`2` quarter, `3` an eighth.

- It finds Unity's `get_masterTextureLimit` and `set_masterTextureLimit` in `UnityPlayer.dll`'s
  table of internal calls by name, and checks their code before it uses them. If either doesn't
  match, it logs that and changes nothing.
- Unity's settings may only change on the game's main thread, between frames. The DLL hooks
  `UnityPlayer.dll`'s import of `PeekMessageA`, which Unity's main loop calls once per frame.
  Once a second it reads the limit there and sets it again if the game reset it (when it switches
  quality levels). A smaller size the game chose itself is kept.
- The Mac launcher sets `REBORN_TEXTURE_LIMIT=1` on Macs with 8 GB or less. A
  `REBORN_TEXTURE_LIMIT=` line in `extra-env` overrides it. On Linux nothing sets it; add it to the
  Lutris entry (Configure > System options > Environment variables) to try it.
- `check` shows the size the last session used ("textures half size").
- It shrinks room and object textures: in a quiet room on the 8 GB test Mac, the game's texture
  memory went from 1.3 GB to 0.8 GB at half size. It doesn't shrink avatars' textures: with 17
  avatars in a room it stayed about 1.6 GB at half and at quarter size, and the stutter remained
  *(tested on a Mac)*.

Since patch 1.2.0.

## 8. Getting the game

Since 2026-12-14 the website's **Download for Windows**
(`.../launcher/<id>/Match3D-Reborn-Launcher-Directo.zip`, 0.9 MB) holds only `Match3D Reborn.exe`
and `Match3D Reborn.dll`: the launcher, meant for players on an old version to copy into their
game folder. Patcher 1.2.1 and older took any ZIP with `Match3D Reborn.exe` in it for the game.
A folder with only those two files can't start: "You must install .NET to run this application.
.NET location: Not found". With the launcher's .NET runtime files next to them, the launcher
starts and stops with "Action needed: Choose the game folder or original ZIP"
(`M3D-MISSING-80070003`).

The full game is `Match3D-Reborn-Client.zip` (8.7 GB, 9405 files, 10.9 GB unpacked: the launcher
and its .NET runtime at the top, the game under `Data/`). Its link
(`https://downloads.match3d.top/match3d-downloads/client/<release>/<id>/Match3D-Reborn-Client.zip`)
is in the newer launchers, not on the website.

**What the patcher does** (since 1.3.0):

- A game folder needs `Match3D Reborn.exe` and a `Data` folder, and a game ZIP needs both too
  (`m3dr_tool.py find-game`). The patcher tells the player when a ZIP or folder has only the
  launcher.
- Without a game, it asks, then finds the newest link (`game-zip-url`). It reads the
  `classic-v2` update manifest, downloads the `Match3D Reborn.dll` it lists, checks that file's
  SHA-256 against the manifest, and takes the first `.../client/<n>/<16 hex>/Match3D-Reborn-Client.zip`
  link in its UTF-16 strings. If that fails, it uses the link that was current when the patch
  was made (`GAME_ZIP_URL`). The server refuses Python's default User-Agent (403), so the helper
  uses curl or wget, or urllib with its own User-Agent.
- It checks the free space first: the ZIP's size (from the server) in Downloads and 1.3 times
  that for the game folder.
- It downloads into `~/Downloads/Match3D-Reborn-Client-<release>-<id>.zip.part`, with
  `curl -C -`, so a stopped download goes on where it stopped. It tries 6 times, and the next
  run goes on too. When the size matches, it renames the file to
  `Match3D-Reborn-Client-<release>.zip`. The Mac patcher runs curl under `caffeinate -i`.
- `unpack-game` unpacks into `<folder>.m3dr-unpacking` next to the target, so a stopped unpack
  never looks like a game folder. Python's `zipfile` checks each file's CRC-32. A damaged ZIP
  stops the unpack, and the patcher removes the half-unpacked folder and says to download again.
  When everything is unpacked, it renames the folder into place. The target must be new, empty,
  or hold only the launcher (plus the patcher, `.DS_Store` or the launcher's `.local` folder):
  then the game's files replace the launcher's.
- After unpacking, it offers to delete the ZIP when it's in Downloads.
- An existing Lutris entry (Mac: setup) whose folder has only the launcher fails `check`.
  `update` downloads the game into that folder, so the entry keeps working.
- `M3DR_GAME_ZIP_URL` replaces the link for tests. A local server must answer `HEAD` with
  `Content-Length` and support byte ranges (`python3 -m http.server` doesn't).

## 9. Games stuck on version 303

The launcher reads where it gets updates from `Data/projectchat.client.json`: `update.manifestUrl`
and `update.publicKeySpki`, the key that the update manifest is signed with. Installs from before
December 2026 point at `.../match3d-downloads/updates/current/manifest.json` (or the same path on
`downloads.match3d.space` or `reborn.match3d.space`) with key `MFkw...LpA==`. That server stopped
at version 303. Current installs point at `.../match3d-downloads/classic-v2/manifest.json` with key
`MFkw...uDQ==`.

The developers' own fix is an update tool linked in the game's chat. It doesn't start under Wine.
It changes those two values and puts in a newer launcher, which the launcher would download by
itself anyway. Players have made the same two changes by hand, and the game then updated itself.

**What the patcher does** (since 1.3.0):

- `check` reports a game on the old server (`m3dr_tool.py update-channel`).
- `update`, and `install` for an existing folder, ask, then make the same change.
- It changes the file only if both values are exactly the old ones. Only the two quoted strings
  change, byte for byte: the BOM, line endings and indentation stay the same.
- It keeps a copy as `projectchat.client.json.before-m3dr-update-channel` and writes the new file
  by renaming.
- This happens after the prefix has been checked as free, so the game isn't running.
- This is the only change the patcher makes in the game folder, apart from putting the game there.

## 10. The Reborn Social button does nothing

Since game build 360, the **Reborn Social** button at the bottom of the screen opens
`https://social.match3d.top/feed?overlay=1` inside the game. `Match3D.Native.dll` starts a thread
that registers the window class `RebornSocialView43`, creates a child window of the game window
and puts a Microsoft Edge WebView2 view into it (the WebView2 loader is built into the DLL). A Wine
prefix has no WebView2 runtime, so the thread gives up and nothing happens. **Browse poses**
(`RebornLibraryView44`, Reborn's pose library) works the same way.

With the WebView2 runtime installed, Wine 11.23 (tested with WebView2 159) starts it, and it loads
the page and runs its scripts, but by default it can't draw anything. Its GPU process fails to
create its Direct3D 11 device under DXVK, and its software drawing needs DirectComposition, which
Wine only has as a stub (`DCompositionCreateDevice` returns `E_NOTIMPL`). The GPU process exits
six times and WebView2 quits. Chromium switches (`--no-sandbox`, `--disable-gpu`,
`--disable-direct-composition`, ANGLE on Vulkan or SwiftShader) don't change that. What does:
Wine telling `msedgewebview2.exe` that it runs on Windows 8 (`Version` = `win8` in
`HKCU\Software\Wine\AppDefaults\msedgewebview2.exe`, WineHQ bug 58921). Edge then draws without
DirectComposition, and both views work in the game with the two fixes below.

**WebView2 is optional.** `m3dr-patcher webview2` installs it, and a new install asks (the answer
defaults to no). The patcher downloads Microsoft's standalone installer for WebView2 159 (295 MB;
the version, link and SHA-256 are under `webview2` in `manifest.json`) into
`~/.local/share/m3dr-linux-patcher/downloads/`, runs it silently in the prefix with the entry's
Wine (`/silent /install`), checks the `pv` value afterwards and deletes the installer. WebView2
takes about 1.3 GB in the prefix. Every patched prefix gets the `win8` setting; without WebView2
it does nothing. The installer also adds Microsoft Edge Update: a service (`edgeupdate`, started
with the prefix) and two scheduled tasks (`MicrosoftEdgeUpdateTaskMachine*` in `system32/tasks`)
that Wine's task scheduler runs every session. They would keep the prefix busy after the game
closes and update WebView2 past the tested version, so the patcher deletes the two tasks and sets
the `edgeupdate` and `edgeupdatem` services to start only on demand (`Start` = 3). `check` reports
whether WebView2 is installed and set up, and `update` puts these settings back when they're gone.
Since patch 1.4.0. The Mac patcher offers WebView2 the same way (`bash m3dr-patcher-macos webview2`,
the Setup app's menu, and a new install asks), with the installer in `~/Library/Application
Support/m3dr-unix-patcher/downloads/`, and only with patch 1.4.1 or newer, whose DLL draws
WebView2's page in the game on a Mac (below), since Mac setup 1.4.2.

The site itself has its own login, so it works in an ordinary browser.

**What the patch does:** `rebornmf.dll` ([src/rebornmf/social.c](../src/rebornmf/social.c)) wraps
`CreateWindowExW` in `Match3D.Native.dll`'s import table. When the game asks for a
`RebornSocialView...` window and no WebView2 runtime is registered (the `pv` value under
`Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}`), it opens
`https://social.match3d.top/` in the system browser (Wine passes the link to `xdg-open`, on a Mac
to `open`) and fails the window. The game ends that thread and tries again on the next click; two
clicks within two seconds open one browser tab.

- A failed window makes the game set a flag that its main thread picks up to show "Cannot open
  Reborn Social". Clearing that flag afterwards loses the race now and then, so the patch keeps
  it from being set: it finds the instruction from the code the window call returns to (`test
  rax,rax`, `je`, and at the target an `xchg` of a byte at a RIP-relative address in a writable
  section), turns it into a 7-byte `nop` before the failed window returns, and puts the original
  bytes back once the game's thread has ended. If that code changed, the browser still opens and
  the game shows its message.
- With WebView2 installed, the game's own views (Social and Browse poses) are used, with one
  change (since patch 1.4.0): the game window has no `WS_CLIPCHILDREN`, and under Wine the game's
  picture (DXVK presenting to that window) then covers its child windows, so the view flashes up
  and is gone. The hook adds `WS_CLIPCHILDREN` to the game window just before the view is
  created. `check` reports "Reborn Social opened inside the game (WebView2)".
- **On a Mac, the game draws Edge's page itself**
  ([src/rebornmf/wv2mirror.c](../src/rebornmf/wv2mirror.c), since patch 1.4.1).
  WebView2 shows its page in a window of `msedgewebview2.exe` (class `Chrome_WidgetWin_1`), a child
  of `Chrome_WidgetWin_0`, which `EmbeddedBrowserWebView.dll` creates inside the game's view. Wine
  for macOS can't show a child window of another program: `winemac.drv` draws child windows only
  into their own program's Mac window. Linux's `winex11.drv` draws such a window into the game's X
  window. Tried on a Mac without the fix, both views were invisible windows that took every click.
  Taking Edge's window out of the view as an "always on top" window of its own doesn't help either
  (tried on a Mac with a first test build): each Wine program is a separate Mac app, and while the
  game is the active app, Wine lifts a game window that covers the screen above every other app's
  windows (`NSStatusWindowLevel` + 1), so the page stayed behind the game. Only windows of the
  game's own program can be above it: Wine makes a window that the game window owns a Mac child
  window of it.
  So when Wine runs on macOS (ntdll's `wine_get_host_version` says `Darwin`), the game draws the
  page:
  - `Match3D.Native.dll` links WebView2's loader in and gets the runtime's
    `CreateWebViewEnvironmentWithOptionsInternal` with `GetProcAddress`. The DLL wraps that import,
    then the environment's `CreateCoreWebView2Controller` and
    `CreateCoreWebView2ControllerWithOptions` (vtable slots 3 and 21), and so gets the
    `ICoreWebView2` of each view (`RebornSocialView...`, `RebornLibraryView...`). The game's own
    handlers run first and set the view up as usual.
  - Through WebView2's DevTools channel (`CallDevToolsProtocolMethod`), Edge sends the page as JPEG
    pictures whenever it changes (`Page.startScreencast`). A window of the DLL
    (`M3DRWebView2Mirror`, owned by the game window, `WS_EX_NOACTIVATE`) sits over the view's
    WebView2 window and shows them. A timer on the view's thread keeps it there every 30 ms, hidden
    while the view is hidden or the game window is minimized. As a Mac child window of the game
    window it goes behind other apps with the game.
  - Its mouse input goes back to the page (`Input.dispatchMouseEvent`: moves, clicks, double
    clicks, the wheel). A click also moves the keyboard focus into Edge's window (the controller's
    `MoveFocus`), which takes the keys itself as on Windows; a mouse hook on the game window's
    thread gives the game the keys back when the player clicks it.
  - What Edge would show in windows of its own gets stand-ins: JavaScript dialogs
    (`Page.javascriptDialogOpening`) become message boxes of the game, file fields
    (`Page.setInterceptFileChooserDialog`) the game's open dialog (`DOM.setFileInputFiles`), and a
    small script in the page draws `<select>` lists in the page, reports Edge's mouse pointer
    through a DevTools binding, and turns off Edge's context menu.
  - Edge's own drawing goes nowhere on a Mac, so the DLL sets the WebView2 policy
    `AdditionalBrowserArguments` for the game: the value `3DXChat.exe` = `--in-process-gpu
    --disable-gpu --disable-backgrounding-occluded-windows` under
    `HKLM\Software\Policies\Microsoft\Edge\WebView2\AdditionalBrowserArguments`, which the WebView2
    runtime reads when it starts Edge (the environment variable
    `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` has no effect here): no GPU process, and Edge keeps
    drawing while the DLL's window covers its own.

  `REBORN_WEBVIEW2_MIRROR=1` turns this on elsewhere (to test it on Linux), `=0` off. `check`
  reports "Reborn Social opened in the game (the patch draws the page on a Mac)" once a page has
  shown. `src/rebornmf/tests/wv2mirrortest.c` runs it with the real WebView2 runtime, laid out as in
  the game (build lines at the top). On a Mac with build 367 (Wine 11.23, Apple Silicon), both
  pages showed in the game after 4 to 5 seconds: clicks, scrolling, typing, lists, a dialog and a
  picture upload worked, clicking the game gave it the keys back, a picked pose played, and the
  page came back after switching apps and after minimizing.
- Without WebView2, **Browse poses** is left as it is: its page hands the chosen pose to the game
  through WebView2's message channel, which a browser doesn't have.
- `REBORN_SOCIAL_BROWSER=0` in the environment turns this off. `check` reports it ("the Reborn
  Social button opens social.match3d.top in your web browser").
- `src/rebornmf/tests/socialtest.c` runs `social.c` against `fakesocial.c`, a stand-in with the
  same instructions after its window call (build lines at the top).

Since patch 1.3.2.

**Browse poses downloads** (since patch 1.4.0). A pose picked in Browse poses (build 366) reaches
the game as a WebView2 message (`use:` and the pose's id); the game closes the window and
downloads the pose with WinHTTP from `https://match3d.top/api/reborn/addons/v1/motion41/<id>`
into `%LOCALAPPDATA%\Match3D\PoseCache44`, then plays it. Under Wine that download failed at once
with `ERROR_WINHTTP_CANNOT_CONNECT`, so no pose ever played. `Match3D.Native.dll` hooks
`ws2_32`'s `connect` and `WSAConnect` for the whole game process and refuses connections to
anything but the computer itself and a few allowed addresses (the game's own traffic goes through
the launcher's relay on 127.0.0.1); it writes each decision to `.local/runtime-observation.jsonl`
as a `socket` event with `"blocked":true` or `false`. On Windows the pose downloads work, so the
filter doesn't stop WinHTTP there. Wine's WinHTTP calls `connect`, and the filter refuses it.

`rebornmf.dll` ([src/rebornmf/winhttp.c](../src/rebornmf/winhttp.c)) points `connect` in Wine's
`winhttp.dll` import table at a function that connects with `ConnectEx` instead, which the filter
doesn't hook. Only WinHTTP's connections change; everything else in the game still goes through
the filter. `REBORN_WINHTTP_CONNECTEX=0` turns this off. `check` reports "Browse poses can
download the poses you pick". `src/rebornmf/tests/winhttptest.c` puts a stand-in filter on
`connect` and downloads from a local web server with and without the fix (build lines at the top).

## What the patcher writes where

| What | Where |
| --- | --- |
| Wine 11.23 with the patched `ntdll.dll` | `<Lutris data>/runners/wine/wine-11.23-amd64-m3dr/` (patch 1.0: `wine-8.3-amd64/`) |
| DXVK 2.6.2 (if Lutris doesn't have it) | `<Lutris data>/runtime/dxvk/v2.6.2/` |
| Lutris entry | a row in `<Lutris data>/pga.db` (backed up first as `pga.db.m3dr-backup-<time>`) and `<Lutris config>/games/match3d-reborn-<time>.yml`. `update` rewrites the `.yml` only where it has to, after a backup (`.yml.m3dr-backup-<time>`) and only while Lutris is closed |
| Wine prefix | `~/Games/match3d-reborn-prefix/` by default; `rebornmf.dll` in its `system32` (and `ncrypt.dll` on Wine 8.3), registry keys, a drive letter, and `m3dr-patch.json` (patch and Wine version) |
| Microsoft Edge WebView2, only with `m3dr-patcher webview2` | `<prefix>/drive_c/Program Files (x86)/Microsoft/` (`EdgeWebView`, `EdgeUpdate`, `EdgeCore`); its installer goes to `~/.local/share/m3dr-linux-patcher/downloads/` (Mac: `~/Library/Application Support/m3dr-unix-patcher/downloads/`) and is deleted after the install (section 10) |
| On a Mac with WebView2 (patch 1.4.1 or newer) | the value `3DXChat.exe` = `--in-process-gpu --disable-gpu --disable-backgrounding-occluded-windows` in `HKLM\Software\Policies\Microsoft\Edge\WebView2\AdditionalBrowserArguments`, set by `rebornmf.dll` (section 10) |
| Page-aligned copies of the game's big DLLs | `<prefix>/drive_c/ProgramData/m3dr-dll-cache/`, made when the game first loads them (section 6) |
| Patch files and TV helper | `~/.local/share/m3dr-linux-patcher/` |
| The game, when the patcher downloads it | the ZIP in `~/Downloads` (deleted after unpacking if you say yes), the game in `~/Games/Match3D-Reborn` by default |
| Leftovers of cut-off TV lookups | deleted by `rebornmf.dll` while the game runs: `_ME*.tmp` folders in `<game folder>/.local/tv-tools-cache/extract-312/` (section 4) |
| A game stuck on version 303 | `<game folder>/Data/projectchat.client.json`, after asking, with a copy as `projectchat.client.json.before-m3dr-update-channel` (section 9) |

`<Lutris data>` is `~/.local/share/lutris` (Flatpak: `~/.var/app/net.lutris.Lutris/data/lutris`).
`<Lutris config>` is `~/.config/lutris` when that exists, otherwise `<Lutris data>`. The patcher
reads `lutris.conf` for a custom runner folder.

With the Flatpak Lutris, the game can't start host programs directly, so the TV helper is started
with `flatpak-spawn --host python3 ...`. That needs `python3` and `ffmpeg` on the host system.

## How "check" knows whether a game update broke something

`m3dr-patcher check` (and the end of every install and update) reads the game files and looks for
everything the DLL patches, without starting the game or changing anything:

- the Lutris entry's Wine, its `ntdll.dll`, its `WINE_SKIP_TLS_CALLBACKS` and
  `WINE_ALIGNED_DLL_CACHE`, the registered TV handlers and the page-aligned DLL copies;
- the release ID and the SHA-256 of `Match3D.Native.dll`, compared with the builds listed under
  `tested_runtime` in `manifest.json`;
- the two `videoApi = WinRT` instructions (the same byte pattern the DLL uses);
- the WASD movement code, the five Unity function pointers it calls and the two host checks the
  WASD fix skips, searched for with the same byte patterns the DLL uses;
- whether YouTube answers the game's video lookups: one lookup with the game's own yt-dlp
  (section 4, "YouTube's bot check"). Only `check` itself does this, not the check at the end of
  an install or update, and not with `--offline`.

On a Mac it also looks at the app, the launcher and the private Python and ffmpeg.

It then reads the newest game session in `rebornmf.log` and reports what the DLL actually did:
"TV video backend switched", "video picture bridge installed", "seeking added" (on Wine 11.23:
"Wine does it itself"), "WASD works in rooms you host", the texture size, how many TV links
opened and how many failed. If the game changed so that a fix no longer
applies, the DLL leaves that part alone (the game keeps working, just without that fix) and `check`
says which part.
