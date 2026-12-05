# Itinerant-Tale

**A native PC port of *Vagrant Story* (PS1, 2000), made by static recompilation.**

Itinerant-Tale translates the original PlayStation game code into C++ ahead of time. It then runs that code against a reimplementation of the PS1 hardware. The result is a standalone Windows program, not an emulator running a disc. With native code underneath, we can go beyond the original hardware's limits.

Planned enhancements:

- **Widescreen**, with true wide rendering rather than a stretched picture
- **60 fps**
- **Modern controller support:** button prompts match your device (Xbox, PlayStation, Switch, keyboard), and prompts don't flicker when you bump the mouse
- **HUD and UI improvements**
- **Faster load times**

> **You need your own copy of the game.** This repository contains **no** Square Enix code, art, audio or data. You supply a disc image of *Vagrant Story* (USA, SLUS-01040), and everything game-specific is generated from it on your own machine.

## Status

Early development. The game is **not playable yet**.

| Milestone | State |
|---|---|
| Recompiler framework builds and runs on Windows (MinGW) | ✅ Done |
| Boot executable recompiled; overlay memory map verified | ✅ Done |
| Boot code runs (heap, CD init, first GPU draw) | ✅ Done |
| Interrupt delivery so VSync and CD loading can proceed | 🔧 In progress |
| Title screen | ⏳ Next |
| New Game → first area | ⏳ |
| Controller support and device-matched button prompts | ⏳ Top priority once in-game |
| Widescreen, 60 fps, faster loading, HUD | ⏳ |

The full plan is in [ROADMAP.md](ROADMAP.md). Dated progress notes are in [PROGRESS.md](PROGRESS.md).

## How it works

```
Your disc image (.bin/.cue)
      │  tools/extract_disc.py
      ▼
extracted/            boot EXE + overlays (local only, never committed)
      │  ps1Analyzer
      ▼
generated/*.toml      function addresses and library signatures (metadata only)
      │  ps1Recomp
      ▼
recompiled_out.cpp    MIPS R3000A → C++ (local only, never committed)
      │  + ps1Runtime (SDL2 + OpenGL: GPU, SPU, CD-ROM, GTE, BIOS HLE)
      ▼
ItinerantTale.exe
```

The recompiler and runtime come from [ps1-recomp](https://github.com/PS1Recomp/ps1-recomp), vendored in [`ps1recomp/`](ps1recomp/) and extended here: a Windows port and Vagrant Story–specific fixes. The game-specific parts are the overlay memory map, the config, the patches and the enhancements. They live in [`configs/`](configs/), [`tools/`](tools/) and the runtime.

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

python -I tools/regen.py --build        # extract → analyze → recompile → build
```

**Running**

```sh
build/game/ps1recomp/ps1Runtime/ItinerantTale.exe --config configs/vagrant_story.toml
```

Put `C:\msys64\mingw64\bin` first on your `PATH`, or run from an MSYS2 MinGW shell. `tools/smoke.py` runs the game for a fixed time and saves screenshots and a log summary under `runs/`. It's the quickest way to see how far the game currently gets.

## Repository layout

| Path | Contents |
|---|---|
| `ps1recomp/` | The recompiler and runtime, from upstream ps1-recomp plus our changes (GPL-3.0-or-later) |
| `tools/` | Disc extractor, MIPS disassembler, overlay-base finder, build and smoke-test scripts, game-data guard |
| `configs/` | Game config and extra function entry points |
| `generated/` | Recompiler output. Only `*.toml` metadata is tracked. |
| `assets/` | Shipped assets. These are original or AI-generated only, each with provenance in `MANIFEST.toml`. |
| `docs/` | Research notes, including [docs/references.md](docs/references.md) |

## Keeping the repo free of game data

The repository is public, so copyrighted game material must never enter it. A commit and push hook ([tools/guard_game_data.py](tools/guard_game_data.py)) blocks the following:

- disc images
- extracted files
- recompiled code
- saves
- files that match sectors of the disc image

UI that needs the game's real art is built **at runtime from your disc** into `game_assets/`, which is ignored and never shipped. See [assets/README.md](assets/README.md).

## Built with Claude

Itinerant-Tale is developed with [Claude Code](https://claude.com/claude-code), Anthropic's AI coding agent, working alongside the project's maintainer. Claude does most of the work: reverse-engineering the game's MIPS code, porting the framework to Windows, writing the tooling, and researching how other PS1 recompilation projects solved the same problems. The work runs in long autonomous sessions guided by [ROADMAP.md](ROADMAP.md). Each step is checked against real runs and screenshots, and the maintainer sets the direction and makes the design calls.

This setup lets a small project take on a large reverse-engineering job. Every change and every decision is in the git history and [PROGRESS.md](PROGRESS.md) if you want to see how it was done.

## Thanks

This project stands on the work of the PS1 preservation and recompilation community. Special thanks to:

- **[ps1-recomp](https://github.com/PS1Recomp/ps1-recomp)** by Italo Dell Areti: the static recompiler and runtime this project is built on.
- **[rood-reverse](https://github.com/ser-pounce/rood-reverse)** by ser-pounce: a decompilation of *Vagrant Story*. Its function names and research made understanding the game's code much faster.
- **[RecompOne](https://github.com/BlackLabelHQ/RecompOne)**: its interrupt-delivery and overlay-dispatch designs guide our runtime work.
- **[psxrecomp](https://github.com/mstan/psxrecomp)** by mstan: another PS1 recompiler, and a useful reference for overlays and hardware timing.
- **[recomp-ui](https://github.com/RetroPortingToolKit/recomp-ui)**: a UI framework for recompilation projects.
- **[vagrantstory_recomp](https://github.com/riotashley81-jpg/vagrantstory_recomp)** and **[VagrantStory-Port](https://github.com/AliGothenburg/VagrantStory-Port)**: other *Vagrant Story* port efforts. They showed where the hard problems are.
- **[Macross VF-X2 Recomp](https://github.com/Tzeentchnet/Macross-VFX2-Recomp)**, **[DisruptorRecomp](https://github.com/RecompTeam/DisruptorRecomp)** and **[Simpsons Wrestling Recompiled](https://github.com/TekRantGaming/simpsons-wrestling-recompiled)**: fellow PS1 recompilation ports with practical answers to widescreen, frame-rate and loading problems.
- The **[psx-spx](https://psx-spx.consoledev.net/)** hardware documentation, and the libraries this project uses: SDL2, {fmt}, toml11, ELFIO and GoogleTest.

Most of these projects are used as **references only**: we study ideas and documented facts and write our own code. Code from other projects is used only where its license allows it, with attribution. See [THIRD_PARTY.md](THIRD_PARTY.md) for the exact list and licenses.

## License

Itinerant-Tale is licensed under the [GNU General Public License v3.0](LICENSE). Third-party components keep their own licenses; see [THIRD_PARTY.md](THIRD_PARTY.md).

*Vagrant Story* is a trademark of Square Enix. This project isn't affiliated with or endorsed by Square Enix. It contains no game data, and you must own the game to use it.
