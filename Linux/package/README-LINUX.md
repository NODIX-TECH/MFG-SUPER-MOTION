# MFG SUPER MOTION for Linux

Frame generation for games on Linux, with **SMFG** (the same generator as the Windows app) – **x2 to x6**, or
**Adaptive** (frames shown at an even beat of the FPS you choose), **Adaptive Motion Learning**, plus **Super Video**
for video files (SMFG, or **SMFG AI** - the same network as on Windows, through ncnn on any card by Vulkan).

## What you need

- 64-bit Linux with glibc 2.35 or newer (Ubuntu 22.04+, Debian 12+, Fedora 36+, Arch, SteamOS 3, Mint 21+, Pop!_OS 22.04+)
- A graphics driver with Vulkan (Mesa for AMD/Intel, the NVIDIA driver for NVIDIA)
- For Super Video: `ffmpeg`

## Install

```bash
tar xzf mfg-super-motion-linux-x64.tar.gz
cd mfg-super-motion-linux-x64
./install.sh
```

Then open **MFG SUPER MOTION** from your app menu (or run `mfg-super-motion`).

## Use it in a game

On Linux the generator works **inside the game** (a Vulkan layer). It works with native Vulkan games, and with
every game Proton runs (DirectX 9, 10, 11 and 12 all become Vulkan through DXVK / VKD3D-Proton).

1. In Steam: right-click the game > **Properties** > **Launch Options**, and paste: `MFGSM=1 %command%`
   (or turn on **Every Vulkan game** in the app, then log out and back in).
2. In the app, choose the multiplier (x2–x6) or Adaptive, then press **START MOTION**.
3. Start the game. The app shows the game's FPS and the FPS shown.

The settings can be changed while the game runs – the layer picks them up within a second. **STOP MOTION** (or
closing the app) turns the generator off; the game keeps running as it is.

Tips:
- Lock the game's FPS (in the game, or with MangoHud `fps_limit`) to a steady number: x3 at 60, x6 at 30, and so on.
- Use the game's own V-Sync off; the layer paces the frames itself.

## What is not on Linux

- **DLSS MFG** and **XeSS MFG**: NVIDIA and Intel ship their frame generation for Windows only.
- **SMFG AI** for live games (needs DirectML; on Windows its live switch is hidden too - too heavy).
- Adaptive Motion Learning's lines on the game screen (the study): on Linux it learns without them, as with
  "Study guide" off on Windows. It hears the mouse and keys of X11 games and every Proton game (XWayland), and
  every gamepad.

## Adaptive Motion Learning

The same as on Windows: turn it on, play, and the app learns how the game's picture follows your mouse or stick
(its delay and sensitivity), so SMFG knows where the picture goes in fast turns. What it learns is kept per game
and listed in Settings.
- The Windows window-capture options (capture API, window mode, crop, cursor, VRR switch, HDR, RTSS limit).

## Remove

```bash
./uninstall.sh
```

## Files

| What | Where |
|---|---|
| App | `~/.local/share/mfg-super-motion/app` |
| Layer | `~/.local/share/mfg-super-motion/layer/libmfgsm_vk.so` + `~/.local/share/vulkan/implicit_layer.d/VkLayer_mfgsm.json` |
| Layer settings (written by the app) | `~/.config/mfgsm/mfgsm.conf` |
| Layer log / status | `~/.cache/mfgsm/layer.log`, `~/.cache/mfgsm/status` |

To turn the layer off for one game even with "Every Vulkan game" on: `DISABLE_MFGSM=1 %command%`.

Official downloads: https://www.mfgsm.com/ · https://github.com/NODIX-TECH/MFG-SUPER-MOTION — made by NODIX TECH.
