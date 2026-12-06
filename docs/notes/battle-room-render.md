# BATTLE room rendering

How Vagrant Story's BATTLE overlay draws the current room's map geometry, from a
mips-analyst pass (2026-12-05) checked against rood-reverse
(`external/rood-reverse/src/BATTLE/BATTLE.PRG/146C.c`, `2EA3C.c`), plus what we
measured while chasing the black rooms in the opening cutscene.

## Call chain

| Addr | Role |
|---|---|
| `func_8008AC78` | Per-frame room render, called from the main loop while `D_800F190C != 0` (the sky dome `func_8009820C` runs just before it). |
| `func_8008B1FC` | Sets the view rotation/translation, builds object matrices (`0x800983F8`), walks the objects (`0x8009723C`). |
| `0x800983F8` | Per object: `0x800985AC` (= RotMatrixYXZ_gte copy `0x8009874C`, MulMatrix2 copy `0x800989B8`, rotTrans) or, for billboards (flag 0x400), a camera-roll x farClip matrix. |
| `0x8009723C` | Object loop: loads the object matrix with `ctc2 $0..$7`, calls the emitter. |
| `0x80097388` | Hand-written triangle/quad emitter: vertex decode (`0x8009797C`), RTPT + NCLIP (`0x80097A10`), screen-rectangle reject (`0x80098014`), OTZ range check + AddPrim (`0x800980F8`); POLY_GT3/GT4 into `depthOt` (scratchpad `0x1F800004`). |

`0x8009874C` takes its angles in registers (`v0` = x | y << 16, `t8` = z; output
in `a1`), not through `a0`, and reads sin/cos from BOOT's table at `0x80040210`
through computed jumps into 32-byte blocks at `0x800988BC` that return with
`jr t9` (the recompiler resolves all of them).

## Skip conditions

- **Whole room:** `u16 @0x800F1BF8 == 0x0101` (loaded, visible) and a non-null
  geometry section pointer at `0x800F1C5C`. Script op 0x6D / `showRoom`,
  `hideRoom` toggle the visible byte.
- **Per object** (`0x8009723C`): 64 KB primitive budget; flags `0x100`
  (script-hidden) or `0x1000` (view-culled); bit 15 in first person; the
  view-facing mask (low 8 bits of the flags against scratchpad `0x1F800010`).
- **Per polygon** (`0x80097388`): NCLIP sign (unless double-sided, bit
  0x01000000 of word +12); screen rectangle 0..320 x 0..224 (all vertices
  outside one edge); OTZ = maxSZ >> 2 within [minOt, maxOt) after the object's
  depth offset. The bounds are self-modified immediates (`0x80098024..`,
  minOt `0x800980FC`/`0x80098114` via `setNearClip`, maxOt `0x8009810C`); the
  recompiler reads them from RAM (`smc_immediates`). No GTE FLAG or AVSZ test.

## Object layout

Geometry section: `u32 count`, then 0x40-byte objects: `+0 u16 flags`
(0x100 hidden, 0x1000 culled, 0x400 billboard, 0x800 unscaled deltas, else
deltas x8, bits 13-14 subdivision, 0x8000 hidden in first person, low byte
view-facing mask), `+2 s16 depth offset`, `+4 pos[3] int`, `+0x10 rot[3] int`,
`+0x1C mesh offset`, `+0x20 MATRIX` (t at +0x34).

## Black rooms in the opening cutscene (open)

User report: the briefing scenes show characters and balloons on black; the
real game shows the full room. Measured with `PS1_ROOM_DIAG=1` (hooks in
`src/psyq/psyq_diag.cpp`; enable the `BATTLE:` lines in
`configs/entry_hooks.txt` and regenerate):

- All room gates pass (`0x0101`, geometry pointer set, 40 objects, none hidden
  or culled, all view-facing bits set; minOt 1..64, maxOt 2047).
- ~11,000 polygons/s pass NCLIP, but ~95% are rejected by the screen
  rectangle: their vertices project far left/below (SX often saturated at
  -1024). OTZ rejects are rare; accepted polygons go into two OTs
  (`0x8010C058`, `0x8010E0F8`) and match the few room quads in the GP0 capture.
- Our GTE is right for these inputs: a captured RTPT recomputed by hand
  (RT x V + TR, then H/SZ with OFX/OFY) gives exactly our SXY.
- Room object rotations are all zero, so their matrices are the view matrix;
  the billboard objects sit in symmetric pairs ~2700 ahead of the camera.

So the transform is computed faithfully from its inputs, and the open
question is whether the inputs (camera for this shot, or the room that was
loaded) are the ones the real game uses here. Next: compare the view matrix
(scratchpad `0x1F800014`), camera (`0x1F800058..`) and loaded room id with a
reference emulator at the same scene.
