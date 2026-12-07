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

`python -I tools/regress.py --env PS1_CPU=interp` runs the whole suite on it;
`tools/smoke.py --env PS1_CPU=interp` one run. `PS1_INTERP_STATS=1` prints the
guest MIPS rate every 5 s; `PS1_INTERP_VERIFY=1` checks every block's words
against RAM before it runs (finds a RAM write that bypassed invalidation).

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
  keyed by the virtual PC; each block keeps two successor links (fall-through,
  taken) checked by a `valid` flag, so straight-line loops don't touch the
  table.
* **Invalidation:** RAM is split into 256-byte pages; a byte per page says a
  cached block covers it, with a list of those blocks. Every CPU store checks
  the byte; on a hit, only blocks overlapping the written bytes are dropped
  (data next to code doesn't evict it). Writes that bypass the CPU report
  themselves through `ps1_ram_written(phys, len)` (queued, any thread, drained
  at the next block): DMA to RAM (CD, MDEC, OTC; overlays load this way), the
  HLE CdRead copy, save-state loads. Dropped blocks stay allocated (one may
  still be running) until the waste passes 16 MB; then the whole cache is
  flushed at the next block boundary of the outermost call.
* **Cache isolation** (SR.IsC) isn't modelled by the recompiled path either:
  the BIOS cache flush is HLE, and stores to code are caught by the page check
  regardless.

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

## Status and speed (first increment)

* Unit tests: `InterpTest.*` (20, plus `DISABLED_Throughput`, about
  560 MIPS on a synthetic loop on an i9-14900K).
* `regress.py --env PS1_CPU=interp`: 47/48. `past-the-dragon` misses its
  deadline at `--speed max` (game time runs ahead of the VBlank-keyed input
  script differently) but passes at `PS1_SPEED=4` on both executors.
* In game (1x internal resolution, `--speed max`): field about 265 game
  frames/s on both executors (8.8x; the renderer, not the CPU, is the
  limit there), battle about 250 (interp) vs 330 (recomp) frames/s. The
  interpreter runs 80-100 guest MIPS, about 2.5-3x a real R3000A at full load.
