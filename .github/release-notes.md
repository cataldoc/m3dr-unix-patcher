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

- **WASD works again in rooms you host.** Two game updates this month moved the game code the
  fix needs, so the fix switched itself off. It now finds that code by itself when the game
  starts, so updates that only move it around no longer break it.
- **Linux: more distributions covered.** The patcher now also checks the Linux libraries Wine
  needs (window, fonts, secure downloads, sound) and that each graphics card has a Vulkan
  driver, and installs what's missing with your distribution's package names.
  - **Arch:** installs the libraries Arch's Wine leaves optional, and says to update the system
    first when `pacman` can't download a package.
  - **Fedora:** recognises Fedora's own H.264 video codec (openh264), and mentions RPM Fusion
    only when video codecs are really missing.
  - **Debian:** suggests the Lutris Flatpak when Debian's Lutris package isn't available, and
    asks for the root password when `sudo` isn't set up.

See the [README](https://github.com/kinragiez/m3dr-unix-patcher#readme) for details.

## Files

| File | What it is |
| --- | --- |
| `m3dr-patcher` | the Linux patcher (bash; `.sha256` has its checksum, which each run compares itself with) |
| `m3dr-patcher-macos` | the Mac patcher (bash; `.sha256` likewise) |
| `m3dr-linux-patch.tar.gz` | the patch both download: DLLs, TV helper, settings (`.sha256` has its checksum) |
