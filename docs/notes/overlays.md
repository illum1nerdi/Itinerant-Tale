# Overlays

How Vagrant Story's code overlays are recompiled and dispatched.

## Guest side

- The slot table in the boot EXE lists three load addresses: 0x80068800 (TITLE / BATTLE / ENDING), 0x800F9800 (INITBTL, MAINMENU, SCREFF2, EFFPURGE and the PLG effect plugins) and 0x80102800 (MENU0-F). Overlays have no header: RAM address = base + file offset (`tools/vsmap.py`).
- `func_80042BAC` (main's body) loads TITLE.PRG (`loadTitlePrg` 0x80041F34) and calls its entry 0x80071334, then loads BATTLE.PRG (`loadBattlePrg` 0x80041E4C) and calls 0x800798A4.
- Calls from other modules into a slot are meant for whichever overlay is resident: for example, BATTLE calls into 0x800F9xxx land in a menu or effect module, not INITBTL.
- Overlays use switch jump tables. TITLE's tables sit in the data at the start of the file (e.g. 0x80068828), before its code (0x80068A2C).
- TITLE has hand-written MDEC routines at the end of its code (from 0x8007244C), reached by `jal` from TITLE itself.

## Recompiler side

- `tools/gen_overlays.py` writes `[[overlays]]` for the modules in `configs/overlays.txt`:
  - `code_ranges`: the compiled-code segments of rood-reverse's splat config (addresses and segment types only).
  - `functions`: our symbol starts, plus the module's own `jal` targets, plus other modules' `jal` targets that follow a `jr ra` in this module's bytes.
- Each overlay's functions get their own names (`overlay_<NAME>__<ADDR>`). Calls inside an overlay to its own functions are direct. Every other call into an overlay range goes through `recomp_dispatch`.
- `recomp_overlay_lookup` (generated) picks the candidate whose first two words and a hash of up to 256 bytes match RAM. It caches the choice per address until a CD DMA (`ps1_code_epoch()`) or a change in the first two words.
- Jump tables in overlays are read from the overlay's own image.
- **Switch with its entry pointer set before a loop:** BATTLE `func_800AC168` (a per-colour fade) forms `addu s0, mode*4, table` once, then does `lw v0, 0(s0); jr v0` on every pass, 13 instructions later, with the `sltiu a3, 7` check inside the loop. The detector accepts an ADDU outside its window when the pointer register is written only once (a saved register, or any register in a function without calls). Before that, the cases (0x800AC1D0, 0x800AC344) went to `recomp_dispatch` as "Unknown target" (RA 0x800ABBEC), so no colour was ever changed, and the game hung after the prologue's dragon (its scene probably waits for that fade to end).
- **Returns through a copy of `$ra`:** BATTLE `func_800E678C` keeps `$ra` in `$t8` and leaves with `jr $t8`. In a function that copies `$ra` into a register, `jr` through that register to the entry `$ra` is a return.
- **Falling into a split-off `jr $ra` with a constant `$ra`:** BATTLE `func_800E7454` (hand-written) sets `$ra` = 0x800DB890, a shared epilogue (frame 48: s0 +16, s1 +20, ra +24, s2 +28, s5 +40), and runs into the `jr $ra` at 0x800E75CC, which the analyzer made a function of its own. After the fall-through call the emitter checks `$ra` against the function's external/internal return targets, as it does for out-of-range labels. Without that, the epilogue was skipped and `func_8008A364`'s teardown loop ran about 2^31 times, which looked like a hang on the post-wyvern credit card.
- **BATTLE zone flow** (rood-reverse names): `vs_battle_exec` 0x800798A4 runs `finishLoadZnd` 0x80088EF0, which spins on `zoneContext.zndCdFile->state != 4`. It then runs the frame loop, the `func_8008A3A0` teardown, and `func_80089098`. zoneContext is at 0x800F1880 (zndCdFile +0x20, mpdCdFile +0x58). cdQueue is at 0x800501E0: 32 slots of 20 bytes, `s16 state` at +0, where 4 = loaded.
