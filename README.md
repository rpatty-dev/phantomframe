<p align="center">
  <img src="res/icon.png" alt="PhantomFrame" width="180">
</p>

<h1 align="center">PhantomFrame</h1>

<p align="center">
  <b>Play 30 FPS console games at 60, 120 or 144 FPS on your PC.</b><br>
  Real-time frame generation for any HDMI capture card. Built for GTA VI.
</p>

<p align="center">
  <a href="https://github.com/rpatty-dev/phantomframe/releases/latest"><img src="https://img.shields.io/github/v/release/rpatty-dev/phantomframe?label=download" alt="Latest release"></a>
  <a href="https://github.com/rpatty-dev/phantomframe/releases"><img src="https://img.shields.io/github/downloads/rpatty-dev/phantomframe/total" alt="Downloads"></a>
  <img src="https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-blue" alt="Windows 10 and 11">
  <a href="https://github.com/sponsors/rpatty-dev"><img src="https://img.shields.io/badge/sponsor-%E2%9D%A4-ea4aaa" alt="Sponsor"></a>
</p>

---

PhantomFrame is a low-latency capture card viewer for Windows. Plug your PS5 or Xbox Series X|S into a capture card, open PhantomFrame, and it fills in the missing frames on your GPU so a 30 FPS game looks smooth on a high refresh rate monitor.

One native app, about 0.5 MB. No Python, no drivers, no admin rights.

## Download

Get **[PhantomFrame-Setup.exe](https://github.com/rpatty-dev/phantomframe/releases/latest/download/PhantomFrame-Setup.exe)** and run it.

Or install from PowerShell:

```powershell
irm https://raw.githubusercontent.com/rpatty-dev/phantomframe/main/install.ps1 | iex
```

It installs to `%LOCALAPPDATA%\Programs\PhantomFrame`, adds a Start menu shortcut and updates itself from GitHub releases. Uninstall from **Settings → Apps**. Prefer portable? Grab `PhantomFrame.exe` from the release page.

## Features

- **30 → 60 / 120 / 144 FPS.** Motion-compensated frame interpolation, timed to your monitor's refresh so every frame lands at the right moment.
- **Low input lag.** Media Foundation capture, GPU motion search, flip-model presentation and optional tearing.
- **HUD-safe.** Static overlays, minimap and menus stay sharp and never wobble.
- **Vignette remover** with strength, radius and softness controls.
- **Audio passthrough** from the capture card, reconnecting automatically when you switch headsets or speakers.
- **External frame-gen mode.** Shows real frames only, in a stable window, so you can layer your own frame-generation tool on top.
- **Works with most capture cards** that show up as a webcam (UVC): Elgato, AVerMedia, cheap USB HDMI dongles and more.
- **Settings save automatically** to `%APPDATA%\PhantomFrame\PhantomFrame.ini`.

## Controls

| Key | Action |
|---|---|
| M / Home / Tab, or the **P.** button | Settings |
| F11 / Alt+Enter / double-click | Full screen |
| F | Frame generation on/off |
| T | Tearing (lowest latency) |
| R | Full / limited RGB range |
| Esc | Close settings, or quit |

Command line: `--list` (devices and modes), `--dev N`, `--mode N`, `--audio "name"`, `--noaudio`.

## How it works

1. **Capture:** reads NV12 frames from the card at 60 Hz, drops the console's duplicate frames and timestamps each real one from the card's clock.
2. **Frame generation:** a D3D11 compute pipeline converts NV12 to RGB, runs a quarter-resolution block-matching motion search, filters the motion field, then warps between the last two real frames. HUD pixels and low-confidence areas fall back to the real frame.
3. **Presentation:** paced to the monitor's vblank with at most one frame of latency.
4. **UI:** a Direct2D overlay drawn straight onto the swap chain.

## Project layout

```
src/
  phantomframe.cpp     the app: capture, frame gen, pacing, UI, audio, updater
  shaders.hlsl         GPU shaders, compiled to bytecode at build time
  installer.cpp        PhantomFrame-Setup.exe: install, update, uninstall
  version.h            version shared by the app, installer and updater
res/                   icon, manifest, resource scripts
tools/gen_shaders.cpp  build step: shaders.hlsl -> build/shaders.h
build.bat              builds everything into build/
install.ps1            one-line PowerShell installer
```

## Build from source

Needs MinGW-w64 (`g++` and `windres` on PATH). Run `build.bat` and you get `build\PhantomFrame.exe` and `build\PhantomFrame-Setup.exe`.

To release, bump `src/version.h`, build, and attach both exes to a GitHub release tagged with that version. Installed copies update automatically.

## FAQ

**Does it add input lag?** At most one frame at your monitor's refresh rate. Turn on tearing (T) for the lowest latency.

**Which games work?** Any game capped at 30 FPS on console: GTA VI, Red Dead Redemption 2, and other 30 FPS titles on PS5, Xbox or Switch.

**Do I need a powerful GPU?** No. Any DirectX 11 GPU from the last several years handles 1080p.

## Support

If PhantomFrame makes your games smoother, consider **[sponsoring on GitHub](https://github.com/sponsors/rpatty-dev)**. Bug reports and ideas go in [Issues](https://github.com/rpatty-dev/phantomframe/issues).

<p align="center"><sub>Made by <a href="https://github.com/rpatty-dev">rpatty-dev</a>.</sub></p>
