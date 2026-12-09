# Room sweep (every room by debug warp)

Pre-playtest check: warp into every room the map screen knows and flag a
crash, hang, black or garbled screen, dispatch miss, missing HLE or unknown
GPU opcode before a player meets it. Tool: `tools/room_sweep.py`; warp
mechanism: [warp.md](warp.md). Room ids only here (zone:room as in warp.md);
the per-room names, screenshots and logs stay in ignored `runs/` and
`C:\tmp\room_sweep\`.

## Use

    python -I tools/room_sweep.py                 # all rooms, 5 processes: about 2 min
    python -I tools/room_sweep.py --zones 49 -j 1
    python -I tools/room_sweep.py --rooms 24:2,49:9

- Room list: `PS1_DEBUG=1 PS1_WARP=list` (360 rooms in 40 zones on the USA
  disc: every room with a map-screen name, scenes 1-30).
- Each process loads the `maxed` fixture (default; `--fixture wine-cellar`
  works too) with `PS1_CHEATS=invincible` at `PS1_SPEED=max` (about 1000
  VBlanks/s) and warps through `--batch` rooms (20) with the comma-list warp,
  `--jobs` processes at a time (own memory-card and settings folders).
- Per room the input script waits for zoneContext to name it (zndId
  0x800F1880, mapId 0x800F18B4), then presses Circle every 60 VBlanks while
  control mode 0x800F196C != 1, so first-visit scenes and their dialogue move
  on. After loading, one Cross cancels the attack sphere the load script's
  last Circle can open ("No target in range!" holds the field busy until a
  press: the first warp of a batch otherwise waits ~40000 VBlanks).
- `PS1_WARP_DWELL=180` keeps each room ~3 s; `PS1_WARP_SHOT` writes the
  displayed frame 120 VBlanks after arrival. A 600-VBlank filmstrip of the
  displayed frame (VRAM dumps deleted) shows the last screen of a room that
  never arrives.
- A batch that exits or makes no progress for `--stuck` s (45) is killed;
  the room is recorded (`stuck`, `crash`, or `arrived, then stuck`) and the
  batch resumes at the next room in a new process.
- Output: `runs/room_sweep-<stamp>/report.md`, `rooms.csv` (status, VBlanks
  to arrive, image mean/std, flags, per-room error census), batch logs and
  pngs; contact sheets `C:\tmp\room_sweep\<stamp>\contact_NN.png` (48 rooms a
  page, a red label = a problem).
- Image flags: `black` = mean < 6 (0..255), `uniform` = std < 6 or one
  colour over 90 %. Dark rooms with only the HUD lit trip `black`: look.

## Result (2026-12-07, 360 rooms, 92-267 s wall with 5 processes)

Three full sweeps (`runs/room_sweep-20261207-121005`, `-123549`, `-124356`)
plus re-tests of the suspect rooms.

- No crash, no unmapped call, no missing HLE, no CD timeout, no exception in
  any room. One dispatch miss with an unknown GP0 opcode (problem 1, fixed);
  the last sweep's census is empty.
- 355 rooms arrive (median ~186 VBlanks; first-visit scenes up to ~19000:
  17:0, 29:0, 31:0, 32:17, 40:24).
- Contact sheets sampled (pages 1, 2, 3, 5, 7, 8): no garbled geometry or
  textures.

Problems, by cause:

1. **53:3 dispatch miss, garbled screen, freeze (fixed).** Seen in 2 of 3
   sweeps and in a re-test with a longer stay: soon after arriving,
   `[DISPATCH] Unknown target: 0x800DC274 (RA=0x800DD1B0)`, then `Unknown
   GP0 opcode 0x14`, a corrupted screen and no more progress. BATTLE
   0x800DC19C calls 0x800E48A8 as `lui/addiu ra, 0x800DC274; bgez zero, ...`
   (a hand-made call), so the callee's `jr ra` goes through dispatch to
   0x800DC274, the caller's epilogue, which wasn't a known entry. Fix: the
   entry `BATTLE:0x800DC274` in `configs/overlay_functions.txt` (as
   0x800E4908 before it; the recompiler is archived and the interpreter needs no entry list); zone 53 and the full sweep were clean after
   regen. Guard: regress `warp-quarry-53-3`. Other places that build `ra` by
   hand would show the same miss; the sweep found no other. The static
   sweep in [dispatch-targets.md](dispatch-targets.md) found none either,
   but 22 other non-entry targets (cross-function branches, two bogus
   splits), now entries.
2. **49:9 hangs** (the only remaining stall). Its first-visit scene plays its dialogue,
   then the camera holds on a door close-up for good (> 100000 VBlanks;
   also when arriving on its other door's tile). Most likely a warp artefact
   (mips-analyst, from a RAM snapshot at the stall): the event script
   (`scriptSlots[0]` 0x800F4C38 = 0x8011034F) is on opcode 0x30
   `waitActorActivity` (BATTLE 0x800B810C) for actor 0x1003 = slot 3, mask
   0x80. It blocks while `(vs_battle_getActorFlags(slot) ^ 0x81) & mask` is
   non-zero, and an empty slot gives flags 0, so it never ends. Slots 1-7 of
   the actor table 0x800F4538 (and 0x800F45E0) are empty. The script moves
   and animates actors 0x1002-0x1004 just before the wait, and never spawns
   them (no opcode 0x20): it expects them already placed in the room, which
   the story state of a Wine Cellar save doesn't give. No CD, XA, sound or
   timer wait is involved. To rule out a port bug, enter 49:9 in story order
   (or from a later save) and check that 0x800F4538[2..4] are filled.
   Opcode handler table 0x800E9D30, length table 0x800E9C30, result jump
   table 0x80069810 (1 = yield and retry), `resolveActorId` 0x800BFE50
   (top nibble 1 = direct slot).
3. **Event moves Ashley on** (warp artefacts, story out of order; the game's
   own scene changes rooms): 17:0 → 15:0 (10091 VBlanks of scene), 32:17 →
   40:21 (18708), 40:13 → 40:22 (2548).
4. **24:2 black, then 25:0**: a transit room; its only door leads to and
   from 25:0, and the game leaves it for 25:0 by itself right after arrival
   (frame black, no HUD). Check once in a real playthrough (walk in from
   25:0).
5. **Dark, not broken**: 52:3, 52:4 and 56:4/6/8/9/11/12/13/16/18/19/20 flag
   `black` but show the HUD, minimap and dim lit geometry; Escapeway and the
   Iron Maiden's lower floor are dark rooms.
6. **32:24 skipped**: no door leads into it (the warp needs a tile:
   `PS1_WARP=32:24:<x>:<z>`).
7. **Fights keep the field busy**: with a long `--dwell` (1200), 53:26 never
   gave the next warp its 30 idle frames (an enemy attacking an invincible
   Ashley); the game runs. With the default 3 s stay it passes.

Not covered: MPDs without a map-screen name (e.g. 9:13-14, 13:7, 15:8-9,
22:1-3/5, 23:0, 29:1, 32:14/20-23, 53:30) and zones without scene files;
anything after the first ~3 s in a room (enemy AI, chests, longer scenes);
the warp's arrival door (one per room) rather than every door.
