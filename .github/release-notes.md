## Install

**Linux:** open a terminal, paste this line and press Enter:

```bash
curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher && bash m3dr-patcher
```

**Mac** (test version, Intel or Apple Silicon): open Terminal, paste this line and press Enter:

```bash
curl -fLO https://github.com/kinragiez/m3dr-unix-patcher/releases/latest/download/m3dr-patcher-macos && bash m3dr-patcher-macos
```

The patcher downloads the game (about 9 GB) from the developers' server, sets everything up and
offers to start the game. On Linux, press Enter to take the suggested answer to
each question. Already installed? The same line checks your setup and offers to update it.

On a Mac, everything after that line happens in Mac windows: the first one lists what will be
added to the Mac, and nothing changes before you click **Set up**. Later, the app
**Match3D Reborn Setup** checks and updates the setup without Terminal.

## What's new

- **New players get the whole game.** Since December 2026 the website's **Download for Windows**
  ZIP holds only the game's launcher. The patcher now downloads the full game (about 9 GB) from
  the developers' server, also into a game folder that has only the launcher. On a Mac, click
  **Download** in the setup window.
- **Games stuck on version 303 update again.** Such a game still asks the developers' old update
  server. After you say yes, the patcher makes the developers' own fix: it changes two lines in
  the game's `Data/projectchat.client.json` and keeps a copy of the old file. The next start
  updates the game.
- **TVs play live streams** (Twitch, YouTube live). A live TV stops for about 3 seconds right
  after it starts, and a Twitch ad shows a grey or garbled picture until the stream comes back.
- **Long videos play.** A video starts within a few seconds and plays while it downloads, so a
  long one no longer says "video unavailable" after 45 seconds.
- **TVs no longer stop for good.** A TV lookup that was cut off (the game closed during it, or it
  took too long) left a folder behind, and from then on every TV said "video unavailable". The
  patch now deletes that folder by itself while you play.
- **The launcher's "Play automatically after updating" box shows its tick.** The box always worked,
  but under Wine it looked empty whether it was on or off. The patch adds fonts that have the tick
  to Wine's font fallback (on Linux, DejaVu Sans, Noto Sans Symbols2 or FreeSans needs to be
  installed; most systems have one).
- **TV and WASD fixes work with game builds .326 and .355.** These game updates changed code both
  fixes need; the fixes find it again.

See the [README](https://github.com/kinragiez/m3dr-unix-patcher#readme) for details.

## Files

| File | What it is |
| --- | --- |
| `m3dr-patcher` | the Linux patcher (bash; `.sha256` has its checksum, which each run compares itself with) |
| `m3dr-patcher-macos` | the Mac patcher (bash; `.sha256` likewise) |
| `m3dr-linux-patch.tar.gz` | the patch both download: DLLs, TV helper, settings (`.sha256` has its checksum) |
