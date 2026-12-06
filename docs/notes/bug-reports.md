# Gameplay bug reports: design

Status: plan (2026-12-05). The user asked for this ahead of time. Once the game
looks complete they will play it, find bugs, and hand over logs, so the logs
have to carry enough for a deep dive into the code without a live session.

## Goals

- **Always on, nearly free.** Recording runs during normal play with no
  visible cost: well under 1% CPU and a few MB of disk an hour.
- **One button to report.** A hotkey (F9) and a controller chord (L3+R3, as in
  psxrecomp's playtest mode) freeze a report bundle of the last few minutes.
  An optional one-line note can be typed later.
- **Reproducible.** Ideally the bundle lets us replay the bug in our build
  and, for comparison, in an emulator.
- **Private.** Bundles contain game data (RAM, VRAM, screenshots) and live
  under the ignored `bugreports/` folder. They are never committed; the guard
  must block them.

## What is recorded

| Stream | Rate | Contents | Kept |
|---|---|---|---|
| Inputs | every VBlank | pad 1/2 buttons and sticks, host hotkeys (fast forward) | whole session, on disk |
| Game state | every VBlank | VBlank number, overlay set, map/room/zone ids, event script id and pc, game mode, player position and HP (addresses from rood-reverse and our notes) | ring, 5 min |
| Runtime events | as they happen | dispatch misses, unknown GP0 opcodes, HLE warnings, CD commands (with LBA and file), overlay loads, sound commands (`Sound_ExecuteSoundVm2Function` args), SPU key-ons, stalls | ring, 5 min |
| Call trace | every dispatch | last ~64k guest function entries (address, VBlank) | ring |
| Screenshots | 1 per second | displayed frame, small PNG | ring, 60 s |
| Timing | every second | host fps, speed, CD state, audio queue depth | ring, 5 min |

## The report bundle

On the hotkey, `bugreports/<date-time>/`:

- `report.json`: build (git hash), settings, speed, disc id, VBlank number, the note.
- `inputs.bin`: every pad state since boot (enough to replay from boot).
- `state.csv`, `events.log`, `trace.txt` (symbolized), `timing.csv`: the rings.
- `shots/`: the last 60 s of screenshots, plus the current frame at full size.
- `ram.bin`, `vram.bin`, `spu.bin`, `regs.json`: memory and hardware state now.
- `gp0.txt`: the GP0 packets of the current frame (from `PS1_GP0_EVERY`).
- `memcard.mcr`: a copy of the memory card, so the nearest in-game save comes along.

`tools/bugreport.py <bundle>` (ours) summarises it: what was on screen, the
room and event, warnings in the last minutes, and the call trace around the
moment.

## Reproduction, in order of effort

1. **In-game save.** The player's memory card is in the bundle. Load the
   nearest save in our build (and in DuckStation/PCSX-Redux for ground truth)
   and walk to the bug. Works from day one.
2. **Input replay from a save or from boot.** Replay `inputs.bin` in lockstep
   mode (`PS1_STEP`; needs porting off POSIX FIFOs on Windows). This needs a
   deterministic runtime: CD, SPU and timers driven by guest time only, which
   lockstep already does.
3. **Save states of our own.** A recompiled game's state includes the host
   call stack, so a snapshot can only be taken and restored at one fixed
   point: the main loop's VSync, where the call stack is always the same.
   Restore re-enters the main loop with RAM, VRAM, SPU and registers put back.
   This needs a careful look at VS's main loop (mips-analyst) and is the most
   work.

## Open questions for the user

Parked in PROGRESS.md: the hotkey and controller chord; whether to ask for a
note on the spot or afterwards; whether always-on recording (a few MB an hour)
is fine, or should be a setting.
