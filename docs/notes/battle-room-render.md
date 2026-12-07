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

## Black rooms in the opening cutscene (fixed)

User report: the briefing scenes showed characters and balloons on black. The
transform was faithful (same matrices, camera and screen positions as
DuckStation for the same polygons), but only 20 of the 40 room objects were
emitted: the object loop's `jal 0x80097388` at `0x80097344` has
`addiu s2, s2, -1` in its delay slot, and that slot is also the target of the
loop's skip branches (`0x800972B0`, `0x800972C0`, `0x800972FC`). The
recompiler re-emitted the slot under its label but only guarded the
fall-through for conditional branches, so after the call returned it ran
again. Fixed in `ps1recomp/ps1Recomp/src/instruction_emitter.cpp`.

Found with `tools/ds_ref.py` (DuckStation over GDB): RAM dumps at the same
shots, then per-stage breakpoint counts (`0x8009723C` loop, `0x80097388`
object, `0x80098014` rectangle, `0x800980F8` OTZ, `0x8009811C` accept); ours
from `PS1_ROOM_TRACE` / `PS1_ROOM_OBJTRACE`. Reference numbers for one frame
of shot 2: 40 objects, ~690 rectangle checks, ~225 accepted.

## View culling and the camera yaw

- **View-facing mask** (scratchpad `0x1F800010`, `firstPersonViewFacing`):
  `func_8008AC78` sets bits `((K - yaw) & 0xFFF) >> 9` for K = 0x840, 0x900,
  0x9C0 (yaw = `camera.angles.vy`, scratch `0x58`) just before the room draw;
  `0x8009723C` skips an object unless `(flags & mask) == mask`. The high half
  is `renderAllGeometry` (`0x800F186C`): nonzero disables the test.
- **Per-tile hiding** (MPD section 0x11, `cullGeometryForView` 0x8008C2C0,
  called through `func_80074B14` every other frame when Ashley's tile has
  bit 18 set): records `{x, z, surface, viewSector, zoom, ids[]}` with
  `viewSector = ((yaw + 0x900) & 0xFFF) >> 9` and zoom = `initialDistance ==
  0x900`; matching ids (object indices) get flag 0x1000, cleared again by
  `clearCulledGeometry`.
- **Camera yaw** (`vs_battle_cameraCurrentSpherical` 0x800F19D0: +0 yaw, +4
  pitch, +8 distance, +0x10 rotation direction, +0x14 target yaw (rood-reverse
  `delta.pitch`), +0x20 initialDistance 0x600/0x900): a room load
  (`func_80089DC0`) sets yaw = target yaw, pitch -0x180. The target comes from
  INITBTL's cold init (0x800), a save (snapshot word `0x8006013C`) or L1/R1
  (`func_8006E158`, 0x200-aligned steps; the target can go negative, -0x200).
  No door, MPD or room data sets it; event scripts can
  (`returnToGameplayCamera`).

### Snowfly Forest canopy (faithful)

Zone 40 room 0 from the wine-cellar save: yaw 0xE00 (the save's
`0x8006013C`), sector 3, mask 0x20. The room's section 0x11 has records only
for sector 5 (tiles x 4..8, z 0..3, ids 14 and 16, the all-octant canopy), so
nothing is hidden and the canopy covers Ashley. Checked: the mask and the
sector match the disassembly, `cullGeometryForView` runs and finds no record,
no frame primitive exceeds the GPU's 1023 x 511 limit (so hardware would drop
nothing extra), and after three R1 presses (yaw 0x200) the game sets 0x1000 on
objects 14 and 16 and the view opens up. So the original draws the same view
at that angle; the player turns the camera.

