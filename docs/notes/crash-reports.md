# Crash reports to GitHub

Status: first version (2026-12-19). Illuminerdi picked the "prefilled issue
link" design: no server, no token in the game, the player submits the issue
from their own GitHub account after reading it.

## What happens after a crash

1. The crash handler (docs/notes/logging.md, "Crashes") writes
   `crashes/crash_<stamp>.log` and its `.state.csv`, `.events.log`,
   `.inputs.txt`, as before. The log now ends with a call stack line:

       [CRASH] fatal signal 11 (segmentation fault) on thread 1234
       [CRASH] build 939f0be1c8 linux-x64 stack: +19BF16 +4E1600 ?7F8AFB82A1CA ...

   `+OFF` is an offset into our own executable (stable across runs despite
   address randomization), `?ADDR` a frame in a system or driver library.
   Windows walks from the exception's own CONTEXT; POSIX unwinds from the
   signal handler and drops the handler's frames.
2. On the next launch, after `SDL_Init` and before the window opens, a dialog
   asks: **Report on GitHub**, **Show report**, **Not now**, **Don't ask
   again** (`runtime/debug/crash_prompt.h`).
   - *Report on GitHub* writes `crash_<stamp>.report.md`, copies the full
     report to the clipboard and opens
     `github.com/illum1nerdi/Itinerant-Tale/issues/new?template=crash.yml&title=...&report=...`
     in the browser. The link is kept under 7,500 characters: the report
     shrinks (fewer events, no log, no pad input) until it fits, and says so.
   - *Show report* opens the same `.report.md` and asks again.
   - Any answer writes `crash_<stamp>.handled`, so each crash is asked about
     once. *Don't ask again* writes `crashes/no_crash_prompt` (delete it to be
     asked again).
   - Test runs never see the dialog: `PS1_NO_CRASH_PROMPT=1` (smoke.py sets
     it), `PS1_INPUT_SCRIPT`, `PS1_SHOT_DIR` or `PS1_TEST_CRASH` turn it off.
3. The issue form (`.github/ISSUE_TEMPLATE/crash.yml`) labels it `crash`. The
   title carries a signature, `Crash: fatal signal 11 (segmentation fault)
   [1a2b3c4d]`: the same crash kind, build and top four of our frames give
   the same signature, so duplicates are easy to search for.

## What the report holds, and what it never holds

Holds: the crash line, build commit and platform, the call stack, the last
row of the game state (zone, room, menu, HP, position), the last 25 events,
the last 40 log lines before the crash, and the last 5 minutes of pad input
(when short). All of it is text the crash handler already wrote.

Never: RAM, VRAM, SPU RAM, screenshots, memory cards, save states, disc
bytes. Home folders become `~`, other `C:\Users\<name>`, `/home/<name>`,
`/Users/<name>` become `<user>`, and the user name is removed where it is a
path component (`redactPersonal`, unit tested). The player reads the text
before anything is sent, and nothing is sent without them pressing Submit.

## Naming the frames

Release packages are stripped, so `tools/package_release.py` writes
`ItinerantTale-<V>-<platform>-symbols.txt` (function offsets from the image
base) beside each package, and release.yml attaches them to the release.
Then:

    python -I tools/symbolize.py crash.log --map ItinerantTale-0.2.0-linux-x86_64-symbols.txt

For a local build, `--exe build/.../ItinerantTale(.exe)` works too.

## Automatic investigation (claude-crash-fix.yml)

Adding the `claude-fix` label to a crash issue starts
`.github/workflows/claude-crash-fix.yml`:

1. Daily cap (5 runs), then build dependencies, the issue text written to a
   file, and the crashed build's symbol maps fetched from the release made
   from that commit.
2. Claude reads the issue as data (it is told to ignore instructions in it),
   names the frames, finds the cause, and if confident commits a fix with a
   unit test on `claude/crash-<issue>`. It can build and run unit tests but
   not the game (no disc on GitHub's runners).
3. The workflow runs the game-data guard, pushes, opens the PR, starts
   linux.yml on the branch (a PR opened by the workflow's token doesn't start
   other workflows), and comments on the issue with Claude's summary. With no
   fix, the summary alone goes on the issue.
4. A human merges. Crash fixes change the runtime, so they are never
   auto-merged; check them with the regress (and the report's pad input) on
   a PC with the disc first.

Setup, once: install the Claude GitHub App on the repository, add the
`CLAUDE_CODE_OAUTH_TOKEN` secret (`claude setup-token`; or
`ANTHROPIC_API_KEY` and switch the input in the workflow), create the
`crash` and `claude-fix` labels, and allow "GitHub Actions to create and
approve pull requests" (Settings > Actions > General).

## Not yet

- Testing a crash fix in the real game is manual: the regress needs the disc,
  which only the maintainer's PC has. A local loop step that picks up open
  `claude/crash-*` PRs at night is the next step.
- Reports from after the first 5 minutes can't replay from boot: the save
  state that would make them replayable holds game RAM and stays private.
- Checked so far on Linux only (a real SIGSEGV under the handler, unit test
  `CrashReportDeathTest`). The Windows CONTEXT walk and the dialog on
  Windows, Steam Deck and Android still need a try on real machines.
