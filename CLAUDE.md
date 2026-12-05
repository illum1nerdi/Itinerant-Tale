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

## Layout

- `ps1recomp/` — PS1 static recompiler (subtree, GPL-3.0-or-later); its `third_party/` deps are submodules.
- `tools/` — project-specific scripts (`guard_game_data.py`: game-data commit guard).
- `assets/` — shipped original / AI-generated assets + `MANIFEST.toml` provenance log.
- `game_assets/` — UI assets built from the user's disc at runtime (ignored).
- `generated/` — recompiler output; only `*.toml` metadata is tracked.
- `external/` — read-only upstream reference clone (ignored).
