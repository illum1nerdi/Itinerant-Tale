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
