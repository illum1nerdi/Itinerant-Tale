# Third-party code and attribution

This file lists all code in this repository that came from other projects, and the projects we use as references. When code from another project is added, add an entry here **in the same commit**. The entry needs the source repository, the commit or version, the license, and the files affected. Code may be copied only from projects whose license allows it in a GPL-3.0 project.

## Code included in this repository

### ps1-recomp (`ps1recomp/`)
- **Source:** https://github.com/PS1Recomp/ps1-recomp
- **Copyright:** © 2026 Italo Dell Areti and contributors
- **License:** GNU GPL v3.0 or later ([ps1recomp/LICENSE](ps1recomp/LICENSE))
- **How it's included:** vendored as a git subtree. Itinerant-Tale has modified it; see `git log -- ps1recomp/`. The changes include:
  - the Windows/MinGW port (`platform_compat.h`, `gl_loader.h`, SDL main handling, stack size, stdio buffering)
  - an external recompiled-source build option
  - game-specific runtime fixes

### Libraries used by ps1-recomp (`ps1recomp/third_party/`, git submodules)

| Library | Source | License |
|---|---|---|
| ELFIO | https://github.com/serge1/ELFIO | MIT ([LICENSE.txt](ps1recomp/third_party/ELFIO/LICENSE.txt)) |
| {fmt} | https://github.com/fmtlib/fmt | MIT with an optional exception for binary distribution ([LICENSE](ps1recomp/third_party/fmt/LICENSE)) |
| toml11 | https://github.com/ToruNiina/toml11 | MIT ([LICENSE](ps1recomp/third_party/toml11/LICENSE)) |
| GoogleTest | https://github.com/google/googletest | BSD 3-Clause ([LICENSE](ps1recomp/third_party/googletest/LICENSE)) |

### Linked at build time (not vendored)

| Library | Source | License |
|---|---|---|
| SDL2 | https://www.libsdl.org/ | zlib |
| MinGW-w64 runtime and libstdc++ (statically linked) | https://www.mingw-w64.org/, https://gcc.gnu.org/ | MinGW-w64 runtime license / GPL v3 with the GCC Runtime Library Exception |

## Projects used as references (no code copied)

We studied these projects for ideas, designs and documented facts about the PS1 and *Vagrant Story*. All implementations in this repository are our own. Where a project has no license or a non-commercial license, we use it **strictly** as a reference and never copy its code.

| Project | License | How we use it |
|---|---|---|
| [rood-reverse](https://github.com/ser-pounce/rood-reverse) | CC0 | Function names, symbols and facts about the game's code. Its decompiled C isn't vendored. |
| [RecompOne](https://github.com/BlackLabelHQ/RecompOne) | MIT | Interrupt-delivery and overlay-dispatch designs. If code is adapted, it will be listed above with its MIT notice. |
| [psxrecomp](https://github.com/mstan/psxrecomp) | PolyForm Noncommercial | Ideas only |
| [recomp-ui](https://github.com/RetroPortingToolKit/recomp-ui) | MIT | Candidate UI framework (not yet used) |
| [vagrantstory_recomp](https://github.com/riotashley81-jpg/vagrantstory_recomp) | None stated | Ideas only |
| [VagrantStory-Port](https://github.com/AliGothenburg/VagrantStory-Port) | None stated | Ideas only |
| [Macross VF-X2 Recomp](https://github.com/Tzeentchnet/Macross-VFX2-Recomp) | GPL-3.0 | Ideas (enhancement techniques) |
| [DisruptorRecomp](https://github.com/RecompTeam/DisruptorRecomp) | MIT (except `framework/patches`, non-commercial) | Ideas |
| [Simpsons Wrestling Recompiled](https://github.com/TekRantGaming/simpsons-wrestling-recompiled) | GPL-3.0 | Ideas |
| [psx-spx](https://psx-spx.consoledev.net/) | Documentation | PS1 hardware and BIOS reference |

More detail on what each project contributed is in [docs/references.md](docs/references.md).

## Assets

Every file under `assets/` is original or AI-generated (with no game material as input). Each file's provenance is recorded in [assets/MANIFEST.toml](assets/MANIFEST.toml).
