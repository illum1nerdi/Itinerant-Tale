# Engine accuracy ledger

What of the PS1 our runtime has been compared with, and the result. An hourly check works through this table: one area per run, first any area whose files changed since the commit listed, then the next unchecked one. The evidence is real-console output (the `psx.log` and `vram.png` files of [ps1-tests](https://github.com/JaCzekanski/ps1-tests), MIT) and psx-spx. A difference counts only with a source and a failing test.

Not differences: deliberate enhancements (load turbo, fast forward, widescreen, filters, Modern geometry, internal resolution).

| Area | Files (`ps1recomp/ps1Runtime/src/`) | Evidence | State |
|---|---|---|---|
| GTE commands and registers | `gte.cpp` | ps1-tests `gte/test-all` (1,150 cases) | 2026-12-30: 0 of 1,150 differ (820 did, plus register reads). |
| DMA: OTC, DPCR, chopping, chain looping | `dma/` | `dma/*/psx.log` | not checked |
| Timers | `timers/` | `timers/psx.log`, `timer-dump/psx.log` | not checked |
| GPU: triangles, quads, fill rules, gouraud | `gpu/` | `gpu/triangle`, `gpu/quad` pictures | not checked |
| GPU: lines, rectangles, clipping | `gpu/` | `gpu/lines`, `gpu/rectangles`, `gpu/clipping` pictures | not checked |
| GPU: textures, flips, CLUT cache, UV overflow | `gpu/` | `gpu/texture-flip`, `gpu/texture-overflow`, `gpu/clut-cache` pictures | not checked |
| GPU: transparency, mask bit, VRAM copies | `gpu/` | `gpu/transparency`, `gpu/vram-to-vram-overlap` pictures, `gpu/mask-bit/psx.log` | not checked |
| GPU: GPUSTAT and GP0(E1h) | `gpu/` | `gpu/gpustat/psx.log`, `gpu/gp0-e1/psx.log` | not checked |
| MDEC | `mdec/` | `mdec/*/vram*.png`, `step-by-step-log/psx.log` | not checked |
| SPU: memory transfer, ADSR, reverb, noise | `spu/` | `spu/memory-transfer/psx.log`, psx-spx | not checked |
| CD-ROM responses and timing | `cdrom/` | `cdrom/*/psx.log`, psx-spx | not checked |
| CPU: exceptions, COP0, load delay, I/O widths | `interp/`, `cpu_exec.cpp` | `cpu/*/psx.log` | not checked |
| BIOS calls | `bios/` | psx-spx "BIOS Function Summary" | not checked |

Checks that need the game itself (a DuckStation comparison with `tools/ds_ref.py`, regress) need the disc, so they run only on the user's PC.

## GTE, 2026-12-30

Found by replaying ps1-tests' cases. Its test program passes 1,150 of 1,150 on a console, and so do ours now; 213 of the cases run as a unit test (`GteConsoleVectors`).

- **Lighting (NCS, NCT, NCCS, NCCT, NCDS, NCDT):** the back colour was added twice, once in the light-matrix step, which has no translation.
- **Depth-cued lighting (NCDS, NCDT, CDP):** the primitive's own colour was ignored, and NCDS/NCDT pushed two colours into the FIFO instead of one.
- **Depth cue (all of them):** the step towards the far colour goes through IR1-3 and saturates there; ours didn't.
- **Perspective divide:** 175 of the reciprocal table's 257 entries were off by a little. For H=512, 19% of the depths tried gave a different quotient, by at most 0.1%.
- **RTPS/RTPT:** screen X/Y come from the saturated IR1/IR2, not MAC1/MAC2; SZ3 keeps bits above 31; the IR3 flag has its own rule.
- **MVMVA:** the far-colour translation bug and the "fourth matrix" leftovers are now as on hardware.
- **FLAG:** MAC1-3 overflow is judged at 44 bits, not 32, and four of its six bits were in the wrong place.
- **Registers:** 16-bit ones read back sign- or zero-extended, IRGB/ORGB saturate, SXYP mirrors SXY2.

Cost: RTPT went from 54 to 69 ns on the cloud machine.
