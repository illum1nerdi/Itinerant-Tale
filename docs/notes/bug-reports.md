# Gameplay bug reports: design

Status: first version in (2026-12-06; see "How to use" and "What the first
version does"). The user asked for this ahead of time. Once the game looks
complete they will play it, find bugs, and hand over logs, so the logs have to
carry enough for a deep dive into the code without a live session.

## How to use

1. Play as usual. Nothing needs switching on: the pad history and a picture a
   second are kept in memory all the time.
2. When something goes wrong, press **F12**, or hold **L3 + R3** (both stick
   clicks) on the controller. "SAVING BUG REPORT" appears in the top-left
   corner, then "BUG REPORT SAVED" for three seconds. The banner is drawn by
   the host over the picture, never into VRAM, and is not in the report's own
   screenshots.
3. The report is a folder named after the date and time, in `bug_reports/`
   beside the memory-card folder (`bug_reports/` next to `memcards/` by
   default; `PS1_BUG_REPORT_DIR` moves it). Open its `note.txt` and write a
   few lines about what happened, whenever convenient.
4. Hand over the whole folder (zip it). It holds game data (RAM, VRAM,
   screenshots, saves), so share it privately: it must never be committed.
   `.gitignore` ignores `bug_reports/` and `bugreports/` anywhere, and
   `tools/guard_game_data.py` refuses any path inside them.

For the best log, start the game from a terminal with its output going to a
file (`ItinerantTale.exe --config configs/vagrant_story.toml > play.log 2>&1`):
the report then copies the last 4 MB of that file. Started in a console
window, it copies the console's scrollback instead (usually the last few
thousand lines).

Rebinding: `[keyboard] bug_report` and `[controller] bug_report` in
`controls.toml` (configs/controls.example.toml); "none" turns either off.
Test runs trigger a report from the input script with the `report`
pseudo-button: `python -I tools/smoke.py --input "1500:report"` writes one
into the run's folder (`runs/<run>/bug_reports/`).

### A report folder

| File | What |
|---|---|
| `note.txt` | questions to answer: what happened, what you expected, what you did just before, how often |
| `report.json` | build (git commit at configure time, "+dirty" if the tree had changes, and the compile time), local time, trigger, VBlank, speed and fast forward, renderer, config, controls file, disc image, colour and screen settings |
| `inputs.csv` | every pad state since boot, as changes only: VBlank, both pads' raw words and the held buttons by name |
| `screen.png` | the frame on screen at the report, as the window shows it (true colour included) |
| `shots/vblank_<n>.png` | one picture per 60 VBlanks, the last 30 |
| `log_tail.txt` | the end of the log (see above) |
| `ram.bin`, `scratchpad.bin` | main RAM (2 MB) and the scratchpad (1 KB) |
| `vram.bin` | VRAM, 1024x512 16-bit words, little-endian (bit 15 kept) |
| `spu_ram.bin` | the SPU's 512 KB of sound RAM |
| `regs.json` | the guest CPU registers at the VBlank (where the game yielded) |
| `card1.mcd`, `card2.mcd` | both memory cards, so the nearest save comes along |
| `setup.txt` | the command line and every `PS1_*` variable |
| `settings/` | copies of the game config and controls.toml in use |

A report is about 4 MB plus the PNGs (a busy frame is ~90 KB).

## What the first version does, and the choices made

- **Keys.** F12, not the planned F9 (which was the true-colour toggle then; F9 is now free). The chord
  is L3+R3 as planned. In Vagrant Story L3 is the first-person view and R3 is
  fast forward alone, so the chord can toggle first person as a side effect;
  the R3 half never starts fast forward (the hold is cancelled the moment the
  chord completes). A report request reaches the game thread at its next
  VBlank, so the RAM copy is normally from before the game sees the L3 press.
- **No stall.** The game thread copies about 12 MB at one VBlank (RAM, VRAM,
  SPU RAM, cards, the picture ring); the log prints how long it took
  (`[bugreport] vsync=N (key): copied in X ms`). PNG encoding (miniz) and
  file writes run on a writer thread. One report at a time: a request while
  one is still being written shows "BUG REPORT BUSY" and is dropped.
- **Recording** is the pad history (whole session, changes only: a few
  hundred KB an hour) and the picture ring (30 frames, ~7 MB of memory). No
  disk is written until a report is asked for.
- **Note on the spot or later:** later. The game keeps running; `note.txt` is
  a template to fill in whenever.
- **Not yet:** the state, runtime-event, call-trace and timing rings, the
  current frame's GP0 packets, `tools/bugreport.py`, and replaying
  `inputs.csv` (it needs the lockstep port; see "Reproduction" below). The
  log tail and RAM cover most of what the rings would hold for now.

## Goals

- **Always on, nearly free.** Recording runs during normal play with no
  visible cost: well under 1% CPU and a few MB of disk an hour.
- **One button to report.** A hotkey (F12; F9, first planned, is true
  colour) and a controller chord (L3+R3, as in psxrecomp's playtest mode)
  freeze a report bundle of the last few minutes.
  An optional one-line note can be typed later.
- **Reproducible.** Ideally the bundle lets us replay the bug in our build
  and, for comparison, in an emulator.
- **Private.** Bundles contain game data (RAM, VRAM, screenshots) and live
  under the ignored `bug_reports/` folder. They are never committed; the guard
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

The full plan; the first version's folder is in "A report folder" above. On
the hotkey, `bug_reports/<date-time>/`:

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
is fine, or should be a setting. The first version picked F12, L3+R3 (it may
toggle first person in VS), a note afterwards, and always-on recording in
memory only; all of these are easy to change.
