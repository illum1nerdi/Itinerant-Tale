# Itinerant-Tale

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**A native PC port of *Vagrant Story* (PS1, 2000), built on a cached MIPS interpreter.**

Itinerant-Tale runs the original PlayStation game code from your own disc through a cached R3000A interpreter, against a reimplementation of the PS1 hardware. No translation of the game's code is shipped. It is a purpose-built port, not a general emulator, so it can go beyond the original hardware's limits. (An earlier static-recompilation approach is archived at git tag `archive/recompiler-2026-12-08`; it is not built.)

Planned enhancements:

- **Widescreen**, with true wide rendering rather than a stretched picture, and an optional HUD and menu layout that uses the full width
- **60 fps**, plus optional frame generation (FSR 3)
- **Modern controller support:** button prompts match your device (Xbox, PlayStation, Switch, keyboard), and prompts don't flicker when you bump the mouse
- **A Vulkan renderer** with higher internal resolutions, and OpenGL as a fallback
- **No more wobble (optional):** PGXP-style sub-pixel precision and perspective-correct textures, or the original PS1 look if you prefer it
- **Screen filters:** bilinear, scanlines, CRT and LCD
- **Faster load times** and **fast forward**
- **A settings menu on the title screen** for every port feature, fully usable with a controller
- **Save states**, plus debug tools for testing (warp, full inventory, max stats)
- **Android**, including dual-screen handhelds, with the map and status shown on the second screen

> **You need your own copy of the game.** This repository contains **no** Square Enix code, art, audio or data. You supply a disc image of *Vagrant Story* (USA, SLUS-01040), and everything game-specific is generated from it on your own machine. BIN/CUE, CHD, ECM, CloneCD (CCD/IMG/SUB), Alcohol (MDS/MDF) and PBP images all work; the game checks yours against the known-good dumps and tells you if it is the wrong disc, a bad dump, or a 2048-byte ISO that lacks the audio and movie sectors (`ps1disc verify <image>` does the same from the command line).

## Status

Early development. The game is **not playable yet**.

| Milestone | State |
|---|---|
| Runtime framework builds and runs on Windows (MinGW) | ✅ Done |
| Boot executable loaded; overlay memory map verified | ✅ Done |
| Boot code runs (heap, CD init, first GPU draw) | ✅ Done |
| Interrupts delivered to the game (VSync runs at 60 Hz) | ✅ Done |
| CD reads through the game's streaming library (title program loads) | ✅ Done |
| Overlays loaded and run (title program runs) | ✅ Done |
| Intro movie plays with correct colour (CD streaming and MDEC video decoding) | ✅ Done |
| Title screen and menu (Sound / New Game / Continue); Start skips the movie | ✅ Done |
| Vulkan presenter, with automatic fallback to OpenGL | ✅ Done |
| New Game → first area (the field engine runs and loads its textures; the scene is not visible yet) | 🔧 In progress |
| Controller support and device-matched button prompts | ⏳ Top priority once in-game |
| Hardware renderer, widescreen, 60 fps, filters, faster loading, HUD | ⏳ |
| Android and dual-screen handhelds | ⏳ |

The full plan is in [ROADMAP.md](ROADMAP.md). Dated progress notes are in [PROGRESS.md](PROGRESS.md).

## How it works

```
Your disc image (BIN/CUE, CHD, ECM, CCD, MDS, PBP)
      │  tools/extract_disc.py
      ▼
extracted/            boot EXE + overlays (local only, never committed)
      │  tools/gen_metadata.py + configs/*.txt
      ▼
generated/*.toml      interpreter hooks, HLE, patches, overlays (metadata only)
      │  + ps1Runtime (cached MIPS interpreter, no recompiled game code)
      │  + (SDL2 + Vulkan or OpenGL: GPU, SPU, CD-ROM, GTE, BIOS HLE)
      ▼
ItinerantTale.exe
```

The runtime comes from [ps1-recomp](https://github.com/PS1Recomp/ps1-recomp), vendored in [`ps1recomp/`](ps1recomp/) (its recompiler was removed; see the archive tag above) and extended here: a Windows port and Vagrant Story–specific fixes. The game-specific parts are the overlay memory map, the config, the patches and the enhancements. They live in [`configs/`](configs/), [`tools/`](tools/) and the runtime.

Build instructions, the repository layout and how the repo stays free of game data are in [docs/building.md](docs/building.md).

## Built with Claude

Itinerant-Tale is developed with [Claude Code](https://claude.com/claude-code), Anthropic's AI coding agent, working alongside the project's maintainer. Claude does most of the work: reverse-engineering the game's MIPS code, porting the framework to Windows, writing the tooling, and researching how other PS1 recompilation projects solved the same problems. The work runs in long autonomous sessions guided by [ROADMAP.md](ROADMAP.md). Each step is checked against real runs and screenshots, and the maintainer sets the direction and makes the design calls.

This setup lets a small project take on a large reverse-engineering job. Every change and every decision is in the git history and [PROGRESS.md](PROGRESS.md) if you want to see how it was done.

## Thanks

This project stands on the work of the PS1 preservation and recompilation community. Special thanks to:

- **[ps1-recomp](https://github.com/PS1Recomp/ps1-recomp)** by Italo Dell Areti: the framework whose runtime this project is built on.
- **[rood-reverse](https://github.com/ser-pounce/rood-reverse)** by ser-pounce: a decompilation of *Vagrant Story*. Its function names and research made understanding the game's code much faster.
- **[RecompOne](https://github.com/BlackLabelHQ/RecompOne)**: its interrupt-delivery and overlay-dispatch designs guide our runtime work.
- **[psxrecomp](https://github.com/mstan/psxrecomp)** by mstan: another PS1 recompiler, and a useful reference for overlays and hardware timing.
- **[recomp-ui](https://github.com/RetroPortingToolKit/recomp-ui)**: a UI framework for recompilation projects.
- **[vagrantstory_recomp](https://github.com/riotashley81-jpg/vagrantstory_recomp)** and **[VagrantStory-Port](https://github.com/AliGothenburg/VagrantStory-Port)**: other *Vagrant Story* port efforts. They showed where the hard problems are.
- **[Macross VF-X2 Recomp](https://github.com/Tzeentchnet/Macross-VFX2-Recomp)**, **[DisruptorRecomp](https://github.com/RecompTeam/DisruptorRecomp)** and **[Simpsons Wrestling Recompiled](https://github.com/TekRantGaming/simpsons-wrestling-recompiled)**: fellow PS1 recompilation ports with practical answers to widescreen, frame-rate and loading problems.
- The **[psx-spx](https://psx-spx.consoledev.net/)** hardware documentation, and the libraries this project uses: SDL2, Vulkan-Headers, libchdr, {fmt}, toml11, ELFIO and GoogleTest.

Most of these projects are used as **references only**: we study ideas and documented facts and write our own code. Code from other projects is used only where its license allows it, with attribution. See [THIRD_PARTY.md](THIRD_PARTY.md) for the exact list and licenses.

## License

Itinerant-Tale is licensed under the [GNU General Public License v3.0](LICENSE). Third-party components keep their own licenses; see [THIRD_PARTY.md](THIRD_PARTY.md).

*Vagrant Story* is a trademark of Square Enix. This project isn't affiliated with or endorsed by Square Enix. It contains no game data, and you must own the game to use it.
