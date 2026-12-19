# Logging: RAM ring, last_played.log, levels

Nothing the runtime prints reaches the disk while the game plays (flash wear
on handhelds). Every line goes into a ring in RAM. The ring is written to
`last_played.log` once: when the game quits, when the window or console is
closed, or when the process crashes.

Code: `runtime/debug/log_ring.h` (ring, capture, crash dump) and
`runtime/debug/log_level.h` (levels, `PS1_LOG`).

## How lines get into the ring

`startLogCapture()` runs first in `main()`. It points file descriptors 1 and 2
(stdout, stderr) at one pipe. A pump thread reads the pipe, splits it into
lines, and for each line:

- keeps it in the ring if the ring threshold allows it;
- writes it to the original stdout (console, a file, or the pipe smoke.py
  gave us) if the console threshold allows it.

This catches every `fmt::print`, `printf` and library message without editing
the ~380 call sites. stdout and stderr share the pipe, so the ring keeps the
real order; the console sees them merged (smoke.py already merged them). If
there is no console (GUI launch), nothing is forwarded and nothing is written
to disk during play.

## Where the file goes

`last_played.log` sits beside the memory-card folder (the same place as
`bug_reports/`): `<memcards parent>/last_played.log`. The previous run is kept
as `last_played.prev.log`. A crash also keeps its own copy, `crashes/crash_YYYYMMDD-HHMMSS.log` (local time) in the same folder, so every crash stays on record for comparison (user request, 2026-12-06); these are never deleted automatically. `PS1_LOG_DIR` overrides the folder. Both names are
in `.gitignore` and refused by `tools/guard_game_data.py`.

The first line of the file says why it was written (`game quit`, `crash:
unhandled exception`, ...), the time, and how many older bytes the ring
dropped.

A hard kill (`TerminateProcess`, power loss, smoke.py's timeout) cannot be
caught, so no file is written then.

## Crashes

On Windows an unhandled-exception filter, `std::terminate`, `SIGABRT` and the
console-close event; on POSIX `SIGSEGV/SIGBUS/SIGFPE/SIGILL/SIGABRT`. They
wait about 100 ms for the pump to drain the pipe, then write the ring (in
1 MB chunks, no allocation, preallocated path) and a `[CRASH]` line with the
exception code, address and thread id, then let the process die. A second
`[CRASH] build <commit> <platform> stack: +OFF ...` line holds the call stack
(docs/notes/crash-reports.md, which also covers reporting a crash on GitHub).

Test it: `PS1_TEST_CRASH=<vblank>[:kind]` with kind `segv` (default),
`terminate`, `abort`, `thread` (uncaught exception on a worker) or `quit`
(clean quit, to see the graceful file).

## Levels

`TRACE < DEBUG < INFO < WARN < ERROR`. Each line has a level and a tag (the
lowercased `[Tag]` it starts with). Two thresholds apply:

| sink | default | holds |
| --- | --- | --- |
| console (stdout, run.log) | INFO | what you see |
| ring (last_played.log, bug reports) | DEBUG | context the console hid |

The ring keeps DEBUG even when the console shows INFO, so a bug report has the
CD commands, script steps and event changes leading up to the bug. It is cheap
because DEBUG lines are few (CD-TRACE is capped at 4000). TRACE is kept only
when asked for.

Set the console level with `PS1_LOG_LEVEL=trace|debug|info|warn|error` or
`--log-level`. Per-tag overrides follow, matched by tag prefix and applying to
both thresholds: `PS1_LOG_LEVEL=info,dma=trace,cd=debug`.

Classification:

- TRACE: `[DMA]` per transfer, `[Frame N]` counters.
- DEBUG: `[CD-TRACE]`, `[script]`, `[EVT-DISABLE]`, `[auto]`, `[stall]`.
- INFO: start-up and config lines, `[Overlay]`, `[pad]` layout, anything else.
- WARN: lines with `WARN`, `warning`, `timeout`, `unregistered`.
- ERROR: `[DISPATCH]`, `FATAL`, `unmapped call`, `[CRASH]`, `Exception`, `failed`.

Hot sites use `PS1_LOG(ps1::log::Trace, "dma", "[DMA] ...", args)`: the level
test comes before formatting, so a disabled TRACE costs one atomic load. Older
`fmt::print` sites are classified by `classifyLine()` from the tag and
wording, so their text is unchanged and tools' regexes still match.

`tools/smoke.py` sets `PS1_LOG_LEVEL=debug,frame=trace` (census, `[script]`,
`[CD-TRACE]` and `[Frame N]` stay in run.log); `--env PS1_LOG_LEVEL=...`
overrides.

A bare `info` hides the DEBUG lines (`[script]`, `[CD-TRACE]`) and the
`[Frame N]` counters that smoke.py and regress.py read. To add DMA lines to a
smoke run use `--env PS1_LOG_LEVEL=debug,frame=trace,dma=trace`.

## Environment variables

| variable | meaning |
| --- | --- |
| `PS1_LOG_LEVEL` | console level and tag overrides (above) |
| `PS1_LOG_RAM_MB` | ring size in MB (default 50) |
| `PS1_LOG_DIR` | folder for `last_played.log` |
| `PS1_TEST_CRASH` | crash/quit test trigger |

The ring is allocated but not written at start-up, so the OS commits pages only
as the log grows. Bug reports take their `log_tail.txt` (last 4 MB) from the
ring.
