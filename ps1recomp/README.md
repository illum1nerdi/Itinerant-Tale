# ps1recomp (runtime subtree)

Vendored from https://github.com/PS1Recomp/ps1-recomp (GPL-3.0-or-later, see `LICENSE`).
This copy is frozen and holds only the runtime used by Itinerant-Tale:

```
ps1Runtime/    cached MIPS R3000A interpreter, HLE BIOS, GPU/SPU/CDROM/memory card, PsyQ HLE
ps1Analyzer/   reduced to elf_parser (the ELF loader the runtime uses)
ps1Test/       GoogleTest runtime tests (+ the ELF parser test)
third_party/   ELFIO, toml11, fmt, libchdr, googletest, cgltf, Vulkan-Headers
```

The static recompiler, the analyzer proper, the GUI studio and the upstream tooling were
removed. They remain, with history, at git tag `archive/recompiler-2026-12-08` of the
Itinerant-Tale repository.

Build and test (from the repository root):

```
cmake -S ps1recomp -B build/tests -DPS1RECOMP_BUILD_TESTS=ON -DPS1RECOMP_GOOL=OFF
cmake --build build/tests --target ps1Runtime_tests
```
