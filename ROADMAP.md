# Itinerant Tale: Roadmap

This is the work queue for long autonomous sessions. Take the **first unchecked item** in the current phase, unless something earlier has regressed. Each item has a *done when* line, so you can tell when to stop. Log every work session in [PROGRESS.md](PROGRESS.md).

Rules of thumb:
- Verify with `tools/smoke.py` (or the `smoke-runner` agent) before ticking anything.
- Split items that turn out larger than expected. Add the sub-items here rather than carrying them in your head.
- Record findings about the game (addresses, structures) in `docs/notes/`, written as our own analysis. Never paste game code or data.
- Keep framework changes game-agnostic where reasonable. Vagrant Story specifics go in `configs/` or clearly named options.

---

## Phase 0: Infrastructure ✅
- [x] Vendor ps1-recomp (subtree) and get it building natively on Windows (MinGW)
- [x] Disc extractor, overlay base finder, disassembler, regen and smoke tools
- [x] Verified overlay memory map (`tools/vsmap.py`)
- [x] Project agents: smoke-runner, mips-analyst, reviewer
- [ ] Lockstep mode on Windows: `step_control` uses POSIX FIFOs. Port it to Windows named pipes or a localhost TCP socket, and add a Python client in `tools/step.py`.
  *Done when:* a script can step N frames, press buttons, and take a shot, all deterministically.
- [ ] Unit tests build and pass on Windows (`-DPS1RECOMP_BUILD_TESTS=ON`, ctest).
  *Done when:* ctest is green, or the failures are listed here as known issues.

## Phase 1: Boot to title screen
- [ ] **IRQ delivery.** Smoke runs show `I_STAT=0x0005 I_MASK=0x000D` forever, plus `VSync: timeout` and CD timeouts. VBlank and CD-ROM IRQs are pending and unmasked but never dispatched to the game's handlers. Vagrant Story's libetc/libcd are recompiled rather than HLE'd, unlike Crash's. Find how the runtime raises exceptions into the guest (bios event system / `drainPendingCallbacks`) and why this path never fires. Use mips-analyst on the boot code around `CD_init` (0x800324DC) and the VSync callback.
  *Done when:* there are no VSync/CD timeouts and the guest vblank counter advances at ~60/s.
- [ ] **CD-ROM reads.** The game reads files by LBA through libcd (`CdRead`/`CdReadSync`). Confirm that data lands in RAM and that callbacks fire.
  *Done when:* the log shows TITLE.PRG (LBA 256000) being read into 0x80068800.
- [ ] **Content-verified overlay dispatch.** Upstream keeps one addr→fn table. BATTLE, TITLE and ENDING share 0x80068800, so they collide, and activation only hooks BIOS FileRead. Design:
  - Recompiler: emit every overlay's functions under unique names, plus a per-address list of candidates.
  - Calls into an overlay range go through dispatch.
  - Dispatch picks the candidate whose original bytes match current RAM, checking a few words at the entry and caching per load generation.
  - Activation needs no I/O hooks.
  - `tools/gen_overlays.py` writes the `[[overlays]]` config from `tools/vsmap.py`. Function list = prologues ∪ in-range jal targets from all modules.
  *Done when:* TITLE.PRG code runs from recompiled functions, with no `unmapped call` in the 0x80068800+ range.
- [ ] **Missing functions.** Add any analyzer misses to `configs/extra_functions.txt` (or fix the analyzer). Truncated functions show up as unmapped calls into the middle of a known function.
  *Done when:* the census shows 0 unmapped calls for the boot→title path.
- [ ] **Title screen renders.**
  *Done when:* a smoke screenshot shows the title screen. The FMV may be skipped or black at this stage.

## Phase 2: Playable
Order matters here. Reach gameplay first, then do controller support **before anything else in this phase**. That is the user's top priority once we're in-game. FMV and XA can be skipped or stubbed until then if they block the path into the game.

- [ ] New Game → first area (BATTLE.PRG overlay, MAP/ZND loading, EVENT scripts). Skip or stub movies if needed.
  *Done when:* a scripted input reaches player control in the first room.
- [ ] ⭐ **TOP PRIORITY once in-game: controller support with device-matched button icons.**
  - **Input layer.** Build on SDL2 GameController, which ps1-recomp already uses (`main_host.cpp`):
    - Detect the device type with `SDL_GameControllerGetType`: Xbox 360/One/Series, PS3, PS4, PS5, Switch Pro, Joy-Cons, generic.
    - Track the **last-active device**, keyboard included. The prompts switch the moment the player touches a different device.
    - Hot-plug support.
    - Map buttons by **position**: the bottom face button is Cross/A/B(Switch). Offer a "Nintendo confirm/back swap" option.
    - Analog sticks: left stick drives movement. Right stick drives the camera, as L1/R1 rotation through pad rewriting. Find the free-look and first-person rules (see the vagrantstory_recomp facts in docs/references.md).
    - Rebindable controls, saved in config.
  - **Icon set (our own art, no third-party files).** Generate it with a script (`tools/make_button_icons.py`) as original vector shapes. That makes it reproducible at any resolution and the license is clean. AI-generated art is also allowed under `assets/README.md`. Either way, record each file in `assets/MANIFEST.toml`. Each family needs:
    - face buttons
    - shoulders/triggers (LB/RB/LT/RT, L/R/ZL/ZR, L1/R1/L2/R2)
    - Start/Select equivalents (Menu/View, +/−, Options/Share/Create)
    - D-pad directions and stick clicks

    Families: Xbox, PlayStation (3/4/5 shapes; 5 has Create/Options labels), Switch, keyboard keycaps.

    Match the in-game look: small, readable at the game's native glyph sizes (16×16 face icons, 12×9 inline text glyphs). Also produce high-res variants for the future hardware renderer and the UI.
  - **In-game icon swap.** Vagrant Story draws its button icons from its 4-bit font page in VRAM. Facts from vagrantstory_recomp, still to be verified by us:
    - round face icons at (768,128), 16×16
    - L1/R1/L2/R2 caps at (768,145), 16×12
    - inline text glyphs at (850,98), 12×9
    - CLUT at (944,223)

    Approach:
    1. Hash the stock VRAM rectangles.
    2. When they match, repaint them through a host-side VRAM write, using our icons quantized to the game's palette.
    3. Re-apply after the game reloads the font page.
    4. Never touch guest RAM.

    Later, the hardware renderer can substitute high-res icons by detecting draws from those texture coordinates.
  - **Prompts everywhere.** Menus, tutorials ("Press ○ to …"), the HUD, and the save/load screens all draw from the same font page. Verify each screen.
  - *Done when:*
    - Switching between an Xbox pad, a PS5 pad, a Switch Pro pad and the keyboard mid-game changes every visible button icon within a frame or two.
    - Screenshots of the menu ring, a tutorial prompt and the battle HUD show the right glyphs for each device.
    - Bindings persist across restarts.
- [ ] MDEC/STR FMV playback. Upstream VLC decoding is incomplete. Target `MOV/TITLE.STR` and the ENDING movies.
  *Done when:* the intro FMV plays with correct colours.
- [ ] XA ADPCM streaming audio (CD-XA, Form 2 sectors) through the SPU CD input. Used for music and voice.
  *Done when:* title music is audible and the log shows XA sectors decoded.
- [ ] Menus (MAINMENU + MENUx sub-overlays) open and close without crashes.
- [ ] Battle-effect plugins (`EFFECT/PLG*.BIN`, ~330 small overlays). Find their load address(es) and add them to vsmap/overlay config.
- [ ] Memory card save/load round-trips.
- [ ] Regression suite: recorded input scripts that reach checkpoints (title, first room, first battle, first menu). Run them in CI-like fashion with `tools/smoke.py`.

## Phase 3: Enhancements
- [ ] **Hardware renderer.** Replace the VRAM-upload presenter with a GPU renderer that consumes GP0 primitives directly. This is required for widescreen and internal resolution scaling.
  - Phase 3a: internal resolution scaling (2x/4x/native), with VRAM kept in sync for readbacks.
  - Phase 3b: optional texture filtering, and a dithering toggle (the F2 hook exists).
- [ ] **Widescreen (16:9 / 21:9).** Patch the game's GTE projection (H register / screen offset) and field-of-view culling, and widen the 2D layers. Needs mips-analyst work on the camera setup in BATTLE.PRG.
- [ ] **60 fps.** Vagrant Story renders 3D at 30 or lower and drops under load. Options: unlock the VSync(n) divisor and fix up timing-dependent logic, or interpolate frames on the host. Investigate which game timers assume 30 fps.
- [ ] **HUD/UI.** Reposition the HUD for widescreen, use crisper fonts and UI scaling. Real game art is built at runtime from the user's disc into `game_assets/` (see CLAUDE.md).
- [ ] **Faster loads.** Make CD reads instant (no seek/read timing), with an optional turbo during load screens.
- [ ] Quality of life: rebindable controls, analog stick, borderless fullscreen, settings UI, quick save/load states (`save_state.cpp` exists).

## Known issues / parking lot
- `ps1recomp` emits one giant `recompiled_out.cpp`. Builds take ~20 s for the boot EXE alone. Once BATTLE (577 KB) is added, split the emission per module or per N functions to keep builds parallel.
- Running from Git Bash: put `/c/msys64/mingw64/bin` first on PATH (`tools/smoke.py` does this already).
