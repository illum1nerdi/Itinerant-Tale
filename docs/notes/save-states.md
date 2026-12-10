# Save states

Quick save and load of the whole machine to numbered slots, separate from
the game's memory-card saves. A state never touches a memory card: loading
one can't roll back a real save.

Code: `ps1recomp/ps1Runtime/include/runtime/save_state.h` (format, capture,
apply), `runtime/state_io.h` (the byte streams every device writes with),
each device's `saveState`/`loadState`, the interpreter's safe point
(`Interpreter::atSafePoint`/`resume`), and in `src/main_host.cpp`
`handleStateRequests` (VBlank side) and the game thread's top (load side).
Tests: `ps1Test/runtime/test_save_state.cpp`, `test_state_gpu.cpp`,
`test_state_audio_cd.cpp`, `test_state_system.cpp`.

## Using them

| | keyboard | controller (controls.toml `[controller]`) |
|---|---|---|
| save to the current slot | F5 | Select+R1 (`state_save`) |
| load the current slot | F7 | Select+L1 (`state_load`) |
| next / previous slot (0-9) | F6 / Shift+F6 | Select+D-pad right (`state_slot`) |

The display toggles that were on F5-F7 (CRT curvature, video signal,
scaling) moved to Ctrl+F5/F6/F7 (they are also in Settings > Video).
A chord's buttons (Select plus L1, R1 or Right) are held back from the game
while the chord is down, until all of them are let go; Select alone and
other combos reach it as before. Loading asks to be pressed again within 2 s
("PRESS AGAIN TO LOAD SLOT n", with the slot's thumbnail); scripts and the
`PS1_STATE_*` hooks load at once (`PS1_STATE_CONFIRM=0`: the keys too). The
state messages and thumbnail sit at the bottom centre, clear of the HUD.
Changing slot shows "STATE SLOT n" with the date it was saved and its
thumbnail under the banner, or "STATE SLOT n EMPTY". Saving shows
"STATE n SAVED" with the new thumbnail; messages come from the string table
(`assets/lang/en.toml`, `[osd] state_*`).

Files: `savestates/<disc serial>.s<slot>.state` beside the memory-card
folder (`PS1_STATE_DIR` overrides; `PS1_STATE_SLOT` picks the first slot).
States are game data (guest RAM, VRAM): never commit them.

Test hooks: the input script's `state_save` / `state_load` pseudo-buttons;
`PS1_STATE_SAVE_AT=<vblank>`, `PS1_STATE_LOAD_AT=<vblank>`;
`PS1_STATE_LOAD=<file>` loads a file at the first VBlank (a new session);
`PS1_STATE_VERIFY=1` re-captures the machine right after a load and checks
the bytes equal the file's. A state from before the GPU section's optional
texture-source list (a tail of the section) reports a GPU-section mismatch
when verified: the re-capture adds a 4-byte zero count. It is harmless.

## Where a state is taken

A static recompiler keeps the guest's call frames on the host C++ stack, so
it can't stop at an arbitrary instruction and resume there later. The
cached interpreter can, at one kind of point: the yield point of a backward
branch in the outermost guest call (call depth 1). There the guest's whole
call stack is in guest RAM, no interrupt handler, callback or HLE function
is in progress, the interpreter has no latches pending (no load delay
crosses a block), and it knows the PC it continues at.

A save request is honoured at the end of a VBlank's work in the VBlank pump
(where the debug menu pauses), when `Interpreter::atSafePoint()` is true.
The pump runs every 1024 yields and from idle loops, so in play the first
VBlank after F5 nearly always qualifies; if none does within 600 VBlanks
the save is dropped with "STATE n NOT SAVED". The capture is a ~1 ms copy
on the game thread; compression (miniz deflate, level 1) and the write run
on a thread of their own, into a temporary file renamed over the slot.

## Loading

Loading works from anywhere, on either CPU: the request is read at the end
of a VBlank's work, the file is read and checked there (magic, version,
CRC, game serial, build id, every section's tag and length), and then the
pump throws `StateLoadRestart`. That unwinds whatever the game thread was
doing (guest frames of either CPU, HLE waits, interrupt handlers; RAII
guards restore their flags) to the thread's top, which puts the state into
every device and starts `Interpreter::resume(ctx, pc)` as the new outermost
guest call. Then it does what the rest of that VBlank's work did after the
save point (`gpu.onVBlank`, the pad latch, the pad buffers) and resyncs the
frame clock and the CD drive's slice clock to now.

**Recompiled CPU:** it can't take a state (no PC at its yield points, frames
on the host stack): F5 shows "SAVE STATES NEED THE INTERPRETER". It can load
one: the unwind leaves no recompiled frame behind, so the interpreter takes
over for the rest of the session (its metadata is read then). Releases use
the interpreter everywhere (user decision), so this only matters for dev
builds.

The file checks catch damaged and foreign files before anything changes.
A device's own range checks still run during the apply, after RAM is
written; a state that passes the file checks but fails there (a damaged
file whose CRC still matches) stops the game with a message instead of
running on a half-loaded machine. Loading drops a pending chest-sidecar
write and rereads the card's extended half, so a state never writes a
card. No load happens inside the `PS1_DIFF` recompiled run.

The script clock (input scripts, the smoke filmstrip) adds the VBlanks a
load moved the counter back by, so scripted presses don't replay after a
load and shots aren't overwritten.

## What a state holds

Body sections, in order: `CPU ` (GPRs, hi/lo, COP0, GTE, resume PC and how
it is entered), `RAM ` (2 MB), `SPAD` (scratchpad), `MEMR`, `GPU ` (1x
VRAM, GPUSTAT/GPUREAD, the GP0 FIFO and a half-sent command, drawing and
display state, a VRAM transfer in progress), `SPU ` (sound RAM, voices,
ADSR, reverb, noise, IRQ, transfer, the XA/CD-DA queues, queued register
writes), `CDRM` (drive state machine, position, mode, FIFOs, sector
buffers, pending responses and reads, XA filter/decoder/resampler), `MDEC`,
`DMA `, `TMRS`, `IRQC`, `INPT` (pad and card protocol state), `BIOS` (heap,
open files, pending CD/VBlank flags and queues, native-IRQ state, the
custom exit hook), `EVNT` (events, threads, callbacks), `PSYQ` (the HLE
libraries' state: VSync counter, callbacks, CD, pad, font, GPU env), `HOST`
(the game hooks: the chest's extended half and transfer session, the
Snowfly Forest map record, the save list, confirm swap, cinematic 4:3).

Not held, on purpose: the player's settings (resolution, filters, true
colour, widescreen, speed, fast load), memory-card images, live button
state, statistics and debug logs, the hi-res/true-colour/widescreen shadow
buffers (rebuilt from the 1x VRAM: right after a load the first frames
are drawn at 1x where the shadow is gone), a memory-card transfer in
progress (the card goes back to idle), and pending debug warps/actions
(dropped).

## Format

    "ITSTATE\0"  u32 format version  u32 header length
    header: game (serial), build (git hash + build date), CPU, VBlank,
            time, 160x120 RGB thumbnail
    u32 body length  u32 deflated length  u32 CRC-32 of the body
    deflated body (the sections above, each: 4-byte tag, u32 length)

A state loads only into the same build: a device's fields aren't
versioned one by one, so any other build reports "STATE n IS FROM ANOTHER
BUILD" instead of guessing.

## Verification (2026-12-07)

Round trips on the interpreter: Wine Cellar field, battle mid-attack, a
menu (COMMAND open again after the load), the title with XA music, the
intro FMV (MDEC decodes continue at 15 per second after the load), and a
load in a new session on each CPU (recomp hands over to the interpreter); `PS1_STATE_VERIFY=1` re-capture equal
byte for byte. The game isn't deterministic run to run (guest time is wall
time), so continuation is checked by screenshots and the re-capture, not by
RAM hashes N VBlanks later.
