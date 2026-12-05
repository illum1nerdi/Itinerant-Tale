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

This repo is public. Square Enix's copyrighted material must never be committed. That covers disc images (`ISO/`, `*.bin`, `*.cue`, `*.iso`, `*.img`), extracted files (`extracted/`), and recompiled output derived from the game binary (`generated/`, `recompiled_out.cpp`). `.gitignore` covers these. Don't override it with `git add -f`. If something game-derived shows up in `git status`, add it to `.gitignore` instead of committing it.

## Layout

- `ps1recomp/` — PS1 static recompiler (subtree, GPL-3.0-or-later); its `third_party/` deps are submodules.
- `tools/` — project-specific scripts.
- `external/` — read-only upstream reference clone (ignored).
