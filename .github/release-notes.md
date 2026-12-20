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

- **Reborn Social and Browse poses open inside the game** (Linux). The patcher can now install
  Microsoft Edge WebView2 for the game, with the setting Wine needs to draw it: a new install
  asks, and `./m3dr-patcher webview2` in the game folder does it later. It's a 295 MB download
  from Microsoft and takes about 1.3 GB. With it, the poses you pick in Browse poses play too.
  Without it, Reborn Social still opens in your web browser. The Mac setup doesn't offer it yet.
- **The check tests YouTube lookups** (Linux). It looks up one YouTube video the way a TV does
  and says whether YouTube answers, or refuses your internet connection with "confirm you're not
  a bot", which no patch can change. `./m3dr-patcher report` saves the result too.
- Tested with game build 366.

See the [README](https://github.com/kinragiez/m3dr-unix-patcher#readme) for details.

## Files

| File | What it is |
| --- | --- |
| `m3dr-patcher` | the Linux patcher (bash; `.sha256` has its checksum, which each run compares itself with) |
| `m3dr-patcher-macos` | the Mac patcher (bash; `.sha256` likewise) |
| `m3dr-linux-patch.tar.gz` | the patch both download: DLLs, TV helper, settings (`.sha256` has its checksum) |
