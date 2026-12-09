# Plan: archive the static recompiler, keep an interpreter-only main

Status: steps 0-5 and 7 done 2026-12-08. Step 6 (runtime cleanup) is still open: Backend::Recomp, PS1_CPU, PS1_DIFF, [[stubs]] and the recomp_dispatch externs remain in the runtime. Plan written 2026-12-08 from a read-only survey.
Premise: tag main as `archive/recompiler-2026-12-08`, then remove recompiler-only code
from main. The shipping build is already interpreter-only (`ITINERANT_GAME_CODE=OFF`,
Android `interp` flavour). Paths are relative to the repo root.

## 0. The one thing that is NOT recomp-only: the interpreter's metadata

`generated/vagrant_story_recomp.toml` (198 KB, tracked) is a runtime input of the
interpreter, not just recompiler output. Today `tools/regen.py` builds it from
`ps1Analyzer` output plus `configs/*.txt` plus `tools/gen_overlays.py`. If regen.py is
deleted with nothing in its place, hooks, HLE, idle loops, patches and overlay
residency checks vanish and the game breaks. Decide this FIRST (see "Decisions").

What the runtime reads from it (`ps1recomp/ps1Runtime/src/interp/interpreter.cpp:1966-2040`,
`Interpreter::loadMetadata`):

| TOML table | Used for | Count now |
|---|---|---|
| `[[overlays]]` (`name`, `ram_base`, `binary_path` only) | residency fingerprint for module-scoped entry hooks (`:1982-1990`, `:2011-2030`) | 88 |
| `[[hle_functions]]` with `hle = true` (`name`, `address`) | HLE interception (`:1992-1996`) | 138 total, subset hle=true |
| `[[entry_hooks]]` (`name`, `address`, `module`) | hook gating (`:1998-2030`) | 28 |
| `[[idle_loops]]`, `[[pump_only]]` | `:2033-2036` | 2, 1 |
| `[[patches]]` (`address`, `expected`, `replacement`, `flag`) | `:2041-2048` | 4 |
| `[[stubs]]` | only the PS1_DIFF differential test (`:2038-2041`) | 13 |
| `[[functions]]` (992), `[[local_jumps]]`, `[[passthroughs]]`, `[[skips]]`, `functions=[...]` and `code_ranges`/`smc_immediates` in overlays | NOT read by the interpreter. Recompiler-only. | |

Load sites: `main_host.cpp:4303` (default path `generated/vagrant_story_recomp.toml`),
`main_host.cpp:4330-4334` (load on interp), `main_host.cpp:5883` (reload on state-load).
Header doc: `ps1Runtime/include/runtime/interp/interpreter.h:45`.

Caveat to fix at the same time: `binary_path` is `../extracted/<X>/<X>.PRG`, relative to
the toml's directory (`gen_overlays.py:377-378`, `interpreter.cpp:1983-1984`). In the
release zip the toml is copied to `generated/` but `extracted/` is not shipped
(`tools/package_release.py:116-118`), so shipped builds print "no overlay binary to tell
it is resident; it fires for any code there" (`interpreter.cpp:2021-2025`). If the file
moves directory, this relative path must be rewritten. (Pre-existing weakness, not
caused by the removal.)

## 1. What the interpreter build and tools still need (keep)

### 1.1 Build graph (cite file:line)

- `CMakeLists.txt:20-33`: `ITINERANT_GAME_CODE` option; OFF forces `PS1RECOMP_USE_STUB=ON`
  (`:23`). Default ON today, so `tools/smoke.py` / `tools/regen.py` builds in `build/game`
  are recomp builds. After removal the stub path becomes the only path.
- `ps1recomp/ps1Runtime/CMakeLists.txt:~287-312` (RECOMP_SRC selection) and `:340-342`
  (`PS1RECOMP_NO_GAME_CODE` define). Keep `src/recompiled_out_stub.cpp` (it defines
  `recomp_init_dispatch_table`, `recomp_dispatch`, `recomp_lookup`,
  `recomp_overlay_lookup`). Many runtime files still link against these symbols:
  `main_host.cpp:433,4294`, `cpu_exec.cpp:8,40`, `bios/bios.cpp:23`,
  `bios/event_system.cpp:19`, `psyq/psyq_diag.cpp:28`, `psyq/psyq_libgpu.cpp:14`,
  `gool/emu_compat.cpp:23`, `interp/interpreter.cpp:16-18,1742-1744`,
  `include/runtime/ps1_runtime_macros.h:169,279-293`, `include/runtime/psyq/vs_guest.h:12`.
  Removing the symbols is a runtime refactor (section 4, step C); do not do it in the
  same commit as the deletions.
- `ps1Runtime` links `ps1Analyzer_lib` (`ps1Runtime/CMakeLists.txt:~335`) ONLY for
  `ps1recomp::ElfParser` (`main_host.cpp:37` include, `:4156-4191` use). So
  `ps1Analyzer/src/elf_parser.cpp` + `include/ps1recomp/elf_parser.h` (and the ELFIO
  submodule it needs, `ps1recomp/CMakeLists.txt:~30`) must stay, or the ELF path be
  rewritten. Nothing else in `ps1Runtime/` includes `<ps1recomp/...>` headers.
- `ps1recomp/CMakeLists.txt`: `add_subdirectory(ps1Analyzer)` (`:~41`),
  `ps1Recomp` (`:~42`), `ps1Interface` (`:~46-49`), tests block, Doxygen block.
- Third party still needed: fmt, toml11, libchdr (discs/CHD), Vulkan-Headers, cgltf,
  SDL2 (external), googletest if tests stay; ELFIO only if elf_parser stays.

### 1.2 Interpreter-adjacent configs (consumed by regen.py today, i.e. they are the
SOURCE of the metadata toml and must go somewhere)

| File | Becomes in toml | Runtime consumer after regen goes |
|---|---|---|
| `configs/entry_hooks.txt` | `[[entry_hooks]]` (regen.py `append_entry_hooks`) | hook names resolved by `psyq/psyq_registry.*`, `psyq_diag.cpp:1`, `psyq_libapi.cpp:110` |
| `configs/hle_enable.txt`, `hle_disable.txt` | `[[hle_functions]]` flags | interpreter HLE |
| `configs/idle_loops.txt`, `pump_only.txt` | `[[idle_loops]]`, `[[pump_only]]` | interpreter |
| `configs/patches.txt` | `[[patches]]` (runtime flags in `psyq_registry.h:139`) | interpreter |
| `configs/overlays.txt`, `overlay_functions.txt` | `[[overlays]]` via `tools/gen_overlays.py` | interpreter (name/base/binary only) |
| `configs/extra_functions.txt`, `local_jumps.txt` | analyzer/recompiler only | NONE: delete |

Hook-address gating: `[[entry_hooks]]` with `module =` get a 16-byte fingerprint read
from the overlay binary (`interpreter.cpp:2011-2030`); without the binary the hook fires
for any code at the address. `tools/check_no_game_code.py` does NOT gate hooks; it only
scans for recompiler symbol names/bytes (below).

### 1.3 Tools and CI that stay

- `tools/check_no_game_code.py:1-30`: regex `func_XXXXXXXX|overlay_NAME__XXXXXXXX`
  (`:36`) detects recompiled code in artifacts. Keep as is: it is the guard that proves
  the interpreter build has none. Used by `tools/package_release.py:33,59-99,151,184`
  and `tools/android.py:118-160,200`.
- `tools/package_release.py:92-93` (`-DITINERANT_GAME_CODE=OFF`) and `:118` (copies
  `generated/vagrant_story_recomp.toml`) and `:123` (`ps1recomp/LICENSE`): update the
  flag and the metadata path when they change. `ps1recomp/LICENSE` must keep shipping.
- `tools/guard_game_data.py:18,270-272`: keep, including the "Generated by ps1Recomp"
  header detection (a stray recompiled_out.cpp must still be blocked). `.githooks/`,
  `.github/workflows/game-data-guard.yml` unchanged.
- `tools/disasm.py`, `tools/symbols/`, `tools/import_symbols.py`, `tools/vsmap.py`,
  `tools/find_overlay_base.py`, `tools/extract_disc.py`, `tools/symbolize.py`: no
  dependency on the recompiler (only comments mention it). Keep.
  `tools/symbolize.py:5` describes `func_XXXXXXXX` names; those only exist in recomp
  builds, so its use on interp builds should be re-checked (it likely needs guest PCs
  instead).
- `tools/gen_overlays.py`: keep if option B below (needs `vsmap`, `extracted/`).
- `tools/smoke.py:35,84-104` builds `build/game` and runs it; `tools/regress.py`,
  `tools/room_sweep.py:39`, `tools/cpu_bench.py`: keep, with `--cpu recomp` removed.
- `.github/workflows/release.yml` (interp only; guard + windows + android jobs),
  `strings.yml` (check_strings.py only), `game-data-guard.yml`: no change besides doc
  comments (`release.yml:7-9`).
- Tests: `ps1recomp/ps1Test/runtime/*` (95 files) are interpreter/runtime tests and stay.
  `runtime/test_stubs.cpp:14-26` supplies `recomp_dispatch`/`recomp_lookup` for them;
  `runtime/test_interpreter.cpp` stays. CI does NOT currently build ps1Test (no ctest in
  any workflow); tests are run locally via `-DPS1RECOMP_BUILD_TESTS=ON`
  (`.claude/agents/implementer.md:34`, root `CMakeLists.txt:35` forces OFF).

## 2. Recomp-only: remove

### 2.1 Directories and files

Delete (all tracked unless noted):

- `ps1recomp/ps1Recomp/` (10 src + 9 include + CMakeLists): the recompiler proper.
- `ps1recomp/ps1Interface/` (GUI studio, 4 src + 3 include). Option
  `PS1RECOMP_BUILD_INTERFACE` and `codecov.yml` `ps1Interface` entry.
- `ps1recomp/ps1Analyzer/` EXCEPT `src/elf_parser.cpp`, `include/ps1recomp/elf_parser.h`
  (needed by `main_host.cpp`). Remove: `function_finder`, `psyq_signatures`,
  `psyq_hle_allowlist`, `config_generator`, `disc_reader`, `overlay_scanner`, `main.cpp`
  (`ps1Analyzer` exe), and `data/psyq_signatures.toml`, `data/psyq_metadata.toml`
  (confirm `ps1Runtime` never reads them: it does not; `psyq_registry.h:7,19` only
  mentions them in comments). Alternative: move elf_parser into `ps1Runtime` or
  `ps1Disc_lib` and delete the whole analyzer dir.
- `ps1recomp/ps1Test/analyzer/` (8), `ps1Test/recompiler/` (11), `ps1Test/pipeline/` (4,
  needs `test_roms/` which does not exist) and the matching blocks in
  `ps1Test/CMakeLists.txt` (`ps1Analyzer_tests` `:7-30`, `ps1Recomp_tests` `:35-55`,
  `ps1Runtime_e2e_tests` `:~182-195`, which also needs `PS1RECOMP_ANALYZER_BIN` and
  `PS1RECOMP_RECOMP_BIN`).
- `ps1recomp/tools/` (upstream ps1-recomp workflow tooling, none used by us):
  `cross_reference_psyz_symbols.py`, `extract_psyq_signatures.py`, `psyq_lib_extract.py`,
  `fix_crash_func_sizes.py`, `regen_crash.sh`, `demo_build.sh`, `production_line.py`,
  `ps1_mcp_server.py` (reads `recompiled_out.cpp`), `run_and_report.py`, `run_report.py`,
  `smoke_test.py`, `trace_replay.py`, `validate_game.py`, `ghidra/`, `pcsx_redux_mcp/`,
  `tests/`, `tools/README.md`. Verify with a grep that no root tool imports them
  (survey found none).
- `ps1recomp/configs/examples/`, `ps1recomp/ARCHITECTURE.md`, `ISSUES.md`,
  `CONTRIBUTING.md` (describe the recompile pipeline; keep `README.md`/`LICENSE`, edit
  README to say "runtime only, recompiler archived").
- Root: `tools/regen.py`, `tools/dispatch_targets.py` (reads `recompiled_out.cpp`,
  `dispatch_targets.py:27-42`), `configs/extra_functions.txt`, `configs/local_jumps.txt`.
- Ignored/untracked game-derived leftovers (local only, not part of the commit):
  `generated/recompiled_out.cpp`, `generated/*.log`, `generated/*.err`,
  `build/tools` (analyzer/recompiler binaries).
- `docs/notes/dispatch-targets.md` (recompiler dispatch analysis), `docs/port-maps/vagrantstory_recomp.md`
  (check content before deleting; may hold useful VS notes).
- `.claude/agents/` edits, not deletions (section 2.4).

Candidate extra removals (separate, optional; they are Crash Bandicoot upstream, not
VS): `ps1Runtime/src/gool/*`, `include/runtime/gool/*`, `ps1Test/runtime/test_gool*.cpp`,
`PS1RECOMP_GOOL` option. They call `recomp_dispatch` (`gool/emu_compat.cpp:23`); drop
them with step C.

### 2.2 CMake options and paths

- Root `CMakeLists.txt`: delete `ITINERANT_GAME_CODE` and `IT_GENERATED_SOURCE`
  (`:15-33`), force `PS1RECOMP_USE_STUB ON` unconditionally (or drop the option in the
  subproject), update header comment `:3-9` (still points to `regen.py`).
- `ps1recomp/CMakeLists.txt`: drop `add_subdirectory(ps1Recomp)`, `ps1Interface`,
  `PS1RECOMP_BUILD_INTERFACE`, `ps1Recomp/include` in the Doxygen list (`:~81`), and
  trim `ps1Analyzer`.
- `ps1recomp/ps1Runtime/CMakeLists.txt`: remove options `PS1RECOMP_USE_STUB`,
  `PS1RECOMP_RECOMPILED_SOURCE`, the `recompiled_out.cpp` branches and the commented
  auto-generation block (`~270-285`); `RECOMP_SRC` is just the stub; define
  `PS1RECOMP_NO_GAME_CODE` unconditionally (or delete the `#if` in `main_host.cpp:4321`
  in step C). Drop `ps1Analyzer_lib` link only if elf_parser moves.
- `android/app/CMakeLists.txt:17-25` (flavour check for `generated/recompiled_out.cpp`),
  `android/app/build.gradle:~50-70` (`interp` vs `recomp` productFlavors; keep a single
  flavour or keep `interp` named so release.yml/package_release.py names still match;
  check `release.yml` android job and `docs/android.md`), `build.gradle:136-139`
  (stages `vagrant_story_recomp.toml`; update if the metadata moves).
- `tools/android.py:13-14,85-86,118-160`: drop the `recomp` flavour (`args.flavor ==
  "recomp"`), keep `check_no_game_code`.

### 2.3 Script paths

- `tools/regress.py:8,379-402` (`--cpu` flag, `EXTRA_ENV`, "default: the config's,
  recomp"), `configs/regress.toml:357,385,998,1010,1022` (comments and per-case
  `PS1_CPU=interp`, harmless but redundant; the file is 1000+ lines, edit comments only).
- `tools/cpu_bench.py:5,91` (`--cpu interp,recomp`; make interp-only or delete the
  tool, its purpose was recomp-vs-interp comparison).
- `tools/room_sweep.py:66`, `tools/smoke.py` (no `--cpu`, but builds via default
  ITINERANT_GAME_CODE=ON, so it silently becomes the stub build: fine).
- Runtime: `cpu_exec.cpp:11,23-25` default `Backend::Recomp` and the `"recomp"`
  parse; `main_host.cpp:4297-4334` (PS1_CPU, `[runtime] cpu`, `cpu_metadata`);
  `save_state.h:70` (`cpu` byte: 0 recompiled, 1 interp) and `main_host.cpp:4687,5880-5885`
  (save-on-recomp refusal and the "state loaded on recomp switches to interpreter"
  path). Treat as step C cleanup; keep the byte in the state format for compat.
- Interpreter differential test (`PS1_DIFF`, `interpreter.h:96-108`,
  `interpreter.cpp:13-18,1677-1810`, `[[stubs]]`) compares against recompiled code;
  with no recompiler it is dead. Remove in step C.

### 2.4 Docs, CLAUDE.md, agents

- `CLAUDE.md`: header-adjacent description of "Never commit" list (keep the
  `recompiled_out.cpp` entry as a guard note); "Autonomous work loop" step 3 ("If the
  recompiler or config changed, run `python -I tools/regen.py --build` first"); the
  tool list entries `regen`, and the layout line for `ps1recomp/` (still a subtree, but
  "static recompiler" description, "`generated/`: recompiler output; only `*.toml`
  tracked", "Run gotchas" about lockstep FIFOs unaffected).
- `README.md` (12 hits), `docs/building.md` (5), `docs/android.md` (12),
  `docs/releasing.md` (10), `docs/references.md` (19), `docs/notes/interpreter.md` (38;
  rewrite as the primary design doc), `docs/notes/{overlays,irq,save-states,
  international,hardware-renderer,battle-room-render,bug-reports,...}.md` (1-15 hits
  each, mostly historical mentions: sweep, do not rewrite history).
- `ROADMAP.md` (36 hits), `PROGRESS.md` (62 hits, append-only log: leave history, add one
  entry for the archive).
- `THIRD_PARTY.md:7-14`: ps1-recomp entry stays (runtime still derives from it), but
  update "What" to say the recompiler/analyzer/GUI were removed at tag
  `archive/recompiler-2026-12-08`.
- `.claude/agents/implementer.md` (lines 7, 19: "Copy `generated\recompiled_out.cpp`
  from the main tree", 34: ps1recomp test configure line, 41), `mips-analyst.md:17-18`
  (points at `generated/recompiled_out.cpp` for `func_<ADDR>`, and at the toml for PsyQ
  names; after removal use `tools/disasm.py` + symbols), `reviewer.md:3,8,21`,
  `smoke-runner.md:3,8,18` ("If the caller changed the recompiler ... run
  `tools/regen.py --build` first").
- `assets/lang/en.toml` mentions recomp in a string; check it is a user-facing string
  before touching (`tools/check_strings.py` guards it).

## 3. Risky spots

1. **GPL subtree.** `ps1recomp/` is a git subtree (THIRD_PARTY.md:7-14). Deleting files
   in the subtree is fine for us, but any future `git subtree pull` from
   `PS1Recomp/ps1-recomp` will conflict on every deleted/modified file. Decide: freeze
   (never pull again; recommended, we already diverged heavily: `git log -- ps1recomp/`)
   or keep a thin delete list. Nothing GPL-obligating is removed; keep
   `ps1recomp/LICENSE` and the THIRD_PARTY entry, and the tag is the source offer for
   removed code. Do not rewrite history.
2. **Runtime still links recompiler-ABI symbols.** `recomp_dispatch`,
   `recomp_lookup`, `recomp_overlay_lookup`, `recomp_init_dispatch_table` (listed in 1.1)
   are called from 12 places; the stub implements them as no-ops. Dispatch still goes
   through `ps1_guest_call` (`cpu_exec.cpp:37-41`) which picks the backend by
   `g_backend`. Tests (`test_stubs.cpp:14-26`) define their own versions and some tests
   route `recomp_dispatch` through a hook (`test_bios_syscalls.cpp:654`,
   `test_event_system.cpp:148`, `test_gool_interp.cpp:14`). Keep the stub in the first
   removal pass; refactor to a single `ps1_guest_call` entry later with a reviewer pass
   (IRQ/dispatch is on the CLAUDE.md "risky" list).
3. **Default backend flips behaviour.** Today `cpu_exec.cpp:11` default is Recomp and
   `main_host.cpp:4297` too; only the stub build forces interp
   (`main_host.cpp:4321-4326`). Dev builds with ITINERANT_GAME_CODE=ON (the default
   used by `smoke.py`/regen.py) currently run recomp unless `PS1_CPU=interp`. After
   removal every dev build is the stub; regress checkpoints that lack
   `PS1_CPU=interp` (most of `configs/regress.toml`) were validated on recomp, so run
   the full regress on the stub build BEFORE the removal commit and record the baseline.
4. **Metadata source (section 0).** Biggest functional risk: deleting regen.py kills
   the only generator for `generated/vagrant_story_recomp.toml` and
   `vagrant_story_overlays.toml`. Note `generated/vagrant_story_overlays.toml` has no
   consumer in code (only mentioned in `docs/notes/international.md:74`; `regen.py`
   appends overlays into the main toml instead), so it can simply be deleted.
   Also: `.gitignore` rules for `generated/` must continue to allow `*.toml`
   (guard_game_data treats `generated/recompiled_out.cpp` as game data).
5. **Android.** Gradle flavours `interp`/`recomp` (`build.gradle:50-70`), the
   `generated/` stage step (`:136-139`), `CMakeLists.txt` check (`android/app/
   CMakeLists.txt:17-25`), `tools/android.py` flavour arg, `docs/android.md`, and
   `release.yml` android job must change together; a half-edit breaks
   `assembleInterpRelease`. `PS1_GLES`, SDL fetch and `ps1Runtime SHARED` branch
   (`ps1Runtime/CMakeLists.txt:~307-313`) are unaffected. Run
   `tools/android.py check-no-game-code` (or its renamed equivalent) on the built APK.
6. **Save states.** Format has a `cpu` byte (`save_state.h:70`) and a "state taken on
   recomp is refused/switches over" path. Do not renumber it; old states from recomp
   builds should still load on the interpreter.
7. **Guard coverage.** `check_no_game_code.py` and `guard_game_data.py` are the
   safety net against re-adding recompiled output. Do not edit them to match the
   removal; keep the symbol regex even though no recompiler remains.
8. **Hidden consumers.** Survey grepped `*.py/*.yml/*.gradle/CMakeLists/*.sh/*.toml`.
   Re-run a repo-wide grep for `ps1Recomp_lib|ps1Analyzer_lib|PS1RECOMP_RECOMP_BIN|
   regen.py|recompiled_out|vagrant_story_overlays` after each step; also the Inno Setup
   script under `installer/` and any `.claude/worktrees` leftovers (they contain old
   copies; clean worktrees per CLAUDE.md before the tag so they do not mask hits).

## 4. Suggested order (each step one commit, build + smoke + regress between)

0. Pre-flight: run `tools/regress.py -j 2` on a stub build (`-DITINERANT_GAME_CODE=OFF`)
   and record the result as the baseline; commit nothing.
1. `git tag archive/recompiler-2026-12-08 && git push origin archive/recompiler-2026-12-08`
   (user chose the tag-then-remove plan).
2. Metadata ownership (decision A or B below): freeze the interpreter metadata as
   tracked source, drop unused tables, fix `binary_path` handling. Keep its current path
   in this step to avoid touching `main_host.cpp`, `build.gradle`, `package_release.py`.
3. Flip builds: remove `ITINERANT_GAME_CODE`, make stub unconditional, drop
   `regen.py`, `dispatch_targets.py`, `extra_functions.txt`, `local_jumps.txt`,
   `generated/vagrant_story_overlays.toml`. Update `smoke-runner.md`, `implementer.md`,
   `CLAUDE.md` loop text, `docs/building.md`, `README.md`.
4. Delete `ps1Recomp`, `ps1Interface`, analyzer (minus elf_parser), their tests and
   CMake blocks, `ps1recomp/tools/`, upstream docs. Verify `cmake -S . -B build/game`
   and, once, `-DPS1RECOMP_BUILD_TESTS=ON` build and `ps1Runtime_tests` pass.
5. Android: single flavour, update gradle/CMake/`android.py`/docs, build the APK, run
   `check_no_game_code`.
6. Runtime cleanup (reviewer pass; risky): remove `Backend::Recomp`, `PS1_CPU`,
   `PS1_DIFF`, `[[stubs]]`, recomp symbol externs, optional GOOL; keep save-state byte.
7. Docs sweep (interpreter.md as primary, ROADMAP/PROGRESS entry, THIRD_PARTY update).

## Decisions needed from the user

- **Metadata source.** A: freeze `generated/vagrant_story_recomp.toml` (trimmed to the
  tables in section 0, maybe moved to `configs/interp_metadata.toml`) and delete
  `entry_hooks.txt`, `hle_*.txt`, `idle_loops.txt`, `pump_only.txt`, `patches.txt`,
  `overlays*.txt`, `gen_overlays.py`; edit the TOML directly. Simplest, loses the
  commented rationale in the .txt files unless moved into TOML comments. B: replace
  `regen.py` with a small `tools/gen_metadata.py` (no analyzer) that keeps the .txt
  workflow and `gen_overlays.py`, reading a frozen `[[hle_functions]]` list (the 138
  PsyQ matches currently come from the analyzer). More files kept, hook editing stays
  one-line-per-hook. Recommendation: B-lite if hooks keep being added often (28 hooks,
  active ROADMAP items), else A.
- Freeze the subtree (no future upstream pulls)? Recommended yes.
- Remove Crash/GOOL code in the same effort or later?
- Rename `generated/vagrant_story_recomp.toml` (it is no longer "recomp") in a separate
  commit after step 6?

## Decisions taken (main session, 2026-12-08)

The user chose the archive form (tag `archive/recompiler-2026-12-08`, then remove from main). The four items above are engineering calls, decided here:
- **Metadata source: B.** A small analyzer-free generator keeps the `configs/*.txt` workflow that agents already use (entry hooks, idle loops, patches) and writes only the tables the interpreter reads. Hand-editing a frozen TOML would drift from the `.txt` files.
- **Subtree: frozen.** No more upstream pulls into `ps1recomp/`; keep its LICENSE and the THIRD_PARTY entry.
- **GOOL / Crash code: removed with step C** (the `recomp_dispatch` refactor, with a reviewer pass), not in the first deletion pass.
- **Rename the metadata TOML** (e.g. `vagrant_story_runtime.toml`) in its own commit after step 6, together with the Android staging and packaging paths.
- **Order:** start only after the in-flight agent branches (glow, models, text, international, state-started tests) have merged. Take a stub-build interp regress baseline first.

## Step 2 done (2026-12-08): metadata generator

- `tools/gen_metadata.py` replaces `regen.py`'s metadata half. It writes only the tables
  `Interpreter::loadMetadata` reads, to the same path. Sources: `configs/psyq_matches.toml`
  (new, frozen: 136 analyzer `[[hle_functions]]` plus the 13 `[[stubs]]`), `hle_disable.txt`,
  `hle_enable.txt`, `entry_hooks.txt`, `patches.txt`, `idle_loops.txt`, `pump_only.txt`,
  `overlays.txt` + `tools/vsmap.py`. It does not import `gen_overlays.py` (which drags in
  `dispatch_targets.py` and the recompiler-only function lists); that pair can go in step 3.
- `tools/diff_metadata.py` diffs two such files on the interpreter-read tables and fields
  (`--old-git HEAD` compares with the tracked copy). Output is 42 KB instead of 198 KB.
- Corrections to this plan: entry hooks are 33, not 28 (and the tracked toml was stale: its
  hook order differed from `entry_hooks.txt`, harmless because only the order within one
  address matters). `hle_disable.txt` could not be un-applied (the analyzer's original
  `hle` flags are gone), so the frozen file holds the post-disable flags; the generator
  still applies the list, which is a no-op for those entries.
- `tools/port_release.py --coverage` needs the analyzer's `[[functions]]` table and now
  says so; the rest of that tool reads only tables kept here.
- `binary_path` residency (ROADMAP "found while mapping") is NOT fixed by the generator: the
  runtime opens that file to take a 16-byte code fingerprint, and the release has no
  `extracted/`. Fingerprints can't be written into the tracked/shipped toml (they are game
  code). The fix is a runtime one: take the fingerprint from the mounted disc image (or the
  first load of the overlay) in `interpreter.cpp`. Left for step 6 or its own item.
