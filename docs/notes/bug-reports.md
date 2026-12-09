# Gameplay bug reports: design

Status: first version in (2026-12-06), then the state ring, the event ring,
summary.txt and the automatic crash and hang reports (2026-12-07). The user
asked for this ahead of time. Once the game looks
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

The log needs nothing from you: the report takes it from the game's own
in-RAM log (50 MB, see logging.md), so no terminal, redirect or console window
is involved. If the game hangs or crashes, a report is written by itself (see
"Crash and hang").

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
| `inputs.txt` | the last 5 minutes of pad input as a `PS1_INPUT_SCRIPT` (one line, `<vblank>:<button>/<frames>` per held run, plus `<vblank>:axes=<lxlyrxry>` (four hex bytes, 80 = centred) wherever the analog sticks changed; from the ring in `report_rings.h`). With `start.state` it starts right after that state's VBlank; without it, it replays from boot (see "Replaying a report") |
| `start.state` | a save state (merge 35 format, deflated, ~1.3 MB; dropped if over 24 MB) taken at the start of the input window. Only in a report taken at least ~2.5 minutes into the session or after a state load; the build must be the same |
| `inputs.csv` | every pad state since boot, as changes only: VBlank, both pads' raw words and the held buttons by name |
| `screen.png` | the frame on screen at the report, as the window shows it (true colour included) |
| `shots/vblank_<n>.png` | one picture per 60 VBlanks, the last 30 |
| `summary.txt` | read this first: build, time, where (zone and room, with the room's title read from the disc), the last 10 events, the files list |
| `state.csv` | one row per VBlank for the last 5 minutes: `vblank,zone,room,control,menu,transition,event,hp,hp_max,mp,x,y,z,facing` (zone 9 = Wine Cellar; menu is hex; hp columns empty when Ashley's stats aren't loaded, position columns empty when his entity isn't) |
| `events.log` | runtime events of the last 5 minutes, each with its VBlank: warnings and errors (dispatch misses, unknown GP0/GP1 opcodes, HLE/BIOS warnings), CD reads (`[CDREAD] lba=N file=MAP/ZONE009.ZND`), overlay changes, stalls, warps. Repeats collapse to `(xN)` |
| `log_tail.txt` | the last 4 MB of the in-RAM log (everything the game printed, not only events) |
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
- **State ring** (`debug/report_rings.*`). Every VBlank the game thread
  stores a 24-byte record into a fixed ring of 18000 (5 minutes, ~430 KB,
  allocated once). Zone and room are `zoneContext.zndId` (0x800F1880) and
  `.mapId` (0x800F18B4); control mode 0x800F196C; menu id 0x800F51C0;
  transition step 0x800F1A48; event state 0x800F4C34; HP/MP through
  0x800F1928 -> +0x3C (+0x18, +0x1A, +0x1C; the debug menu's chain). **Position:** the same actor's
  +0x44 is its `EntityBase*` (rood-reverse `entity.h`; the pointer
  `getEntityBase` returns, which `vs_battle_getActorPosition` copies from);
  `position` is three s16 at +0x1C/+0x1E/+0x20 (x, y, z; y is height) and
  `facing` the s16 at +0x26 (4096 = a full turn). summary.txt has an `Ashley:`
  line with the last row's values. **Not recorded:** the overlay
  set (the overlay manager is not what VS's loads go through here; the
  `[CDREAD]` events show the PRG/ZND/MPD files that were loaded instead).
- **Event ring.** Not a second set of call sites: the log pump
  (`log_ring.cpp routeLine`) passes every line it routes to `noteLogLine`,
  which keeps those that are warnings/errors or carry one of the tags in
  `isEventLine` (overlay, stall, cdread, cdrom, gpu, bios, dispatch, warp,
  crash, bugreport, load-turbo, savelist), stamped with the current VBlank.
  It sees lines before the log level filter, so debug-level `[stall]` lines
  count even when the log ring drops them. 4096 slots of 200 characters, fixed
  memory. A new event is one more tag in that list. The one new log line is
  `[CDREAD] lba=N file=NAME` per ReadN/ReadS command (`VirtualFs::fileNameForLba`
  walks the ISO directory once).
- **Crash and hang.** On a crash (exception, signal, terminate, abort) the
  existing crash dump also writes `crashes/crash_<stamp>.state.csv` and
  `.events.log` and `.inputs.txt` beside the crash log, using only fixed buffers and raw writes
  (no allocation, no locks), so it is safe in the handler. No RAM or pictures
  there (`crashes/` is ignored; keeping it game-data free). A hang watchdog on
  the main thread (the guest VBlank counter has not moved for 20 s, no menu
  pausing the game) writes a full `bug_reports/<stamp>/` with trigger `hang`:
  state, events, summary, log tail, RAM (a racy copy: the stuck thread keeps
  running), no picture/VRAM/registers. Once per stall.
- **What cannot be done.** The F12/L3+R3 request is served by the game thread
  at its next VBlank, so while the game is hung or after it crashed the keys
  do nothing: the 20 s watchdog and the crash files are what you get. The
  hotkeys work in menus (settings, debug menu: the host pauses the game, a
  report waits for it to resume). A hard freeze of the whole process (the host
  thread too) can't be reported.
- **Not yet:** the call-trace and timing rings, the current frame's GP0
  packets, `tools/bugreport.py`, and replaying `inputs.csv` (it needs the
  lockstep port; see "Reproduction" below). Replay from `inputs.txt` and
  `start.state` is in (see "Replaying a report").

## Replaying a report

The game keeps two rolling raw captures in memory (taken on the interpreter's
safe point, about 4 MB and under 1 ms each), one every 9000 VBlanks (2.5
minutes; `PS1_REPORT_STATE_EVERY=<vblanks>`, 0 turns them off), and starts over
after a state load. A report takes the oldest one its 5-minute input ring still
reaches and writes it as `start.state`; `inputs.txt` then holds only the pad
changes after that VBlank (VBlank numbers are those of the reporting session).

    PS1_REPLAY_CLOCK=1 PS1_STATE_LOAD=<report>/start.state       PS1_INPUT_SCRIPT=@<report>/inputs.txt ItinerantTale.exe ...

`PS1_REPLAY_CLOCK=1` keeps the script clock equal to the guest's VSync counter
across the load (normally it never goes back), so the report's VBlank numbers
line up. Add `<vblank>:report` to the script to take a report at the same
VBlank and compare `state.csv` (position, HP) with the original. The build
must be the same one that took the report (a state loads only into its own
build); `report.json` says which. A report with no `start.state` replays from
boot: run with `PS1_INPUT_SCRIPT=@inputs.txt` and no state load.

Analog axes: the host maps a real stick to the d-pad before the game sees it,
so the axes only move when something calls `setAnalog` (an `axes=` script
step today); they are recorded and replayed so a future analog path replays
too. Regress: `report-source` walks in the Wine Cellar with axes moving and
takes a report; `report-replay` loads its `start.state`, plays its
`inputs.txt` and takes its own report at the same VBlank; regress.py compares
Ashley's position (`state.csv` x, y, z, 16 units of tolerance). First run:
both at (190, 0, 310), difference 0.

### Player position: verification (2026-12-08)

Walk in the Wine Cellar from the wine-cellar save fixture (`python -I tools/smoke.py
--speed 4 --card game_assets/test_fixtures/wine-cellar.mcd --input "<load>,+240:up/150,+300:right/150,+600:report"`,
`<load>` as in `configs/regress.toml`). state.csv rows (vblank,...,x,y,z,facing):

    2669,9,0,1,3F,0,0,250,250,50,448,0,448,2048   standing at the spawn
    2699,9,0,1,3F,0,0,250,250,50,580,0,316,3328   UP held: x +132, z -132, turning
    2729,9,0,1,3F,0,0,250,250,50,580,0,316,3584   stopped (wall), facing settled
    2999,9,0,1,3F,0,0,250,250,50,460,0,280,340    RIGHT held: turning, moving
    3089,9,0,1,3F,0,0,250,250,50,214,0,310,512    ...walking -x
    3149,9,0,1,3F,0,0,250,250,50,190,0,310,512    stopped against the crates

The position changes only while a direction is held, y stays 0 on the flat
floor, and the on-screen Ashley moves from the room's left toward the camera
(frames at VBlank 2640 and 2820 show it), matching x/z. Facing changes in the
direction of travel (4096 = 360 degrees). The axes are the game's world axes,
not screen axes; the camera in this room is rotated relative to them.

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
| Game state | every VBlank | VBlank number, zone/room, control mode, menu, transition, event state, HP/MP (done; player position done; overlay set not yet) | ring, 5 min, `state.csv` |
| Runtime events | as they happen | dispatch misses, unknown GP0 opcodes, HLE warnings, CD reads (LBA and file), overlay loads, stalls (done; sound commands and SPU key-ons not yet) | ring, 5 min, `events.log` |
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
