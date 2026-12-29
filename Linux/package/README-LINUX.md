# MFG SUPER MOTION for Linux

Frame generation for games on Linux, with the Windows app's own two generators:

- **SMAI** - our neural network (new on Linux in 1.1.6; the very network of the Windows app, on any card by Vulkan)
- **SMFG** - the light one, for every card

Both make **x2 to x12**, or **Adaptive** (frames shown at an even beat of the FPS you choose). There is **Adaptive Motion
Learning** too, and **Super Video** for video files, with either of the two.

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
2. In the app, choose **SMAI** or **SMFG**, the multiplier (x2-x12) or Adaptive, then press **START MOTION**.
3. Start the game. The app shows the game's FPS, the FPS shown, and which generator makes the frames.

The settings can be changed while the game runs - the layer picks them up within a second. **STOP MOTION** (or
closing the app) turns the generator off; the game keeps running as it is.

### SMAI or SMFG?

SMAI's frames are the better ones, SMFG's cost the card less. Under SMAI you choose the network:

- **Auto** - the full one on cards with AI cores (GeForce RTX, Radeon RX 7000 and 9000, Intel Arc), the light one on every other card
- **SMAI 1.2** - the full network (on GeForce RTX it runs on the Tensor Cores)
- **SMAI 1.2 lite** - about half the work, for the other cards and for high multipliers

A small card has the game and the network to do at once. Where SMAI takes much of its time, the layer tries the lighter choice for a
moment (the light network, then SMFG) and keeps it only if the game is clearly faster with it. The app shows which one makes the
frames, and `~/.cache/mfgsm/layer.log` says why. A new installation starts on SMAI if the PC has a graphics card of its own, and on
SMFG if it has only the processor's graphics (handhelds, small laptops).

Tips:
- Lock the game's FPS (in the game, or with MangoHud `fps_limit`) to a steady number: x3 at 60, x6 at 30, and so on. On graphics that
  do one thing at a time (Intel's), this matters most: frames in between have to wait while the game keeps the card full.
- V-Sync on or off both work; off has the least delay.
- From 1.1.6 on MangoHud, Steam's overlay and vkBasalt draw on the game's own frames, before the generator. MangoHud's FPS is
  therefore the **game's own**; the FPS you see on the screen are in the app, and in the layer's own **FPS counter**.

## Adaptive Motion Learning

The same as on Windows: turn it on, play, and the app learns how the game's picture follows your mouse or stick
(its delay and sensitivity), so SMFG knows where the picture goes in fast turns (SMAI finds it by itself). What it learns is kept per game
and listed in Settings. On Linux it learns without lines on the game's screen (as with "Study guide" off on Windows). It hears
the mouse and keys of X11 games and every Proton game (XWayland), and every gamepad.

## What is not on Linux

- **DLSS MFG** and **XeSS MFG**: NVIDIA and Intel ship their frame generation for Windows only.
- The Windows window-capture options (capture API, window mode, crop, cursor, VRR switch, HDR, RTSS limit): the layer is
  in the game, there is no window to capture.

## Something is wrong?

Please send `~/.cache/mfgsm/layer.log` with your report (the app's feedback page, or a GitHub issue): it says which
card, which driver, which generator, and what the layer did.

To play one game without the layer while "Every Vulkan game" is on: `DISABLE_MFGSM=1 %command%`.

## Remove

```bash
./uninstall.sh
```

## Files

| What | Where |
|---|---|
| App | `~/.local/share/mfg-super-motion/app` |
| Layer | `~/.local/share/mfg-super-motion/layer/libmfgsm_vk.so` + `~/.local/share/vulkan/implicit_layer.d/VkLayer_mfgsm.json` |
| SMAI's networks | `~/.local/share/mfg-super-motion/layer/ai/` |
| Layer settings (written by the app) | `~/.config/mfgsm/mfgsm.conf` |
| Layer log / status | `~/.cache/mfgsm/layer.log`, `~/.cache/mfgsm/status` |

Official downloads: https://www.mfgsm.com/ · https://github.com/NODIX-TECH/MFG-SUPER-MOTION — made by NODIX TECH.
