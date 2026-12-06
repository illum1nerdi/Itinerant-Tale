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
3. Verify with `python -I tools/smoke.py --build -s <secs> --tag <item>`, or the `smoke-runner` agent. If the recompiler or config changed, run `python -I tools/regen.py --build` first. Look at the screenshots. Don't infer progress from logs alone.
4. Before committing risky runtime or recompiler changes (IRQ/timing, dispatch, GPU, threading), get a `reviewer` agent pass.
5. Commit and push the checkpoint, following the rules above. Add a PROGRESS.md entry with evidence (run dir, census numbers, what's on screen). Tick or split the ROADMAP item.
6. If you're blocked on a decision that is genuinely the user's (design or feel of a feature), write it under "Questions for the user" in PROGRESS.md. Then move to the next item instead of stopping.

### Keep token use down

The user wants the loop to be cheap. Send simple work to cheaper models and keep the expensive model for hard reasoning.

- **The main loop session runs on Opus,** not Fable. Switch to Fable with `/model` only for a bug that Opus has failed on twice.
- **Agent models are pinned in their frontmatter:** `smoke-runner` runs on Sonnet; `mips-analyst` and `reviewer` run on Opus. Don't override them upward.
- **Other agents: pass `model` when you dispatch.** Use `haiku` for file or log searches (`Explore`), fetching a page (`web-fetch`) and mechanical summaries; use `sonnet` for small, well-specified edits or scripts. Use `opus` only for design, debugging and review.
- **Don't spawn an agent for something that takes a few direct tool calls.** A grep, a short read or a single `smoke.py` run whose `summary.txt` is all you need is cheaper inline.
- One `mips-analyst` at a time, with a narrow question (one function or one stall), not "explain this overlay".
- Read screenshots sparingly: one or two per run, not the whole filmstrip.

Tools (all `python -I tools/<name>.py --help`):
- `regen`: extract, analyze, recompile, then configure/build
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
- `.claude/agents/` — project agents: `smoke-runner`, `mips-analyst`, `reviewer`.
- `ROADMAP.md` / `PROGRESS.md` — work queue and session log.
- `assets/` — shipped original / AI-generated assets + `MANIFEST.toml` provenance log.
- `game_assets/` — UI assets built from the user's disc at runtime (ignored).
- `generated/` — recompiler output; only `*.toml` metadata is tracked.
- `external/` — read-only upstream reference clone (ignored).
