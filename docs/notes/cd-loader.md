# CD loader: game queue, disk state machine, libds

How Vagrant Story streams files from disc, from a mips-analyst pass
(2026-12-05) over BOOT checked against rood-reverse
(`external/rood-reverse/src/SLUS_010.40/main.c` ~1906-2460,
`libds/DSSYS_1.c`, `libds/DSSYS_2.c`, `libcd/BIOS.c`), plus the opening-load
hang it explained.

## Per frame

`vs_main_gametimeUpdate(mode)` (`func_8004261C`): `VSync(mode)`, then
`processCdQueue` (`0x80044C74`), then the playtime clock at `0x80061074`
(frames, seconds, minutes, hours). In BATTLE it is called from the frame
present `func_8007629C` (flip, `DrawSync`, `PutDispEnv`/`PutDrawEnv`,
`DrawOTag`), so a stall sample through `func_8007629C` only says the main loop
is alive. Debug pause flag `0x8004A52C`; `vs_gametime_vblanksPerFrame`
`0x8005E24C` (2 in BATTLE).

## Game side

| Address | What |
|---|---|
| `0x800501E0` | `cdQueue[32]`, 20 bytes a slot: s16 state (0 free, 1 alloc, 2 reading, 3 enqueued, 4 loaded), s16 priority, lba, size, unused, dest |
| `0x80050460` | `cdQueueCount` {s16 processing, s16 queued} |
| `0x80055D10` | `disk`: u8 state (0 idle, 1 seek, 2 reading, 4 error, 5 readInit, 6/7/9 XA), +4 sectorsFetched, +8 sectorsRequested, +0xC lba, +0x10 bytes, +0x14 dest, +0x20 libds command id, +0x2C buffer mode, +0x44 frames since last read |

`processCdQueue` hands a slot to the disk state machine only while
`disk.state == 0`. A read issues `DsPacket(SPEED|SIZE1, loc, ReadN,
diskReadCommandCallback 0x80044148, -1)`; sectors arrive through
`diskReadCallback` `0x80043FB4`, which returns the disk to idle.

## libds

| Address | What |
|---|---|
| `0x8003267C` | `dsSystem`: command `+4` (`0x80032680`), param[4] `0x80032681`, paramPtr `0x80032688`, systemStatus[0] `0x8003269C` (1 ready, 2 busy), [1] `0x800326A0` (0xB command in flight), lastCom `0x800326A8`, timeout `0x800326C0` |
| `0x80039CF0` | `dsQueue.entries[8]`, 24 bytes: id, cmd, param[4], paramPtr +0xC, callback +0x10, count +0x14; head/cur/len at `0x80039DB0`/`B4`/`B8` |
| `0x80032804` | `dsReady` |

Functions: `_DsPacket2` `0x80023DAC`, DsCommand enqueue `0x80023B34`,
`parcpy` `0x80025778`, `CD_cw` `0x80021470`, `DS_send_command` `0x80024A04`,
`DS_vsync_handler` `0x80024BDC`, `DS_retry_command` `0x80024EAC`,
`DS_sync_dispatch` `0x80024F34` (libcd's sync callback).

`_DsPacket2` enqueues Pause, Setmode, Setloc and the read one entry at a time:
`id`, `cmd`, then `parcpy(e->param, ...)`, then `e->paramPtr`, callback,
count and finally `len++`. The VBlank callback (`DS_queue_vsync_cb`) and each
command's completion (`DS_sync_dispatch` -> `DS_queue_sync_cb` ->
`DS_cw(next)`) can start or advance the queue from interrupt context. An entry
is live from its **id** write, not from `len++`: `DS_queue_sync_cb` chains to
the next slot as soon as its id matches. Freed slots have `paramPtr` NULL
(`DS_CQ_next` clears them), so a half-written entry carries NULL.

## The opening-load hang (fixed)

Seen about one run in ten at 4x, more under host load: black screen after
the title times out into the opening, no CD command after a GetStat.

The dumps (`runs/20261205-223242-hang-a3` vs `-a2`) showed the game queue
slot stuck at Reading, `disk.state` 2, and libds at systemStatus {2, 0xB} with
`timeout` 0 and `dsSystem.paramPtr` NULL, `command` 2 (Setloc), `lastCom`
still 0x0E. Interrupts delivered while `_DsPacket2` was inside `parcpy` (a
VBlank starting Pause, then the Pause and Setmode completions) dispatched
the Setloc entry before its `paramPtr` was written. `CD_cw` refused it ("no
param", -2), `DS_send_command` left `timeout` at 0, and nothing in libds
retries from that state.

On hardware this can't happen: Pause alone takes tens of thousands of cycles
to complete, the enqueue about a hundred instructions. Here interrupts are
delivered at yield points, and after a host stall the drive is credited up to
six frames of time in one slice, so several completions can land at
consecutive yields inside the four-byte copy. Fix: `parcpy`'s loop yields
with `Bios::pumpOnly` (`configs/pump_only.txt`, new `[[pump_only]]` recompiler
config), so no interrupt is dispatched between an entry's `id` and its
`paramPtr` (reviewed: in both `_DsPacket2` loops and DsCommand the only yields
in that window were `parcpy`'s; it also closes the same window in
`DS_send_command`).

Remaining, not seen: the enqueue loops' own back-edges (`0x80023F98`,
`0x80024090`) still dispatch between entries. If a command completed inside a
single drain there, `DS_queue_sync_cb` would end the packet early (no
deadlock: `_DsPacket2` restarts the rest). Add them to `pump_only.txt` if it
shows up.

A watchdog recovery is possible if a similar window turns up elsewhere: if
systemStatus stays {2, 0xB} with `timeout` 0 for ~60 VBlanks, copy
`dsQueue.entries[cur].param` into `dsSystem.param`, point `paramPtr` at it and
set `timeout` to 1; `DS_retry_command` then resends on the next VBlank.

## Fast loading (`[runtime] fast_load`)

Plain data reads (ReadN, XA-ADPCM off) deliver a sector every 12,000 cycles
at 2x (24,000 at 1x), but only once the game has taken the previous one
(gated delivery: INT1 goes out at a yield point with no interrupt pending).
ReadS streams and XA reads keep the drive's real period.

Per file, `PS1_CD_TRACE=1` shows `GetStat, Setmode, Setloc, ReadN`, then a
GetStat from `DS_vsync_handler` on the next VBlank (libds waits for the
"reading" status bit before it is ready), then the sectors and a Pause from
`DsEndReadySystem`.

The sector handler is armed earlier than that GetStat. ReadN completes on
its INT3 (libcd `CD_getintr`: `CD_comAttr[0][6]` is 0, so no second
response), and `DS_sync_dispatch` -> `DS_sync_user` -> `DS_queue_sync_cb`
call the packet's callback, `diskReadCommandCallback` ->
`DsStartReadySystem`, inside the handler that acknowledges ReadN. A sector
that beats that handler is lost (`readyCallback` then sees N+1 and restarts
the read), which is why the seek after ReadN stays 4 real sector times by
default. With fast loading the GetStat ends the seek (only with gated
delivery, so the first INT1 can't overwrite the GetStat's INT3), a frame
after the arming.

The idle-loop sleep (`vblankTick`) wakes when a sector is due and yields
instead of sleeping while a fast read is delivering: a 1 ms sleep lasts a
whole frame on Windows when the timer resolution is the default 15.6 ms.

What is left is the game's own pacing: `processCdQueue` starts at most one
file per game frame, and the game works between files: the gaps from one
file's Pause to the next ReadN are 15-150 ms, in steps of about a frame
(2026-12-06, 1x). The New Game load is 21 files, so it takes ~2 s at 1x
however fast the drive is (~0.7 s at `--speed 4`).

## Load turbo (`[load_turbo]`, 2026-12-06)

While a blocking load runs, the guest goes at `speed` x (8); the sound
driver's root-counter tick is scaled by base/turbo speed per frame, so it
stays at 240/s of wall time, and the SPU is mixed by the audio device in real
time. Detection, once a VBlank (mips-analyst + `PS1_LOAD_TRACE=1` runs):

- busy: `cdQueueCount` (0x80050460) non-zero, or `disk.state` in {1, 2, 5}.
- The queue is also used in play (music via `vs_main_loadMusicSlot`, MENUn.PRG
  overlays, actor/background streaming), so while BATTLE is resident (its
  code words) a load also needs `vs_battle_screenTransitionStep` (0x800F1A48)
  in {1 map warp, 2 zone warp, 3/4 zone entry: New Game, Continue}. It is 5/6
  for fade-out and 7 for fade-in, 0 in play; the turbo drops at once on 0.
- XA (states 6/7/9) is only used by ENDING, so the CD-audio flush on a speed
  change doesn't cut anything during these loads.

Measured at 1x (log `[load-turbo] transition`): New Game 2719 -> 969 ms,
zone entry from a save 1796 -> 364 ms, zone warps 687 -> 406 / 374 ms.
Sound ticks during the turbo: 239-243/s over the long loads.
