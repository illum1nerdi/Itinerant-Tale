# Cached interpreter (second CPU executor)

Releases run the game's code from the player's disc through a cached
interpreter, so no translation of the game's code ships (ROADMAP, "Public
releases" and "Cached interpreter CPU backend"). This note describes how the
recompiled path hands control around today, and how the interpreter plugs into
the same runtime so it behaves the same.

Code: `ps1recomp/ps1Runtime/include/runtime/interp/interpreter.h`,
`src/interp/interpreter.cpp`, the router `runtime/cpu_exec.h`; tests
`ps1Test/runtime/test_interpreter.cpp`.

## Selecting it

    PS1_CPU=interp|recomp          (env, wins)
    [runtime] cpu = "interp"       (configs/vagrant_story.toml; default recomp)
    [runtime] cpu_metadata = "..." (default generated/vagrant_story_recomp.toml)

`python -I tools/regress.py --cpu interp` runs the whole suite on it (the same
as `--env PS1_CPU=interp`; fixtures made in that run use it too);
`tools/smoke.py --env PS1_CPU=interp` one run. `PS1_INTERP_STATS=1` prints the
guest MIPS rate every 5 s; `PS1_INTERP_VERIFY=1` checks every block's words
against RAM before it runs (finds a RAM write that bypassed invalidation).
`PS1_INTERP_PROFILE=1` samples what the game thread is doing (below, "CPU
benchmark"); `PS1_DIFF=N` runs the differential test against the recompiled
code (below).

## How the recompiled path runs code

* **Register file:** `recomp_context` (`cpu_context.h`): r[32], hi/lo, cop0[16],
  cop2d/cop2c, plus `mem` (Memory) and `bios`. Shared by both executors.
* **Calls:** every MIPS function is a C++ function `(rdram, ctx)`. `jal` is a
  direct C++ call (after `r31 = pc+8`), `jr $ra` is `return`, `jr`/`jalr`
  through a register is `recomp_dispatch(addr)`: the dispatch table (boot
  EXE), then the resident overlay's copy (`recomp_overlay_lookup`, residency by
  word checks + `ps1_code_epoch`), KSEG mirrors, the BIOS vectors A0/B0/C0
  and their 0xA000/B000/C000+n sentinels (`$t1` = n), a `jr ra` trampoline,
  and a null guard (target 0 returns at once).
* **Entries from the runtime** (nested host calls, re-entrant): the boot entry
  point (main_host), native interrupts (`Bios::deliverNativeIrq` saves the
  whole context, enters libetc's trapIntr, which leaves by
  `ReturnFromException` = a C++ exception), event and CD callbacks (save/restore
  the context around each), HLE functions that call guest code (libgpu
  `_addque2`, VS host hooks' `guest::callGuest`). All now go through
  `ps1_guest_call`, which picks the executor.
* **Replaced / instrumented addresses** come from the recompiler metadata
  (`generated/vagrant_story_recomp.toml`, addresses and names only):
  `[[hle_functions]] hle = true` -> the body is `psyq_dispatch(name)`;
  `[[entry_hooks]]` (optionally `module`) -> `psyq_entry_hook(name)` then the
  translated body; `[[patches]]` -> a different word translated (flagged ones
  switched by `recomp_flag` at run time). `[[stubs]]` only replace the
  *dispatch-table* entry of two functions (VSyncCallback, CdControl); direct
  calls run the real code, so the interpreter always runs it.
* **Timing:** there is no cycle counter. Guest time is wall time, scaled by
  the speed setting (VBlank schedule, VSync(1)'s scanline clock, CD slices).
  The CPU's only contribution is its yield points: every backward conditional
  branch calls `Bios::drainPendingCallbacks()` (every execution, taken or
  not, after the delay slot), `[[idle_loops]]` call `idleWait()` on the taken
  path, `[[pump_only]]` call `pumpOnly()`. Those deliver interrupts and
  callbacks, pump the VBlank every 1024 yields, and sleep in idle loops.
* **GTE:** `ps1::GTE::<CMD>(ctx, sf, lm)`, `MVMVA(ctx, mx, mv, tv, sf, lm)`,
  `readData`/`writeData` for MFC2/MTC2/LWC2/SWC2; CFC2/CTC2 are raw cop2c.
* **Semantics the recompiler chose:** ADD/ADDI/SUB never trap (wrap); loads
  take effect at once; SYSCALL only does Enter/ExitCritical on SR; RFE is a
  no-op; MTC0/MFC0 are plain register moves; BREAK sets `ctx->pc` and throws
  `CpuException(Bp)`; invalid encodings are no-ops.

## How the interpreter plugs in

* **`Interpreter::call(ctx, addr)` = `recomp_dispatch`.** It sets `$ra` to a
  sentinel (0xFFFFFFF0), runs until a jump reaches it, then puts `$ra` back
  (what a recompiled function that restores `$ra` leaves). Guest `jal`/`jr`
  are plain control flow inside one loop, so only runtime->guest calls nest.
  Nested calls save the outer block's latches (branch decision, `jr` target,
  pending load), so an interrupt delivered from a yield point or from an I/O
  store inside a block is invisible to it. A C++ exception (BREAK,
  ReturnFromException) unwinds through the loop like through recompiled
  frames.
* **Same targets:** before running guest RAM, a block start is checked
  against the BIOS vectors/sentinels/null exactly as `recomp_dispatch` does
  (then continues at `$ra`); an HLE address runs `psyq_dispatch(name)` and
  continues at `$ra`; anything outside RAM is fatal unless
  `PS1_DISPATCH_PERMISSIVE` (then returns to `$ra`).
* **Hooks fire at the same points.** Hook lookups happen at decode time, not
  per instruction: a hooked address always starts its own block (the decoder
  ends a block before one), and the block carries the hook. An entry hook
  fires when its block is entered by a call, jump, fall-through or forward
  branch, not by a backward conditional branch (a loop inside the function
  going back to its first instruction: the recompiled path's `goto`).
  Module-scoped hooks fire only while that overlay is resident: at load the
  first four words of the function are read from the overlay binary named in
  the metadata and compared with RAM when the hook would fire.
* **Same yields:** a block that ends in a backward conditional branch calls
  `drainPendingCallbacks` / `idleWait` (taken only) / `pumpOnly` after its
  delay slot, chosen at decode time from the metadata. Same count per guest
  loop iteration, so the VBlank pump cadence, interrupt delivery and CD
  pacing match. Nothing else is accounted: like the recompiled path, guest
  speed is however fast the host runs between yields.
* **Same semantics** as the list above, except where hardware differs and the
  recompiler couldn't tell: branch conditions and `jr` targets are read
  before the delay slot runs; `jal`/`bltzal` link before the delay slot;
  **load delay:** when the instruction right after a load reads the loaded
  register (not an lwl/lwr merge), it sees the old value and the load lands
  after it (if it also writes that register, its write wins). Decided at
  decode time, inside a block only, so it costs nothing on ordinary code.
* **Patches:** an unflagged patch decodes the replacement word when RAM holds
  `expected`; a flagged one becomes an op that runs one of two pre-decoded ops
  on `recomp_flag(flag)` each time.

## The cache

* **Pre-decoded ops:** `{handler, imm, pc, rs, rt, rd, sa}`; the handler is a
  plain function (portable C++, no JIT/asm) chosen at decode, with common
  special cases folded (`li`, `move`, `b`, writes to `$zero` dropped). A block
  is a run of ops ending at a branch/jump plus its delay slot, a hooked
  address, or 256 instructions, and a terminator kind (fall / branch / jump /
  jump-register / HLE / BIOS) with its yield.
* **Lookup:** a direct-mapped table indexed by RAM word (2 MB / 4 entries) and
  keyed by the virtual PC; each block keeps three successor links
  (fall-through, taken, and the last `jr`/`jalr` target) checked by a `valid`
  flag and the PC, so loops and repeated returns don't touch the table.
* **Executor:** one switch over the op kinds, inlined into the block loop.
  Interrupts, the clock and callbacks are only looked at in the terminators
  (the recompiled path's yield points), never per instruction. Scratchpad
  loads and stores go straight to its buffer (VS keeps hot data there).
* **Invalidation:** RAM is split into 256-byte pages; a byte per page says a
  cached block covers it, with a list of those blocks. Every CPU store checks
  the byte; on a hit, only blocks overlapping the written bytes are dropped
  (data next to code doesn't evict it). A store to RAM is written directly
  (memcpy, the same release fence as `Memory::write*`, then the page byte):
  only a word under the BIOS's write watchpoint or the write log
  (`Memory::ramStoreObserved`) and anything outside RAM go through `Memory`.
  Loads and stores in the first 2 MB of KUSEG/KSEG0 take a one-test address
  path; the rest uses `Memory::toPhysical`. Writes that bypass the CPU report
  themselves through `ps1_ram_written(phys, len)` (queued, any thread, drained
  at the next block): DMA to RAM (CD, MDEC, OTC; overlays load this way), the
  HLE CdRead copy, save-state loads. Dropped blocks stay allocated (one may
  still be running) until the waste passes 16 MB; then the whole cache is
  flushed at the next block boundary of the outermost call.
* **Cache isolation** (SR.IsC) isn't modelled by the recompiled path either:
  the BIOS cache flush is HLE, and stores to code are caught by the page check
  regardless.

## Differential test (PS1_DIFF)

    PS1_CPU=interp PS1_DIFF=3 [PS1_DIFF_EVERY=2000]

Compares the two executors function by function in a normal run, so a CPU
bug shows as the function and the first differing register or RAM word,
not as a symptom minutes later. A whole-game lockstep from one save state
isn't possible here: the recompiled path keeps guest call frames on the host
stack, so it can't be snapshotted mid-game. Instead, at a guest call
(`jal`/`jalr`) on the interpreter:

1. snapshot the registers (GPRs, hi/lo, COP0, GTE), RAM and the scratchpad;
2. run the callee on the interpreter in a sandbox: only RAM and the
   scratchpad may be touched; I/O, an HLE or BIOS call, an entry hook, an idle
   wait or more than 4 M instructions abort the test (counted by cause). Yield
   points deliver nothing; `$ra` stays the real return address (the callee
   saves it like the recompiled code would) and the run stops when execution
   reaches it;
3. roll back, run the recompiled function at that address
   (`recomp_lookup`/`recomp_overlay_lookup`; `[[stubs]]` addresses skipped)
   with `Bios::setYieldsSuspended`, so nothing is pumped or delivered;
4. compare, roll back again (cached blocks on code pages the test changed are
   dropped), and let the interpreter run the call for real.

The first `N` calls of every function are tested, plus every `K`th call
(`PS1_DIFF_EVERY`). Every 5 s: `[diff] calls= tests= compared= diverged=
functions= ... skipped: io= hle= ...`; the first divergence per function:
`[diff] DIVERGED at call #n of 0x...: r4: interp=... recomp=...; RAM ...`.
The game runs several times slower meanwhile (2 MB copies per test).
Unit tests: `InterpDiffTest.*` (a stand-in recompiled function, right and
wrong; I/O in the callee; no recompiled function).

## CPU benchmark

`python -I tools/cpu_bench.py [--scene wine-cellar,battle] [--cpu interp,recomp]`
loads a fixture, runs the scene at `--speed max` with `PS1_SPEED_REPORT` and,
on the interpreter, `PS1_INTERP_PROFILE`: a sampler thread reads which zone
the game thread is in (guest code, yield points, HLE, BIOS, I/O, decoding,
hooks; the HLE function's name too). Drawing (the libgpu HLE calls: DrawOTag
runs the software rasterizer on the game thread) is taken out to give the
CPU-only ceiling, `fps / (1 - drawing share)`, and `--device-factor` scales
it to a slower CPU for an estimate (Snapdragon 8 Gen 2 is about 0.40-0.50 of
this PC's single core).

## Not done yet / known gaps

* RAM written by HLE C++ through `Memory::write*` (bios memcpy-style calls,
  cheats, step-mode pokes) isn't reported; none writes code in VS.
  `PS1_INTERP_VERIFY=1` would show it.
* A load in a branch's delay slot whose consumer is the branch target, and a
  load right before a block split, use immediate semantics (as the recompiler).
* The metadata still comes from the recompiler's TOML; a release ships that
  file (addresses and names only) and reads overlay fingerprints from the disc
  instead of `extracted/`.
* Flagged patches are assumed to be plain ALU words (the four in VS are);
  a branch in one would end the block in the wrong place.

* Differential test limits: the recompiled side isn't sandboxed (if it
  diverged into I/O or an HLE call, that isn't rolled back; into a polling
  loop, it would hang with the yields suspended), and tests are skipped while
  a write watchpoint or the write log is set. An overlay address shared by
  several overlays with `verify_resident = false` binds the first candidate,
  which could show as a false divergence (none seen).

## Status and speed (second increment, 2026-12-07)

* Unit tests: 1575 (`InterpTest.*`, `InterpDiffTest.*`; `DISABLED_Throughput`
  and `DISABLED_ThroughputCalls`, a call-heavy scratchpad loop).
* Differential test, 0 divergences: Wine Cellar walking (8358 compared,
  1050 functions), the first fight attacking (9822, 1541), boot to The
  Faerie Circle by warp with its scenes (1565, 1208). The one early report,
  VSyncCallback, is a dispatch-table stub, now skipped.
* The 40:21 sweep difference was input timing, not the CPU: both executors
  play the same ~20000-VBlank scene chain in the same wall time (about 20 s),
  but at max speed the interpreter spends more VBlanks per game frame, so the
  sweep's 20000-VBlank press window ran out mid-dialogue (recomp arrived at
  19979). With `--advance-max` (default 100000) it arrives on interp in
  24917 VBlanks; the differential test over the same route found nothing.
* `past-the-dragon` starts from the `opening` fixture with relative input
  (`repeat.cycles`) at speed 12: at max speed its fixed-VBlank presses and
  holds were a few game frames on the interpreter (more VBlanks per frame),
  and the dragon fight never ended (56 rounds in 600 s vs 11 on recomp).
  Passes on both (142 s interp, 151 s recomp).
* Speed (i9-14900K, 1x internal resolution, `--speed max`, `tools/cpu_bench.py`;
  CPU-only = without the drawing share, 30 game frames/s = 1x):

  | step | Wine Cellar fps | CPU-only | battle fps | CPU-only |
  |---|---|---|---|---|
  | increment 1 | 310 | 1082 (36x) | 329 | 791 (26x) |
  | + RAM store/load fast path | 318 | 1141 (38x) | 334 | 829 (28x) |
  | + scratchpad fast path | 326 | 1261 (42x) | 346 | 906 (30x) |
  | + `jr` target link | 328 | 1270 (42x) | 346 | 905 (30x) |
  | + executor inlined into the block loop | 333 | 1374 (46x) | 359 | 993 (33x) |

  Tried and dropped (no gain in game): lui+load/store/addiu/ori
  superinstructions (+1.6% / -0.7%, noise), threaded dispatch with GCC
  labels-as-values (+0.5%, the same as the inlined switch; +17-32% on the
  synthetic loop only). Register caching would need generated code per block
  (a JIT), which the interpreter doesn't do. The game itself is bound by
  drawing: DrawOTag (the software rasterizer, on the game thread) is 62-76%
  of the time, so the whole game moves only from 310-329 to 333-359 frames/s.
* Android estimate (Snapdragon 8 Gen 2 about 0.45 of this core): CPU-only
  ~21x in the field and ~15x in battle, far above the 4x fast-forward target;
  the renderer is what has to be fast there.
