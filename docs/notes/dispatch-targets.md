# Dispatch targets (static sweep)

The room sweep found one crash class: code reached through the runtime
dispatcher at an address that is not a recompiled entry (`[DISPATCH] Unknown
target`, then a garbled screen or an abort). BATTLE 0x800DC19C builds `$ra`
by hand (`lui/addiu ra, 0x800DC274`) before branching to 0x800E48A8, so the
callee's `jr ra` lands on 0x800DC274, which was no entry ([room-sweep.md](room-sweep.md),
problem 1). The sweep only visits rooms, so this note finds the rest
statically, across the boot EXE and every recompiled overlay.

## Tool

    python -I tools/dispatch_targets.py [--module BATTLE]

Reads `generated/vagrant_story_recomp.toml` and `generated/recompiled_out.cpp`
(so run it after `tools/regen.py`). An entry is any address in the
generated dispatch tables. It reports:

- `emitted`: constant `recomp_dispatch(..., 0xADDR)` calls in the generated
  code whose target is not an entry, kept only when a branch, `j` or `$ra`
  constant in reachable code really goes there. This is the direct check: the
  emitter dispatches to exactly these addresses.
- Pattern scans over reachable code (a walk from the entries through
  fall-through, branches, `j`/`jal` and switch tables, so data inside a code
  range is not decoded as instructions):
  - `ra-const`: `lui ra` + `addiu/ori ra, ra`, a hand-made return address;
  - `la-code`: `lui rX` + `addiu/ori rY, rX` of a code address (function
    pointer or continuation);
  - `data-ptr`: a data word that points into code (runs of 2+ words into one
    function that has a `jr rX` count as switch tables and are not listed);
  - `ra-adjust`: `addiu ra, ra, N` with no `lui ra` (a return that skips N
    bytes);
  - `jalr-rd`: `jalr rd, rs` with rd != ra;
  - `xfer`: a branch or `j` out of its function into another one's middle.

  A target counts only if it decodes as code and is reachable, or sits right
  after an unconditional transfer. A `jr ra` target whose delay slot only
  writes a scratch register is skipped: the dispatcher's `jr ra` trampoline
  returns for it.

## Result (2026-12-07, USA disc, 88 recompiled overlays + boot EXE)

Before the fixes below:

| pattern | listed | real misses |
|---|---|---|
| `ra-const` out of its function | 0 (0x800DC274 already fixed) | 0 |
| `ra-const` inside its function | 7 (not listed) | 0: the emitter resumes there |
| `ra-adjust`, `jalr-rd` in reachable code | 0 | 0 |
| `data-ptr` | 4795 switch cases (not listed) + 32 | 0 |
| `la-code` | 34 (+8 inside their function) | 0 |
| `xfer` / `emitted` | 121 targets | 22 in BATTLE, MENU0, MENUF |

The 32 `data-ptr` and 34 `la-code` hits are all false positives: data
addresses inside a code range (the boot EXE's libgte tables at
0x8003FEA8-0x80040210, MAINMENU's and MENUF's byte tables, which have no
splat config so their whole file is a code range), a copy-loop bound
(boot 0x8002EF7C), the self-modified immediates BATTLE 0x80097590/0x800978F8
(`smc_immediates`), BATTLE 0x800B17F0's octant blocks (handled by
`configs/local_jumps.txt`), and PLG005's switch table (resolved by the
recompiler, whose case function has no `jr` of its own in the tool's view).

The 121 `xfer` targets: 94 come from boot `func_80040C18`, an entry that is a
math table (its "branches" are data and never run). The other 22 are real:

- **Cross-function branches into another function's middle** (BATTLE
  0x80082C38, 0x800B6424/54, 0x800D8254/78, 0x800D82A4, 0x800DB4BC/C0,
  0x800DB7B0, 0x800DBCAC, 0x800DC4EC, 0x800E44E0, 0x800E4BB4, 0x800E6768,
  0x800E6918, 0x800E6EAC, 0x800E75D4; MENU0 0x80103DBC, 0x80103DE0):
  hand-written asm and compiler tail merging share epilogues between
  functions. `tools/gen_overlays.py` already made the targets of
  unconditional `j`/`b` entries; conditional branches were missed.
- **BATTLE 0x800E6798**: 0x800E6764 branches into 0x800E678C past its
  `addu t8, ra, zero`; that function leaves with `jr t8`.
- **MENUF 0x8010412C's epilogue (0x801043D0..0x80104588)**: a bogus split
  at 0x801043C0 (a delay slot), made by `gen_overlays.py` from a data word
  at 0x80109228 that decodes as `j 0x801043C0`. The function's own branches
  to its epilogue became dispatch misses.
- **BATTLE 0x800C2B9C/0x800C2DC4**: a heuristic symbol start at 0x800C2C10
  in the middle of the asm routine 0x800C2B0C (the only `jal` to it is a
  data word) cut a loop in two.

## Fixes

- ps1Recomp `findCodePointerEntries` (code_pointers.cpp): a branch or `j` from
  live code of one function into the middle of another function of the same
  overlay makes the target a shared-block entry, through the same checks as
  pointer entries (crossings, delay slots, no call cycles, unchanged `jr` and
  `$ra` resume resolution). A target that cannot be split stays as it was.
  A `jr $rx` through a copy of `$ra` (a register the function writes nowhere
  else) no longer makes its function opaque. A cross-function target left
  alone is logged as `rejected: ... left a dispatch miss` in the build output.
  Known limit: a block that only a cross edge creates can, through the call
  cycle or `jr`-consistency checks, also drop other new entries of the same
  function (none in VS: the 9 pointer entries are unchanged).
- Emitter: any unresolved `jr $rx` returns to the host caller when `$rx`
  holds the function's entry `$ra`, setting `$ra` to it (so a caller that
  resumes by `$ra` still finds it); before, only when `$rx` was copied from
  `$ra` in the same function. A piece split off after the copy, like
  0x800E6798, now returns instead of dispatching to the mid-caller address.
- `gen_overlays.py`: cross-function `j`/`b` targets only from reachable
  code; `configs/overlay_functions.txt` takes `<OVERLAY>:-<addr>` to drop a
  wrong start (used for BATTLE 0x800C2C10).
- Unit tests: `CodePointers.BranchIntoAnotherFunctionsMiddleMakesItAnEntry`,
  `JumpInDataAfterAReturnMakesNoEntry`, `JrThroughARaCopyDoesNotBlockSplitting`,
  `BranchIntoAFunctionWithAnUnresolvedJumpIsLeftAlone`;
  `InstructionSemantics.JrThroughAnyRegisterReturnsWhenItHoldsTheEntryRa`.

Generated entries change by +20 (the 19 targets above with 0x800DB4C0, the
word after a shared delay slot; 0x800C2DF4 no longer needs one) and -2 (the
bogus BATTLE 0x800C2C10 and MENUF 0x801043C0). Afterwards the tool lists no
`emitted` miss outside the boot math table. Regress 47/47; room sweep
`runs/room_sweep-20261207-151801`: 355 arrived, no dispatch miss, only the
known 49:9 stall.

## Limits

- Only reachable code is scanned; code reached only through a pointer that
  is computed at run time (not a `lui` pair or a data word) is not found.
- Overlays that are not recompiled (`configs/overlays.txt`) are not scanned.
- `jr rX` targets the recompiler cannot resolve are not enumerated; the
  emitter dispatches them and the runtime aborts on a miss.
