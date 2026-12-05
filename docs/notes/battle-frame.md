# BATTLE frame loop, scene gates and events

Our analysis (2026-12-05) of what decides whether the field draws, from the
recompiled code, rood-reverse names (CC0) and runtime watches. BATTLE.PRG is
resident from New Game on.

## Frame flip: `func_8007629C`

Runs once per game frame, at the end of `vs_battle_exec` (0x800798A4):
- toggles the buffer index `vs_main_frameBuf` (0x8005E210);
- sets the GTE screen offset to (160,112) and waits for DrawSync;
- calls `func_8004261C`, which is really the game-time update: VSync, then
  the sound/pad tick and the game clock (0x80061074);
- a debug pause loop: when 0x8004A52C is non-zero it spins there (pad-2
  START toggles it, pad-2 SELECT steps one frame) without drawing;
- PutDispEnv / PutDrawEnv for the buffer (tables at 0x8005E188, stride 20,
  and 0x8005E0D0, stride 92), the CLUT commit, DrawOTag, FntFlush.

A stall sample that lands in `VSync` → `v_wait` under this function is the
normal idle state, not a hang.

## Scene gates in `vs_battle_exec`

| Address | Meaning |
|---|---|
| 0x800F190C | map and actor rendering on (1). Set by INITBTL and by the menus. |
| 0x800F1BF8 (u16) | room data state; the map renderer also needs 0x101 here. |
| 0x800F196C | play mode: 1 free control, 3 event/cutscene. |
| 0x800F18F0 | camera mode (2 in events). |
| 0x800F1A48 | screen transition step: 3 = black after a map load, 4 = fading in. |
| 0x800F1AA0 | transition alpha. |

After a map load, the finishing step either hands the scene to the room's
entry script (event mode: the script shows the room and fades in), or, with
no entry script, shows the room and actors itself, sets step 4 and enables
the display.

## Events

- eventState (u8) 0x800F4C34: 0 idle, 1 requested, 2 starting, 3 loading,
  4 running. Ready flag 0x800F4BB8, CD slot 0x800F4BBC.
- Script slot pointers 0x800F4C38 (four), wait counters 0x800F4C58. The
  opcode table is at 0x800E9D30.
- Opcodes that wait on something outside the script: sound bank / music /
  SFX loads, screen transition, frame counts, actor activity, effect
  loading, camera, EVT file loads, button presses.

## Sound loads

- Sound data block 0x8005E038: music queue slots at +0x34, sound queue slot
  at +0x84 (0x8005E0BC). Queue states: 4 loaded, 6 error, 7 dispatched.
- The SPU-transfer-in-progress flag 0x800377F0 is cleared only by libspu's
  DMA-complete callback. A run that never clears it would stall instrument
  bank loads (and CD reads in manual-buffer mode).

## BOOT CD queue

- `disk` state machine at 0x80055D10 (+0 state: 0 idle, 2 reading, 5 read
  init). `cdQueue[32]` at 0x800501E0 (20-byte slots, +0 state), count word
  0x80050460. `processCdQueue` (0x80044C74) runs every frame from the
  game-time update.
- Every file read ends with `DsEndReadySystem`, which issues a CD Pause. A
  Pause with nothing queued after it is the normal idle state.

## Observed in our port (Loop 12)

After New Game: the room (MAP001.MPD, MAP215.MPD) and model (Z001U00/01.ZUD)
files load, then the CD idles, as expected. `func_80089DC0` writes
transition step 3 and takes the event path (`func_80073718` sets the play
mode to 3). In the same frame `func_800738E4` puts the mode back to 1 (free)
through `func_8006F5CC`. eventState stays 0 and step 4 is never written, so
the screen stays black. The SPU flag stays 0: sound is not the blocker.
