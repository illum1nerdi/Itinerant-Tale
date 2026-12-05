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
