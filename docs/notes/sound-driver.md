# Sound driver tick

Our analysis (2026-12-05) of how Vagrant Story's sound driver (the AKAO
sequencer in the boot EXE) is driven, and what the runtime has to provide.

## The tick is a root-counter event

- `Sound_Start` (0x80013938) programs root counter 2 with `SetRCnt(0xF2000002,
  0x44E8, 0x1000)` and `StartRCnt`, then registers `Sound_MainLoop`
  (0x80019A58) with BIOS `OpenEvent(0xF2000002, 2, EvMdINTR, handler)` and
  enables it. The event handle is kept at 0x8002F544.
- Counter 2 counts sysclk/8; target 0x44E8 gives **240 Hz, four ticks per
  frame**. On hardware the kernel's IRQ handler calls `DeliverEvent(0xF2000002,
  2)`, which runs the handler. Nothing else calls `Sound_MainLoop`.
- Inside the tick, fades and CD volume run every fourth tick (once a frame);
  the sequencer and the voice commit run every tick. `SetVoiceKeyOn`
  (0x80013ACC) writes KON from the voice commit.
- `Sound_ExecuteSoundVm2Function` (0x80018C30), the entry for every sound
  command from the main thread, disables the event around each command. Those
  disable/enable pairs are normal; they are not ticks.

## What the runtime does

- The game runs its own libetc interrupt dispatcher (`native_irq`), which never
  delivers BIOS root-counter events. The HLE `SetRCnt`/`StartRCnt`/`StopRCnt`
  record each counter's target, mode and running state
  (`PsyqState::rootCounters`), and the VBlank pump delivers event
  0xF2000000+n, spec 2, at the programmed rate, spread through the frame by
  guest time (`rootCounterEvents` in `main_host.cpp`).
- Before this (Loop 13) the driver never ticked: sound RAM filled, but no
  voice was ever keyed on, so the game was silent.
- Ticks queue up (at most 8, two frames' worth) and all run at the next
  drain. The game-thread pump (every 1024 yield points, plus the frame-end
  call) fires every tick that has come due in one loop, about two at a time.
  Until 2026-12-06 those coalesced into one, like a hardware IRQ latch: 55%
  of ticks were lost, the tick counter at 0x8002F54C advanced ~110 a second
  instead of 240 (DuckStation: 240), and music and sound effects played at
  45% tempo with correct pitch.
- Ticks still arrive in bursts of about two per pump, so the remaining
  rhythm jitter comes from pump cadence. A long stretch with no dispatch
  (decompression, a load) fills the cap and drops ticks: a known tempo dip.
- A tick latched before the driver disables its event (it does around every
  sound command) is held and runs after EnableEvent, never inside the
  disabled window; a closed event's ticks are dropped.
- The queue applies to every root-counter event (counters 0 and 1 too, and
  the 0xF2000003 class) in every `native_irq` game: their handlers can now
  run up to 8 times per pump, closer to hardware than one.

## Probes

| Address | Meaning |
|---|---|
| 0x8002F54C (u16) | tick counter, +240 a second when the driver runs |
| 0x80037820 | current music context pointer (default 0x800366F0; +4 active) |
| 0x80036628 | alternate music context pointer |
| 0x80037788 | queued music request |
| 0x80037890 | SFX block (+0 active channel mask) |
| 0x80039AF8 | driver flags |

`PS1_SPU_STATS=1` prints, once a second, the mixer's peak level, active
voices, key-ons, SPUCNT, main volume and how much of sound RAM is in use.

## Voices, ENVX and write timing (2026-12-07)

From the boot EXE (mips-analyst; names from rood-reverse):

- **Voice allocation reads ENVX.** `Sound_UpdateVoiceEnvelopeStates`
  (0x80015080) reads every voice's envelope level (0x1F801C0C+16n, through
  `SpuGetVoiceEnvelope` 0x8001EC84) into a table at 0x80036630 (8 bytes a
  voice, level at +4). ENVX 0 unassigns the voice; `Sound_FindFreeVoice`
  (0x80014D08) takes the first entry that is 0, and `Sound_StealQuietestVoice`
  (0x80014C58) the lowest below 0x7FFF. A voice just given out is set to
  0x7FFF until the next read. ENDX and the repeat address are never read.
- **Per tick:** one KOFF write (0x8001594C), then the parameter writes, then
  one KON (0x80015730). A full voice setup (`SetVoiceParams` 0x80013D04)
  writes volume, pitch, start, ADSR1, ADSR2, repeat; flagged updates
  (`SetVoiceParamsByFlags` 0x80013DB0) pitch, volume, start, repeat, ADSR2,
  ADSR1.
- **Cutscene streaming** (0x8001D0E4-0x8001D630) plays voice clips through SPU
  voices, double-buffered by DMA4 and SPU IRQs, and steers the loop by
  rewriting the repeat address while the voice plays.

What that needs from the SPU, and what the runtime does since:

- **ENVX in game time.** The mixer replays the game's writes a buffer (plus
  12 ms) late, so its envelope levels are 20-60 ms old: finished voices still
  read busy and the driver gave notes other voices or stole sounding ones.
  ENVX reads now walk a copy of the voice through the queued writes to the
  present (`SPU::projectedEnvelope`). Opening cutscene against DuckStation:
  key-ons on a different voice 469 → 144 of ~1470.
- **Ticks keep their spacing.** Due ticks run in bursts of about two, and the
  writes were placed in the mix by when they ran, so a tick's notes often
  landed on the previous tick's (a short effect note then lasted ~0 samples).
  Each tick's writes are now stamped with the time it was due
  (`spu::setWriteTime`, from `rootCounterEvents`), and the mixer replays
  writes 12 ms late so a tick that runs a little after its time still fits.
  First fight: key-on gaps under half their length 261 → ~20 of ~1300; mean
  error 5.7 → 2.1 ms (`PS1_SPU_TICK_STAMP=0` turns the stamping off).
- **Sample walk as hardware:** a block's End/Repeat flags act once its last
  sample has played (the whole last block is heard; ENDX is set then), a
  repeat address written while the voice plays survives later Loop Start
  flags until the next key-on, a key-off of a silent or releasing voice does
  nothing, and silent voices keep walking while IRQ9 is enabled (SwanStation,
  GPL-3.0; psx-spx).

## Comparing against DuckStation (`tools/sfx_compare.py`)

- `PS1_SPU_TRACE=<file> PS1_SPU_TRACE_TICK=0x8002F54C` logs every SPU
  register write and the driver's ENVX reads, stamped with the driver's tick
  counter, plus `K` lines for when the mixer played each key-on/off.
- `sfx_compare.py ds` records the same write stream from DuckStation through
  its GDB server (write watchpoints on the SPU registers; DuckStation pauses
  at each, so guest timing is kept) once the attract-mode opening cutscene's
  room is up; `--audio N` records its sound instead (system loopback, so
  nothing else should play).
- `diff` lines the key-on streams up by sample address (voice, pitch, ADSR,
  tick spacing); `timing` checks our replay spacing; `stats` counts key-ons,
  key-offs and same-tick steals.
- Traces and WAVs are game output: keep them in `runs/`.
