# Itinerant-Tale

Remote: https://github.com/illum1nerdi/Itinerant-Tale (`origin`, branch `main`).

## Check in regularly

The user has given standing permission to commit and push to `origin/main` without asking each time.

- Commit whenever you reach a coherent, working checkpoint: a feature or fix done, a test passing, a tool added. Don't let work sit uncommitted for a long time.
- Before pushing, run `git pull --rebase --autostash origin main` (`--autostash` is needed because other sessions may have unstaged edits in this shared working tree). Other Claude sessions may be committing to this repo at the same time.
- Stage only the files you changed (`git add <paths>`, not `git add -A`). Another session may have uncommitted work in the same working tree.
- Write clear commit messages (`feat:`, `fix:`, `chore:`, `docs:` prefixes).
- Never force-push to `main`.

## Never commit game data

This repo is public. Square Enix's copyrighted material must **never** be committed. All game data lives only on the user's local drive.

**Never commit:**
- disc images (`ISO/`)
- extracted disc files (`extracted/`)
- recompiled C++ (`generated/recompiled_out.cpp`), because it's a translation of the game's code
- memory-card saves
- anything ripped, converted or traced from the game's art or audio

**Commit:**
- our own source and tools
- recompiler *metadata* (`generated/*.toml`: addresses, sizes and library function names only)
- original assets under `assets/`

**Enforcement:** [tools/guard_game_data.py](tools/guard_game_data.py) runs from `.githooks/` on every commit and push, and from CI. Locally it also fingerprints every sector of the disc image (cached in `.git/game-guard/`), so renamed or truncated copies of game files are caught.
- In a fresh clone, run `git config core.hooksPath .githooks` once.
- Never bypass the hooks (`--no-verify`, `git add -f` on ignored game paths).
- If the guard blocks a file, the file is the problem. Don't weaken the guard to get it through.

## Assets

- **Shipped assets** go in `assets/` and must be original or AI-generated. Each needs a provenance entry in `assets/MANIFEST.toml`; the format is in [assets/README.md](assets/README.md).
- **AI-generated art is allowed** and should look like Vagrant Story's style. It must never use Vagrant Story material as input: no img2img, no reference images, no traces.
- **UI that uses the game's real art** (fonts, menu frames, textures) is built **at runtime from the user's own disc** into `game_assets/`. That folder is ignored and never shipped. The app derives these assets on the user's machine after they supply a working disc image. Treat this as the design for any UI that wants real game art.

## Autonomous work loop

Long sessions run under `/loop`. Each iteration does the following:

1. Read [ROADMAP.md](ROADMAP.md) and the top of [PROGRESS.md](PROGRESS.md). Pick the first unchecked item of the current phase. If something already working has regressed, fix that first.
2. Work in small, verifiable steps. Investigate original game code with the `mips-analyst` agent, which keeps disassembly out of the main context.
3. Verify with `python -I tools/smoke.py --build -s <secs> --tag <item>`, or the `smoke-runner` agent. If `configs/*.txt` changed, run `python -I tools/gen_metadata.py` first. Look at the screenshots. Don't infer progress from logs alone.
4. Before committing risky runtime or recompiler changes (IRQ/timing, dispatch, GPU, threading), get a `reviewer` agent pass.
5. Commit and push the checkpoint, following the rules above. Add a PROGRESS.md entry with evidence (run dir, census numbers, what's on screen). Tick or split the ROADMAP item.
6. If you're blocked on a decision that is genuinely the user's (design or feel of a feature), write it under "Questions for the user" in PROGRESS.md. Then move to the next item instead of stopping.

### Keep token use down

The user wants the loop to be cheap. Measured 2026-12-08: parallel Opus worktree agents used 64% of a weekly limit in 48 h. Each agent re-reads its whole growing history on every request, so one long Opus agent costs tens of millions of tokens.

- **Concurrency (user decision, 2026-12-08):**
  - Up to **8 Sonnet agents** (`implementer`, `smoke-runner`) at once, each on an independent ROADMAP item in different files.
  - At most **2 Opus agents** (`general-purpose` opus, `mips-analyst`, `reviewer`) at once, and they count toward the 8.
  - With many agents running, regress runs inside agents should use `-j 2`, because heavy load causes timing flakes (seen 2026-12-08). Re-run a failing checkpoint alone before believing it.
  - Framerate-dependent tests (frame pacing, BFI, afterglow, perf timings, 60 fps, latency) need at most 1-2 game copies running on the whole machine (user, 2026-12-08: four at once made the PC stutter). Agents skip those measurements while others run; the main session does them alone after merging.
  - Merge and run the full regress in the main session one branch at a time.
  - **Unattended hours (user, 2026-12-08; weekdays added 2026-12-09):** weeknights 22:00-06:00 local time (nights starting Monday to Friday) and weekdays 07:00-16:00 (Monday to Friday, the user is at work), nobody is using the PC; maximize workers, so CPU use can go high: regress at `-j 6` and agent regress at `-j 4`, and more game copies at once. Framerate-dependent measurements still need the machine quiet: run them alone, ideally at the start or end of the window. Outside those hours, keep the limits above.
- **The escalation ladder for dispatch:**
  1. **Inline (main session):** a grep, a short read, a single `smoke.py` run, merging, logging, small doc edits. Don't spawn for a few tool calls.
  2. **`haiku`:** searches (`Explore`), page fetches (`web-fetch`), mechanical summaries.
  3. **`implementer` agent (pinned to Sonnet):** the default for ROADMAP feature, fix, tool and packaging work with a clear spec. It carries the setup, verification and commit rules, so keep dispatch prompts short: task, done-when, contact sheet path, attribution lines.
  4. **`general-purpose` with `model: opus`:** only for hard reverse-engineering, design with real trade-offs, or a bug an `implementer` reported blocked twice. Say why in the dispatch description.
  5. **Fable:** only for a bug Opus has failed on twice (`/model`).
- **Pinned agents:** `smoke-runner` runs on Sonnet; `implementer` on Sonnet; `mips-analyst` and `reviewer` on Opus. Don't override them upward.
  - `mips-analyst` gets one narrow question at a time.
  - `reviewer` runs only for risky runtime changes: IRQ/timing, dispatch, GPU, memory, threading.
- **Keep agent tasks small:** one increment, roughly an hour of work. If an item is big, split it in ROADMAP first. A smaller task means a shorter history and fewer tokens per request.
- **The main session:**
  - Start a fresh session when the history gets long, roughly once a day of loop time. Leave a handoff note in PROGRESS for any in-flight branches.
  - While only waiting on agents, schedule wakeups 15-30 min apart (user decision, 2026-12-08).
  - Agents notify on completion; never poll.
- **Screenshots:** read them sparingly, one or two per run, not the whole filmstrip.
- **Worktree hygiene:** after merging an agent branch, remove its worktree. Each holds junctions to `ISO`, `extracted`, `external` and `game_assets`.
  - Delete the junctions first, with `cmd /c rmdir <junction>`, which removes only the link.
  - Then run `git worktree remove`.
  - Never `rm -rf` a worktree that still has junctions.

Tools (all `python -I tools/<name>.py --help`):
- `gen_metadata`: write `generated/vagrant_story_recomp.toml` (interpreter hooks, HLE, patches, overlays) from `configs/*.txt`
- `smoke`: build, run, then census + PNG filmstrip into `runs/` (ignored)
- `regress`: run the scripted checkpoints in `configs/regress.toml` and report PASS/FAIL. Run it before committing risky runtime changes.
- `disasm`: R3000A/GTE disassembler with `--xrefs` and `--where`; takes symbol names (`disasm.py VSync --func`)
- `import_symbols`: regenerate `tools/symbols/` names from rood-reverse (CC0)
- `vsmap`: the verified overlay memory map
- `find_overlay_base`: infer an overlay's load base
- `extract_disc`: ISO 9660 extractor

Run gotchas on Windows:
- `smoke.py` sets PATH so that `C:\msys64\mingw64\bin` comes first. Git Bash's own `/mingw64` DLLs make the exe exit with 127.
- Lockstep mode (`PS1_STEP`) still uses POSIX FIFOs. Porting it is a ROADMAP item.

## Layout

- `ps1recomp/` — PS1 static recompiler (subtree, GPL-3.0-or-later); its `third_party/` deps are submodules.
- `tools/` — project-specific scripts (see "Autonomous work loop"; `guard_game_data.py`: game-data commit guard).
- `.claude/agents/` — project agents: `implementer` (Sonnet, default for feature work), `smoke-runner`, `mips-analyst`, `reviewer`.
- `ROADMAP.md` / `PROGRESS.md` — work queue and session log.
- `assets/` — shipped original / AI-generated assets + `MANIFEST.toml` provenance log.
- `game_assets/` — UI assets built from the user's disc at runtime (ignored).
- `generated/` — recompiler output; only `*.toml` metadata is tracked.
- `external/` — read-only upstream reference clone (ignored).
