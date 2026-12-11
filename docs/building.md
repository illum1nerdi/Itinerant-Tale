# Building Itinerant-Tale

Linux (and Steam Deck) builds and packages are in [linux.md](linux.md).

## Building (Windows)

**Requirements**

- [MSYS2](https://www.msys2.org/) with the MinGW-w64 toolchain:
  ```sh
  pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-SDL2
  ```
- Python 3.10 or newer (the tools use only the standard library)
- A *Vagrant Story* (USA) disc image

**Steps**

```sh
git clone --recursive https://github.com/illum1nerdi/Itinerant-Tale.git
cd Itinerant-Tale
git config core.hooksPath .githooks     # enables the game-data guard (contributors)

# Put your disc image here:
#   ISO/Vagrant Story (USA).bin
#   ISO/Vagrant Story (USA).cue

python -I tools/extract_disc.py          # disc image -> extracted/ (once)
python -I tools/gen_metadata.py          # configs/*.txt -> generated/vagrant_story_recomp.toml
cmake -S . -B build/game -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/game                # or: python -I tools/smoke.py --build ...
```

**Running**

```sh
build/game/ps1recomp/ps1Runtime/ItinerantTale.exe --config configs/vagrant_story.toml
```

The game draws with Vulkan by default. If Vulkan isn't available it falls back to OpenGL on its own, and `--renderer opengl` forces OpenGL. No Vulkan SDK is needed to build or run.

The Vulkan presenter's shaders (`ps1recomp/ps1Runtime/shaders/`) are compiled to SPIR-V at build time when `glslangValidator` is installed (`pacman -S mingw-w64-x86_64-glslang`). Without it, the build uses the pre-built copies in `shaders/spv/`. After changing a shader, run `cmake --build build/game --target update_spirv` and commit the refreshed headers.

The game starts borderless full screen with integer scaling. `--windowed` (or `PS1_DISPLAY_MODE=windowed`) opens a `PS1_WINDOW_SCALE` x 800x600 window instead (on a scaled desktop, 125% / 150% ..., it grows by the scale factor, in whole multiples of 320x240), and `--scaling integer|fit` (or `PS1_SCALING`) picks the scaling; <kbd>F11</kbd> / <kbd>Alt</kbd>+<kbd>Enter</kbd> and <kbd>F7</kbd> switch them in game. `tools/smoke.py` always runs windowed at 800x600. `PS1_SHOT_WINDOW=1` (with `tools/smoke.py`) also saves what the window shows, at its size, as `shots/win_<vblank>.png`.

`--filter none|bilinear|scanlines|crt|lcd` (or `PS1_FILTER`) picks the screen filter; <kbd>F3</kbd> cycles it in game. The CRT filter's screen curvature is `PS1_CRT_CURVATURE` (0 flat, the default, to 1), or <kbd>F5</kbd> / <kbd>Shift</kbd>+<kbd>F5</kbd> in game. For screenshots of the filters, `PS1_SHOT_FILTERS=all` (with `tools/smoke.py`) writes each shot through every filter as `shots/filt_<vblank>_<filter>.png`, all from the same frame, at `PS1_SHOT_FILTER_SIZE` (default 1280x960). "none" is skipped, since `disp_*` already shows it. `crt@<0..1>` entries, such as `PS1_SHOT_FILTERS=crt@0,crt@0.5,crt@1`, capture the CRT at those curvatures (`filt_<vblank>_crt-c0.5.png`). `--signal rgb|component|svideo|composite|rf` (or `PS1_SIGNAL`; <kbd>F6</kbd> in game) emulates the video cable before the filter. `PS1_SHOT_SIGNALS=all` (or a list such as `rgb,composite`) shoots each of those filters through each signal as `filt_<vblank>_<filter>+<signal>.png`; with no `PS1_SHOT_FILTERS` it uses the current filter, "none" included.

The GPU draws in the console's 15-bit colour, bit for bit, with the PS1's 4x4 dither. Settings > Video > Dithering offers "Original" and "High-res dither" (`[display] dithering = "original"|"high_res"` in settings.toml, `PS1_DITHERING`); some dither is always on. For A/B debugging only (not in Settings, no hotkey): `--true-color` or `PS1_TRUE_COLOR=1` keeps 8 bits per channel for shading and blending with no dither, so gradients and fades don't band (VRAM still holds 15-bit words for everything the game reads back), and `--dither auto|on|off` (or `PS1_DITHER`) forces the pattern. Old settings files with `true_gradient`, `true_color` or `dither` load as Original.

To check that a GPU change leaves the picture bit for bit the same, `PS1_GPU_RECORD=<path>.gpurec` records the GPU's whole input during a run (cap `PS1_GPU_RECORD_MB`, default 2048), and `tools/gpu_replay.cpp` (build line in its header) replays it through a given GPU version, printing a VRAM hash per VBlank, or writing the display at chosen VBlanks with each colour option. A recording holds the game's textures and screens, so it is game data: keep it outside the repository (the guard refuses it).

Put `C:\msys64\mingw64\bin` first on your `PATH`, or run from an MSYS2 MinGW shell. `tools/smoke.py` runs the game for a fixed time and saves screenshots and a log summary under `runs/`. It's the quickest way to see how far the game currently gets.

## Repository layout

| Path | Contents |
|---|---|
| `ps1recomp/` | The runtime (CPU interpreter, HLE, GPU, SPU, CD-ROM), from upstream ps1-recomp plus our changes (GPL-3.0-or-later). The recompiler is archived at tag `archive/recompiler-2026-12-08`. |
| `tools/` | Disc extractor, MIPS disassembler, overlay-base finder, build and smoke-test scripts, game-data guard |
| `configs/` | Game config and extra function entry points |
| `generated/` | Interpreter metadata (`*.toml`: hooks, HLE, patches, overlays). Only the TOML is tracked. |
| `assets/` | Shipped assets. These are original or AI-generated only, each with provenance in `MANIFEST.toml`. |
| `docs/` | Research notes, including [references.md](references.md) |

## Keeping the repo free of game data

The repository is public, so copyrighted game material must never enter it. A commit and push hook ([tools/guard_game_data.py](../tools/guard_game_data.py)) blocks the following:

- disc images
- extracted files
- recompiled code
- saves
- files that match sectors of the disc image

UI that needs the game's real art is built **at runtime from your disc** into `game_assets/`, which is ignored and never shipped. See [assets/README.md](../assets/README.md).
