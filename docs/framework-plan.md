# A general PS1 framework from Itinerant-Tale: extraction plan

Status: proposal (2026-12-09). **Deferred (user): start only after everything else is done.** User request: "take everything we did that isn't specific to VS (but still any insights into general PS1 interps) for use in other games."

## Where we stand

The inventory (2026-12-09) found the hardware core about 85% general already:

- **General, reusable as is:**
  - CPU interpreter, GTE, DMA, timers, MDEC, SPU.
  - CD controller and every disc format (BIN/CUE, CHD, CSO, ECM, PBP, ISO 9660, XA).
  - Save states and settings.
  - Input layer: bindings, rebinding, the active-device tracker, rumble, late poll, input scripts.
  - The renderer: software rasteriser, N× shadow, precise geometry, Vulkan/GL presenters, filters, BFI, frame cap, OSD.
  - The host UI shell: Settings, Controls, First Boot pages, texture-pack screen, strings and languages.
  - Texture replacement, logging and bug-report rings, fast forward.
  - Original icons and host strings.
- **A per-game layer already exists, for data.** It covers:
  - the game TOML (`configs/vagrant_story.toml`);
  - per-release address tables (`release_addresses.toml`, `ps1::release::addr`);
  - named entry hooks bound by address (`psyq_register_entry_hook` plus `entry_hooks.txt`);
  - guarded patches, overlay residency, PsyQ HLE binding and idle loops (`configs/*.txt` → `gen_metadata.py`);
  - `[prompt_icons]` and `[[debug.cheats]]`.
- **What is still Vagrant Story code inside the core.** Behaviour is still compiled in. The ten couplings to cut:

| # | Coupling | Where | Seam |
|---|---|---|---|
| 1 | Widescreen HUD rects (`hudShift`) and the battle-sphere special case | `gpu.cpp` ~5336, ~5580-5612, ~2970 | `[widescreen.hud]` list of `{rect, anchor}`; the sphere rule becomes a plugin predicate |
| 2 | `vs_*` hooks declared in the core registry and wired from the host | `psyq_registry.h:57-153`, `main_host.cpp` | `GamePlugin` interface (init, per-frame, per-VBlank, options) registered by serial; bodies move to `games/vagrant_story/` |
| 3 | Load-turbo / "battle resident" predicate | `main_host.cpp` ~614-1537 | generic predicate over `[load_turbo]` words (busy, state, module words, gate); the VS rule moves to the plugin |
| 4 | Bug-report RAM fields (zone/room/area) | `main_host.cpp` ~650-660 | `[report.fields]` table; the plugin names areas |
| 5 | Base serial and release table | `release.h:22`, `release.cpp:22-30` | `[game] base_serial`, `[game.releases]` |
| 6 | Cutscene / full-screen-menu detectors | `vs_widescreen.cpp` | plugin `isCutscene` / `isFullscreenMenu`, addresses in `[widescreen.detect]` |
| 7 | First Boot preview stills (TITLE.PRG, SHP, WEP) | `first_boot_stills.cpp` | plugin `StillsProvider`; the core falls back to generic art |
| 8 | Model replacement's WEP/MPD parsers | `model_replace.cpp` | `ModelFormat` interface, per-game parsers; the glTF draw path stays in the core |
| 9 | Config schema mixes identity, tuning and game options | `vagrant_story.toml` | split into identity, tuning and `[game_options]`, validated per plugin |
| 10 | Tools hard-wired to VS (`vsmap.py`, `gen_metadata.py` output name, regress markers, `port_release.py`) | `tools/` | `--game <id>` and a `games/<id>/` directory |

Housekeeping found on the way:
- `gool/emu_compat.*` is a dead leftover; delete it.
- Finish recompiler archive step 6: remove `Backend::Recomp`, `PS1_CPU`, `PS1_DIFF`, `[[stubs]]` and the dispatch externs.
- Move `debug/vs_items`, `debug/vs_rooms` and `psyq_diag.cpp` out of the core.

## Target shape

```
framework/                     (today's ps1recomp/ps1Runtime, GPL-3.0-or-later)
  runtime/ cpu gte gpu spu mdec cdrom bios psyq-hle input ui save-state ...
  include/ps1/game_plugin.h    GamePlugin, StillsProvider, ModelFormat, HUD/detector hooks
  tools/   smoke regress disasm extract_disc find_overlay_base symbolize gen_metadata ...
  docs/    general PS1 notes (below), "porting a new game" guide
games/
  vagrant_story/               plugin C++ (today's psyq/vs_*.cpp, stills, formats), configs/, regress.toml, tools (vsmap, dumpers)
  <next-game>/                 an empty template: game TOML, configs/*.txt, a no-op plugin
```

- One exe per game: the framework plus one plugin, linked statically. This keeps the build simple and matches how the releases ship. A "runs any disc with no plugin" mode works today in principle; it gives you the hardware core with no hooks.
- Licence: the runtime is GPL-3.0-or-later, so the framework and every game plugin built on it are GPL too.
- The game-data rules (no ISOs, no extracted files, no game code, the guard) become framework policy and apply to every game.

## General PS1 insights worth keeping (docs/notes)

These notes are general and should move into the framework's docs:
- `interpreter.md` (cached interpreter: block cache, invalidation, delay slots, IRQ points)
- `irq.md`
- `cd-libds.md`, `cd-loader.md`
- `latency.md`, `performance.md`
- `save-states.md`, `logging.md`
- `sound-driver.md`, `input.md`
- `framebuffer-effects.md` (GPU quirks)
- `hardware-renderer.md` (design; its VS HUD sections move to the game)

These are mixed and should be split into a general half and a game half:
- `texture-replacement.md`, `model-replacement.md`
- `button-icons.md`, `bug-reports.md`, `international.md`

The rest are VS facts and stay with the game.

## Order of work (each step keeps Vagrant Story passing its full regress)

1. **Housekeeping:** delete `gool/`, finish recompiler step 6, move the `vs_` debug tables out. *Done when:* the regress is unchanged.
2. **Plugin interface:** add `game_plugin.h`, move the `vs_*` hook registration behind it (coupling 2), and select the plugin by disc serial. *Done when:* the regress is unchanged and the core has no `vs_` symbol.
3. **Data seams:** couplings 1, 3, 4, 5, 6 and 9 become config or plugin calls. *Done when:* grepping the core for VS addresses and HUD rects finds nothing.
4. **Providers:** first-boot stills and model formats (couplings 7, 8).
5. **Tools:** add `--game` (coupling 10) and move the regress markers and fixtures into `games/vagrant_story/`.
6. **Directory move:** move to `framework/` + `games/vagrant_story/`, and write a "porting a new game" guide using a second, blank game template.
7. **Prove it:** boot a second PS1 game with an empty plugin and record how far it gets. This is the real test of generality and needs the user to pick the game and supply their own disc.

Steps 1-5 are refactors inside this repo with no user-visible change. Step 6 is a move. Step 7 needs a decision from the user.

## Decisions for the user

1. **Repository:** keep one repo (`framework/` + `games/`), or split the framework into its own repo with Itinerant-Tale as its first consumer? Recommendation: one repo until a second game boots, then split.
2. **Name** of the framework.
3. **Second game** for step 7. A 3D PsyQ game with a similar engine era is the cheapest proof.
4. **When to start,** relative to playtesting Vagrant Story. The refactor touches most files, so it is best done between playtest rounds, not during one.
