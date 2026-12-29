# The Linux engine (as of 1.1.6)

A Vulkan layer inside the game (`VK_LAYER_MFGSM_frame_generation`) and a program for video files. The app is the Windows one built for
`linux-x64`; it writes `~/.config/mfgsm/mfgsm.conf`, reads `~/.cache/mfgsm/status`, and the layer says what it does in
`~/.cache/mfgsm/layer.log`.

## Files

| | |
|---|---|
| `engine/layer.cpp` | the layer: what it asks the card for, the calls it stands in for, settings |
| `engine/layer_show.inl` | how frames are taken, made and shown (1.1.6; its head explains it): the game draws into the layer's own pictures; one thread sees them done, one makes the frames in between, one shows each at its moment |
| `engine/msm_vk.h` | SMFG on Vulkan, from `Engine/msm_fg.h`'s own shaders; `tri_vk.inl`: SMT |
| `engine/smai_vk.h`, `smai_vk.hlsl` | SMAI's network, run from the Windows engine's own `.onnx` files; `smai_draw.inl` its frames; `smai_card.h` what the card is asked for |
| `engine/smsr_vk.h`, `small_vk.h`, `counter_*` | SMSR; the small brightness picture (scene cuts, motion learning); the FPS counter |
| `engine/aml_*.h/.inl`, `engine/compat` | what `Engine/sm_learn.inl` (Adaptive Motion Learning, shared with Windows) leans on |
| `engine/video.cpp` | `mfgsm-video`: Super Video, through ffmpeg |
| `engine/spirv/` | the shaders, made on Windows by `build-win.cmd` (needs `third_party/dxc`) |

## Build and test

1. `build-win.cmd` - the shaders, and the same layer as a Windows DLL (`out-win/`) to test on a real card: `vkgame.exe` is a stand-in game, `vkbench.exe`
   frames in, frames out and what they cost. `MFGSM_DIRECT=<the DLL>` puts the layer into `vkgame.exe` without the Vulkan loader. `tests/hdrlayer.py <scratch folder>` - a game in HDR10 and in
   scRGB under it, on a screen in HDR: the frames against what the game drew.
2. `wsl/build.sh` in Ubuntu (WSL) - the real files, `out-linux/`: `libmfgsm_vk.so`, `mfgsm-video`, `ai/`. They must not ask for more than GLIBC 2.35.
3. In Ubuntu: `wsl/show-test.sh` (the layer through the real loader, one line), `smai-check.sh`, `overlay-check.sh` (beside another layer that draws),
   `aml-live.sh`, `ai-test.sh` (videos), `app-shot.sh`, `app-picks.sh`, `app-game.sh` (the app itself, with pictures).

Ubuntu here draws with the processor (llvmpipe): it shows that things work, not how fast. What a real AMD or Intel card on Linux does, only users can tell:
their `layer.log` says the card, the driver, the queues, who made the frames and why.

## Settings (`mfgsm.conf`)

`enabled`, `mode` (0 fixed, 1 adaptive), `multiplier` (2-12), `target` (adaptive FPS), `flow`, `search`, `ai` (1: SMAI), `ai_model` (0 by the card, 4 SMAI 1.2,
5 SMAI 1.2 lite), `tri` and `tri_*` (SMT), `smsr`, `smsr_strength`, `counter`, `counter_size`, `counter_pos`, `scene_cuts`, `aml`, `aml_flow`, `game`, and
the pacing ones: `smooth`, `low_latency`, `fixed_beat`, `vrr`, `screen_limit`.

For tests: `MFGSM_CONFIG`, `MFGSM_LOG`, `MFGSM_STATUS` (other places for the files), `MFGSM_AI` (another folder of networks), `MFGSM_TRACE` (every frame
shown, and when), `MFGSM_SEEN` (when it was on the screen), `MFGSM_DUMP` (a made frame and its two neighbours as pictures), `MFGSM_PLAIN=1|2` (as a card without
half floats / without matrix units).
