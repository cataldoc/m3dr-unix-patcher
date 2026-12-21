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

- **Reborn Social and Browse poses open inside the game on a Mac.** The Mac setup can now install
  Microsoft Edge WebView2 for the game: a new install asks, and later the app **Match3D Reborn
  Setup** offers **Reborn Social inside the game (WebView2)**. It's a 295 MB download from
  Microsoft and takes about 1.3 GB. Wine for macOS can't show Edge's page itself, so the patch
  draws it in the game and passes your clicks, scrolling and typing on to it. A page takes a few
  seconds to show the first time. The poses you pick in Browse poses play too.
- **No more false warning about Browse poses downloads.** When a TV started, the check could say
  "a Browse poses download couldn't reach match3d.top" although nothing was wrong.
- Tested with game build 367.

See the [README](https://github.com/kinragiez/m3dr-unix-patcher#readme) for details.

## Files

| File | What it is |
| --- | --- |
| `m3dr-patcher` | the Linux patcher (bash; `.sha256` has its checksum, which each run compares itself with) |
| `m3dr-patcher-macos` | the Mac patcher (bash; `.sha256` likewise) |
| `m3dr-linux-patch.tar.gz` | the patch both download: DLLs, TV helper, settings (`.sha256` has its checksum) |
