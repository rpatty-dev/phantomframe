<p align="center">
  <img src="res/icon.png" alt="PhantomFrame" width="200">
</p>

<h1 align="center">PhantomFrame</h1>

<h3 align="center">Your console runs GTA VI at 30 FPS. Your PC shows it at 60, 120 or 144.</h3>

<p align="center">
  A low-latency capture card viewer for Windows with real-time, motion-compensated frame generation on the GPU.<br>
  One native app, about 0.5 MB. No Python, no admin rights.
</p>

---

## Install

Download **[PhantomFrame-Setup.exe](https://github.com/rpatty-dev/phantomframe/releases/latest/download/PhantomFrame-Setup.exe)** and run it.

Or paste this into PowerShell:

```powershell
irm https://raw.githubusercontent.com/rpatty-dev/phantomframe/main/install.ps1 | iex
```

It installs to `%LOCALAPPDATA%\Programs\PhantomFrame` with a Start menu shortcut, and updates itself from GitHub releases. Remove it from **Settings → Apps**. `PhantomFrame.exe` on the release page also runs portable.

## Features

- **Smooth at any refresh rate.** The display drives the timing, and each refresh shows the frame for that exact moment: 30 fps becomes 60, 120 or your monitor's maximum.
- **Low latency.** Media Foundation capture, GPU motion search, flip-model presentation, optional tearing.
- **HUD-safe.** Static overlays, the minimap and map screens never wobble.
- **Vignette remover** with strength, radius and softness sliders.
- **Audio passthrough** from the capture card. It reconnects by itself if you switch speakers or headsets.
- **External frame-gen mode.** Shows real frames only in a stable window, so you can run your own separately installed frame-generation app on top. Nothing third-party is included.
- **Settings** save automatically to `%APPDATA%\PhantomFrame\PhantomFrame.ini`.

## Controls

| Key | Action |
|---|---|
| M / Home / Tab, or the **P.** button | settings |
| F11 / Alt+Enter / double-click | full screen |
| F | frame generation on/off |
| T | tearing (lowest latency) |
| R | full / limited RGB range |
| Esc | close settings, or quit |

Command line: `--list` (devices and modes), `--dev N`, `--mode N`, `--audio "name"`, `--noaudio`.

## How it works

1. **Capture** (`src/phantomframe.cpp`, capture thread): reads NV12 frames from the card at 60 Hz, drops the console's repeated frames, and timestamps each one from the card's own clock.
2. **Frame generation** (`src/shaders.hlsl`, D3D11 compute): NV12 → RGB, quarter-res block-matching motion search, median filter, then a warp to time *T* between the last two real frames. Static HUD pixels, the minimap and low-confidence areas fall back to the real frame.
3. **Presentation:** paced to the monitor's vblank, with one frame of latency at most.
4. **UI:** Direct2D overlay drawn straight onto the swap chain.

## Project layout

```
src/
  phantomframe.cpp   the app: capture, frame gen, pacing, UI, audio, updater
  shaders.hlsl       GPU shaders (compiled to bytecode at build time)
  installer.cpp      PhantomFrame-Setup.exe: install, update, uninstall
  version.h          version number used by the app, installer and updater
res/                 icon, manifest, resource scripts
tools/gen_shaders.cpp  build step: shaders.hlsl -> build/shaders.h
build.bat            builds everything into build/
install.ps1          one-line installer (also migrates old 1.x installs)
```

## Build

Requires MinGW-w64 (`g++` and `windres` on PATH). Run `build.bat`. It writes `build\PhantomFrame.exe` and `build\PhantomFrame-Setup.exe`.

To release: bump `src/version.h`, build, then attach both exes to a GitHub release tagged with that version. Installed copies pick it up automatically.

<p align="center"><sub>Made by <a href="https://percyweb.space">Percy</a>.</sub></p>
