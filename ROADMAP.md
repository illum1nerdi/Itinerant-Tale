# Itinerant Tale: Roadmap

This is the work queue for long autonomous sessions. Take the **first unchecked item** in the current phase, unless something earlier has regressed. Each item has a *done when* line, so you can tell when to stop. Log every work session in [PROGRESS.md](PROGRESS.md).

**Current phase: 1.**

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
- [x] Import rood-reverse names (CC0) into `tools/symbols/`. Use its `symbol_addrs.txt` (format `name = 0xADDR; // type:func`), plus the `func_XXXXXXXX`/`D_XXXXXXXX` names harvested from its sources. Make `disasm.py` print the names, and optionally use them for recompiled function names.
  *Done when:* `disasm.py 0x8001F6C4` shows `VSync`. ✅ 2,916 names (1,347 placed from C sources) in 108 module files (`tools/import_symbols.py`). Using them as recompiled function names is still open: see the parking lot.

## Phase 1: Boot to title screen
Background for every item here is in [docs/references.md](docs/references.md), "Findings".

- [x] **IRQ delivery (game-linked libetc).** ✅ 2026-12-05: `[runtime] native_irq` enters the game's own `trapIntr`; `Vcount` advances 60/s, no VSync or CD timeouts (details in `docs/notes/irq.md`). The SysEnqIntRP chains were not needed for Vagrant Story and are parked. Smoke runs show `I_STAT=0x0005 I_MASK=0x000D` constantly, plus `VSync: timeout` and `CD timeout: CD_cw:(CdlNop)`.
  - **Root cause (verified):** `ps1recomp/ps1Runtime/src/bios/syscall_c.cpp` has SysEnqIntRP and SysDeqIntRP off by one (they are C(02h)/C(03h)) and stubs both. Nothing ever delivers `I_STAT & I_MASK` to the game. Vagrant Story's libetc `startIntr` (0x8001FA68) registers a setjmp buffer with HookEntryInt (B(19h)). `trapIntr` (0x8001FB40) then expects to be resumed there on each IRQ.
  - **Fix (design from RecompOne `Interrupts.cs` / `BiosB.cs`, MIT; attribute in THIRD_PARTY.md):**
    1. Real SysEnqIntRP/DeqIntRP chains, and record the HookEntryInt buffer.
    2. At the existing polling points (backward-branch drain and function calls), when SR has IEc and IM2 set and `I_STAT & I_MASK` is nonzero, enter the handler on an exception stack. Save every register first. Then run, in order:
       1. the priority chains;
       2. the BIOS VBlank and root-counter events;
       3. restore the HookEntryInt buffer with v0=1 and run until ReturnFromException.

       Then restore the registers.
    3. Guard against re-entry.
    4. Keep the runtime's own replacement libetc path working, so Crash doesn't regress.
  - **Speed-up:** treat `v_wait`'s loop head 0x8001F864 as idle, and jump time ahead to the next device event.
  - **Reviewer pass required.**
  - *Done when:* Vcount advances ~60/s, there's no "VSync: timeout", and the smoke census has no `vsync-timeout`.
- [x] **CD-ROM IRQ2 and reads via libds.** ✅ 2026-12-05: TITLE.PRG (271 sectors) read into 0x80068800; see `docs/notes/cd-libds.md`. The game uses libds (`DS_init` 0x80024694), whose queue advances from a VSync callback. Reads go through `DslReadN`/`DsGetSector` (`diskUpdate` ~0x800443CC). The CD controller must raise IRQ2 (INT1/INT2/INT3) with sector timing. Start with data reads at about 2x and XA in real time.
  - *Done when:* there's no "CD timeout", and the log shows TITLE.PRG (LBA 256000) read into 0x80068800 by `loadTitlePrg` (0x80041F34).
- [x] **Content-verified overlay dispatch.** ✅ 2026-12-05 for TITLE/BATTLE/ENDING/INITBTL (`configs/overlays.txt`); menus and effect plugins are added with their Phase 2 items. See `docs/notes/overlays.md`.
  - Slots (`tools/vsmap.py`, 141 modules including EFFECT plugins):
    - 0x80068800: BATTLE / TITLE / ENDING
    - 0x800F9800: INITBTL / MAINMENU / SCREFF2 / EFFPURGE / PLG*
    - 0x80102800: MENUx
  - Design:
    - `tools/gen_overlays.py` writes `[[overlays]]` from vsmap. Each overlay's function list = prologues ∪ in-range jal targets from every module.
    - The recompiler gives each overlay its own function table, with unique names.
    - Calls into a slot range go through dispatch. Dispatch checks the candidates' original bytes against RAM, and caches the result per 4KB-page write epoch (a VagrantStory-Port idea, reimplemented).
    - Evict an overlay when its slot is overwritten.
    - `vs_overlay_wait` (0x80010AD4, the 1024-nop I-cache flush) can serve as an explicit "overlay changed" hint.
    - Also handle `vs_overlay_jumpToTitle`/`jumpToBattle` (a saved `$sp` followed by `j` into another module).
  - *Done when:* TITLE.PRG runs from recompiled code, with zero `unmapped call` in the slot ranges.
  - Still open: `vs_overlay_jumpToTitle`/`jumpToBattle` become nested calls, not jumps, so the host stack grows by one frame per module switch. CPU-copied overlays aren't tracked by the epoch; only the two-word recheck catches them.
- [ ] **Self-modifying code and computed jumps.**
  - BATTLE's map renderer rewrites the clip immediates at 0x80097590, 0x800978F8, 0x800980FC and 0x80098114. Emit those as RAM reads.
  - BATTLE's hand-written asm uses `addu t9,0x20; jr t9` into 0x20-byte blocks, and uses `$gp`/`$fp` as general registers. Make sure jump-table detection doesn't treat those targets as function entries.
  - *Done when:* the field renders without dispatch fallbacks at those sites.
  - 2026-12-05 (Loop 12): both parts are implemented. `[[local_jumps]]` covers the octant blocks, and the 21 self-modified `slti`/`sltiu` immediates (found by `gen_overlays.py`) are read from RAM, with the overlay resident check masking them. New Game runs with 0 dispatch misses. Still waiting on the field rendering before this can be ticked.
- [x] **Guarded patch/hook tables** ✅ 2026-12-05 (Loop 11): `configs/patches.txt` (word patches by set; `regen.py --patches dev`) and `configs/entry_hooks.txt` (runtime hooks). The recompiler fails on a mismatch or an unplaced patch. First patch: the dev logo skip. in `configs/` (`{module, address, expected_word, replacement | hook}`). Fail hard on a mismatch. This is the foundation for the logo skip, widescreen culling, prompts and 60fps.
  - *Done when:* one real patch works, e.g. the dev-only logo skip at 0x8006F6EC.
- [x] **Missing functions.** ✅ 2026-12-05 (Loop 10): 0 dispatch misses boot→title menu (`runs/20261205-155914-title-menu2`). Use `configs/extra_functions.txt` (or fix the analyzer). Truncated functions show up as unmapped calls into the middle of a known function.
  - ✅ 2026-12-05 (Loop 10): boot functions now fall through into the next function, like overlays (36 bodies; the reachable ones are rcos, MulMatrix2 and the `func_80042998` epilogue split). Original note: 18 boot functions can run off their end (sizes running into data, or ending after a conditional branch's delay slot), e.g. `func_80041B94`, `func_800490B0`, `func_8004A508`. They now return there; find their real ends or successors. List them with a scan for `return;` before the out-of-function stubs in `generated/recompiled_out.cpp`.
  - *Done when:* the census shows 0 unmapped calls for boot→title.
- [x] **Title screen renders.** ✅ 2026-12-05 (Loop 9): Start skips the FMV and the title logo appears; see `docs/notes/input.md`. The title uses 512x480 interlaced and busy-waits on RCNT1 Hcount and GPUSTAT bit 31. Both need to toggle.
  - *Done when:* a smoke screenshot shows the title screen. The FMV may be black or skipped.
  - 2026-12-05: the movie streams and decodes, and TITLE uploads the title art to VRAM. Still needed:
    - ~~**CD throughput.**~~ ~~**Ring-slot stall.**~~ ~~**24-bit display path.**~~ Done in Loop 7: the movie streams continuously.
    - ~~**Movie image is noise.**~~ Fixed in Loop 8: the intro FMV plays with correct colour.
    - ~~**Display height.**~~ ~~**Skip the movie with Start.**~~ Done in Loop 9 (pad buffers through a PadInitDirect entry hook, root counters advancing through the frame).
    - **Follow-up:** reach the title menu (New Game / Continue) and check that letting the movie run to its end also reaches the title.
- [x] **Vulkan presenter, with OpenGL as the fallback (user decision: Vulkan-first).** ✅ 2026-12-05 (Loop 11): `presenter_vulkan.cpp` (loaded through SDL; transfer-only blits, no SPIR-V yet), `--renderer`/`PS1_RENDERER`, `PS1_VULKAN_BLOCK` falls back to OpenGL. Follow-up: real shaders (sharp-bilinear, filters) need a SPIR-V toolchain. Port the current VRAM-upload presenter (OpenGL 3.3 in `main_host.cpp`) to Vulkan, and make Vulkan the default.
  - **Fallback:** if Vulkan is missing or fails to start (no loader, no suitable device, device creation or swapchain error), log why and drop to the OpenGL presenter. A `--renderer vulkan|opengl` option and a settings entry override the choice.
  - **Vulkan-first from here on:** every later graphics feature (hardware renderer, scaling, filters, PGXP, widescreen, frame generation, the second screen) is built for Vulkan first. The OpenGL path gets what's practical to keep it a working fallback.
  - Use SDL's Vulkan support (`SDL_Vulkan_CreateSurface`) and keep the backend behind one small presenter interface, so the hardware renderer later plugs into either.
  - Smoke screenshots must come from either backend (`tools/smoke.py` keeps working).
  - *Done when:* the game shows the same frames under Vulkan and OpenGL, Vulkan is picked by default, and forcing a Vulkan failure (for example, an env var that blocks it) falls back to OpenGL with a clear log line.

## Phase 2: Playable
Order matters here. Reach gameplay first, then do controller support **before anything else in this phase**. That is the user's top priority once we're in-game. FMV and XA can be skipped or stubbed until then if they block the path into the game.

- [x] New Game → first area (BATTLE.PRG overlay, MAP/ZND loading, EVENT scripts). Skip or stub movies if needed.
  *Done when:* a scripted input reaches player control in the first room.
  - **Done (Loop 17):** with `--input "1100:start,1300:cross"` and `PS1_AUTO_CROSS=240` (cutscene dialogue waits for X), the New Game opening plays in full 3D rooms and the HUD (HP 250/250, MP 50/50, RISK ZERO) is up by VBlank ~18000; a held Left from 19000 walks Ashley across the first area and the camera follows (`runs/20261205-230151-newgame-move`, disp_18960 vs disp_19620). The open defects below stay listed.
  - 2026-12-05 (Loop 13): the opening cutscene now plays (field, characters, first dialogue line), 0 dispatch misses until the dialogue advances. Open defects in the opening, reported by the user:
    - ~~**Dialogue bubbles are mangled**~~ **fixed (Loop 14):** the GPU parsed poly-lines (GP0 48-4F/58-5F, the balloon outlines) as one fixed-size segment, so the terminator and the balloon's fill triangles after it were decoded as garbage. Balloons and text boxes now draw cleanly (`runs/20261205-192327-polyline`).
    - **Background polygons missing:** scenes that should show 3D background geometry show only a red gradient. Probably fixed with the black rooms (Loop 17): the VKP Headquarters shot now draws the full city. Recheck once the user confirms which scenes looked red.
    - ~~**Intro FMV runs at a fraction of its correct speed**~~ **fixed (Loop 16):** 15 fps, 0 dropped frames.
    - ~~**No audio at all**~~ **fixed (Loop 14):** the sound driver's root-counter event was never delivered (`docs/notes/sound-driver.md`). Music sounds right; **SFX are glitchy and sometimes the wrong sound plays** (user, 2026-12-05). Sound pass after the render bugs, see Phase 2 "Sound accuracy".
    - ~~**Logo sequence overlaps**~~ **fixed (seen 2026-12-06, `runs/20261206-110404-logos`):** the publisher and Squaresoft screens are now separate, each fading in and out (brightness ramps around VBlanks 50–80 and 380–410). Probably fixed by the Loop 16 display-blanking work. Original report: after the first Now Loading screen, the Squaresoft logo is drawn over the "Published by Square Electronic Arts" screen instead of after it (they should be separate screens, probably with a fade between them). Suspect: missing fade (semi-transparent or subtractive black quad, or a fill) in the software GPU, which may also explain the dialogue bubbles.
    - ~~**Opening cutscene rooms are pitch black**~~ **fixed (Loop 17):** a recompiler bug. When a `jal`'s delay slot was also a branch target, the slot ran a second time after the call returned; in BATTLE's room object loop (0x80097344) that decremented the object count twice, so only 20 of 40 room objects were drawn. Found by comparing against DuckStation over its GDB stub (`tools/ds_ref.py`). The briefing rooms and the VKP Headquarters establishing shot now render (`runs/20261205-220735-room-fix`).
    - ~~**Title menu highlight flickers**~~ **fixed (Loop 16, user confirmed):** the presenters read the VBlank VRAM snapshot and the display state at different moments.
    - ~~**Glitch at the bottom of the screen before the intro FMV**~~ **fixed (Loop 16):** the presenter showed VRAM while the game had the display off (GP1(03h)); it now shows black.
    - ~~**Intermittent hang loading the opening after the title times out**~~ **fixed (Loop 17):** a libds race. Interrupts dispatched while `_DsPacket2` was inside `parcpy` sent Setloc with a NULL parameter pointer; `CD_cw` refused it and libds never retried. `parcpy`'s loop now yields without dispatching (`configs/pump_only.txt`, `docs/notes/cd-loader.md`). Before: 2 hangs in 20 runs; after: 0 in 16.
- [x] **`--skipintro` (user request, 2026-12-05): boot straight to the title menu.** Done (Loop 15): title menu at VBlank ~1020 instead of ~4500; the rest is load time (next item). Every test run spends ~30 s on the publisher/developer logos and the intro FMV.
  - **Logos:** TITLE's logo loop (`_displayPublisherAndDeveloper`) counts frames in s2 and ends at 364 (`slti v0,s2,364` at 0x8006F6EC); the fade-out starts at 331, and the first logo never reads the pad. vagrantstory_recomp jumps s2 to 331 there when a skip button is held (`docs/port-maps/vagrantstory_recomp.md` §6). We need an equivalent hook at that address (or patch the compare).
  - **Intro FMV:** the game itself skips it on START (VagrantStory-Port README); the runtime presses START once the movie is running.
  - Exposed as `--skipintro` / `PS1_SKIP_INTRO=1`, on by default in `smoke.py`, off by default for players (a setting later).
  - *Done when:* a run reaches the title menu within ~3 s of game start, and New Game still works from there.
- [ ] **Fast loading, VagrantStory-Port style.** Data sectors (ReadN, not XA/streaming) arrive every 24,000 cycles at 1× (12,000 at 2×), but only after the game has taken the previous sector; streaming and XA keep real timing. Replaces the speed-based load turbo, which breaks the sound driver at 8×.
  - *Done when:* NOW LOADING screens take well under a second with sound and FMV unaffected.
  - **Loop 21, first part (on for VS: `[runtime] fast_load = true`, `PS1_FAST_LOAD=0` turns it off):**
    - Plain data reads deliver a sector every 12,000 cycles. ReadS streams and XA reads keep the drive's rate, and so do the seek and the overrun hold.
    - At 1×: boot load ~3 s → ~1 s, New Game load ~8 s → ~3–4 s. Sound is unchanged.
    - **Still open:** the game now consumes at most ~380 sectors/s ("capped" drive time in `PS1_MOVIE_STATS`), so the limit is per-sector work on the game side.
    - **Loop 22, where the time goes:** a temporary probe timed each sector at 1×.
      - The game handles a sector in about 10 µs from INT1 to ack to take, and within a read sectors follow each other in under 100 µs.
      - The load time is in ~15 ms pauses, one per ~20-sector chunk: the loader issues its next ReadN once per frame. On hardware a chunk takes ~130 ms, so this never shows there. A few longer pauses are the game working between files.
      - Three changes made no difference and were reverted: waking the idle sleep on a ready sector, re-raising the delivery hint when a sector is taken, and a 1-sector seek.
      - What remains is running guest frames faster during loads, or patching the loader to queue more per frame. Both are bigger decisions, so the item stops here for now.
    - **2026-12-06 (parallel agent, merged):**
      - The idle loop's 1 ms sleep really lasted a full frame (15.6 ms Windows timer), so sectors arrived 16 per frame: the old "~15 ms pause per chunk". The sleep now wakes for a due sector and yields while a fast read is delivering.
      - The seek ends at the GetStat libds sends on the next VBlank. libds arms its sector handler earlier, when ReadN completes (`diskReadCommandCallback` 0x80044148 → DsStartReadySystem), per rood-reverse.
      - The 1× sector period is now 24,000 cycles.
      - The load turbo (`PS1_LOAD_SPEED`) is removed.
      - **Result at 1×:** boot load 0.64 → 0.33 s, New Game 2.98 → 2.16 s (reading 1.53 → 0.72 s; the 1.44 s between files is the game starting one file per frame).
      - Past-the-wyvern traced at 4×: 184 reads, 0 restarts. Reviewer: fixed as asked. Regress 5/5.
      - **Waiting on the user:** load turbo, a loader patch, or leave it (PROGRESS questions).
- [ ] **Gameplay bug reports (user request, 2026-12-05).** Once the game looks finished, the user plays it and finds bugs; they need a way to hand over what happened. Design in `docs/notes/bug-reports.md`.
- [ ] **Fast forward (user request, 2026-12-05; moved up because it speeds up every test run).** Run the game faster than real time while a button is held, or as a toggle, for example 2×, 4× or unlimited.
  - **How:** stop pacing the host loop to 60 Hz and run several guest frames per presented frame. The guest's timers stay tied to guest frames, so the game logic doesn't notice.
  - **Audio:** mute it, or play it sped up, while fast forward is active (a setting).
  - **Bindings and settings:** a hotkey and a controller binding (rebindable), with the speed set in the Settings menu (Gameplay).
  - *Done when:* holding the binding visibly speeds up a field scene and an FMV, releasing it returns to normal speed with audio back in sync, and turning it off in settings removes it.
  - 2026-12-05 (Loop 13), first part: `--speed`/`PS1_SPEED` (base speed, e.g. 4 or `max`), Tab held = `PS1_FF_SPEED` (default 4×), `smoke.py --speed`. The VBlank schedule, scanline clock and CD time slices scale with the speed. Sound isn't sped up or muted yet; bindings, the settings entry and the FMV check are still open.
  - **2026-12-06 (user): on-screen fast-forward icon.** Done: a ">>" glyph, top-right, while fast forward is active. It is drawn by the host into the composed picture (`runtime/gpu/osd.h`), never into VRAM, in both presenters and the display dumps. Scripts can hold fast forward with the `ff` pseudo-button. Verified on the title (`runs/20261206-094037-ff-icon`: disp_01500 with the icon, disp_01800 without).
  - **2026-12-06 (user): first person moved to the L3 click; R3 is fast forward only** (`[input.controls]` in configs/vagrant_story.toml).
  - 2026-12-05 (Loop 17): controller default binding is **R3 held** (user's choice). VS *does* use R3: it enters first-person view (see below). So R3 is split: held ≥250 ms = fast forward (the game never sees it), a quicker tap goes to the game as a 100 ms R3 on release (`TapOrHold`, 3 tests). Tab and R3 hold it independently; unplugging the pad releases it. Rebinding comes with the controls rebinding item.
  - 2026-12-06 (Loop 22): controls.toml `[fast_forward]` has `speed` (2–64, default 4; `PS1_FF_SPEED` overrides) and `audio = "play" | "mute"`. Mute zeroes the output but keeps the mixer running, so voices stay in step. "Play" is what already happens: the SPU mixes at real time, so the music's tempo follows the game while pitch stays put. The in-game Settings entry belongs to the Settings-menu item. The FMV check is still open.
  - **Open: high speeds break the sound driver.** At 4× everything works (field loads, sound plays: `runs/20261205-185704-ff4-noturbo`). At a constant 8× the driver ticks (0x8002F54C advances) but never writes KON. The former load turbo (8× during reads, since removed) hung on NOW LOADING (`runs/20261205-185959-turbo-hang`). Use `--speed 4` for test runs.
- [x] **Runtime tests green on Windows.** **Done (Loop 21): 1285/1285 pass.** The temp-image tests now release the file before removing it (`BinReader::close`, `VirtualFs::unloadDisc`), and the StoreImage tests expect the leading GP0(01h) Clear Cache that 2d7916c added on purpose. Earlier: `ps1Runtime_tests` builds and runs to the end on Windows (Loop 17: setenv shim, 32 MB test stack, stale CD tests updated): 1211 of 1235 pass. Left: 21 tests whose TearDown deletes a temp disc image the CD filesystem still holds open (Windows refuses; close the image before removing), and 2 GPU HLE mismatches (`PsyqHleContractTest.DrsIssuesTheStoreImageHeader`, `PsyqGpuTest` at test_psyq_gpu.cpp:333: StoreImage's GP0 header/word count).
- [ ] ⭐ **TOP PRIORITY once in-game: controller support with device-matched button icons.**
  - **Input layer.** Build on SDL2 GameController, which ps1-recomp already uses (`main_host.cpp`):
    - Detect the device type with `SDL_GameControllerGetType`: Xbox 360/One/Series, PS3, PS4, PS5, Switch Pro, Joy-Cons, generic.
    - Track the **last-active device**, keyboard and mouse included.
    - **Prompt switching is sticky (user requirement).** Prompts must never flicker because of an accidental nudge.
      - **Mouse:** a tiny bump never switches prompts. Switch only after *deliberate, repeated* movement. Default rule: accumulated motion over ~150 px, within a 500 ms window, across at least 3 separate motion events. A mouse click counts as deliberate.
      - **Analog sticks and triggers:** ignore anything inside the deadzone (~25%) and any drift.
      - **Keyboard and gamepad buttons:** a real key or button press switches immediately.
      - After a switch, require a short hold-off (~1 s) before switching back on any sub-threshold signal, so there's no ping-pong.
      - Make the thresholds config values, with a settings toggle ("Prompts follow: last device / always controller / always keyboard").
      - Unit-test the policy with synthetic event sequences: a small bump changes nothing; a sustained drag switches; a button press always switches.
      - **Done (Loop 17):** `runtime/input/active_device.h` (`ActiveDeviceTracker`, `padFamilyFromSdlType`), 14 tests in `test_active_device.cpp` (bump, single warp, drag, slow drift, click, stick drift, hold-off ping-pong, family change, mode override, SDL types). Wired into the SDL loop; changes are logged (`[input] prompts: ...`) until on-screen prompts exist. **Done (Loop 21):** the toggle and thresholds live in controls.toml `[prompts]` (`follow`, `style`, thresholds); the in-game UI for them belongs to the Settings menu item.
    - Hot-plug support.
      - **Done (Loop 20):** every pad is opened, at start-up and when plugged in. Duplicate start-up ADDED events are skipped. Unplugging lets go of the pad's held buttons, sticks and R3 (`HeldButtons::releaseSource`), and unplugging the last pad sends prompts to the keyboard (`onAllPadsRemoved`). Unit-tested; untested with real hardware (no pad on the dev machine).
    - Map buttons by **position**: the bottom face button is Cross/A/B(Switch). Offer a "Nintendo confirm/back swap" option.
      - **Done (Loop 18):** `SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS=0` (SDL2 otherwise reports Nintendo pads by label), `nintendo_swap` in controls.toml. Untested on a real Switch pad.
    - Analog sticks: left stick drives movement. Right stick drives the camera, as L1/R1 rotation through pad rewriting. Find the free-look and first-person rules (see the vagrantstory_recomp facts in docs/references.md).
      - **Done (Loop 17):** right stick X holds L1/R1 (own held-button source, so it never fights the left stick); `[input] first_person_flag` switches it to the d-pad. **Verified (Loop 18):** first person is entered with **R3**, not Select. BATTLE `vs_battle_exec` keeps camera mode at 0x800F18F0 (2 normal → 0 transition → 1 first person); entering sets 0x800F186C (`renderAllGeometry`) and 0x800F19C8 (`firstPersonRendering`) to 1, `checkFirstPersonViewExit` (0x800745EC) clears them on X (and two other buttons). `runs/20261206-000251-fp-probe2`: R3 tap at 22000 → flags 1 at 22050, camera drops to eye level (disp_22020 vs disp_22082), auto-X exits at 22110. L3, L2, R2, Select, Triangle don't enter it.
    - Rebindable controls, saved in config.
      - **Done (Loop 18, file part):** `runtime/input/bindings.h` (`Bindings`): built-in layout overlaid by `controls.toml` next to the exe (or `PS1_CONTROLS`); keyboard keys, controller buttons by SDL position name, `fast_forward` key/button, `nintendo_swap`; bad lines reported and skipped. Template `configs/controls.example.toml`. 10 tests. In-game rebinding UI belongs to the Settings menu item.
  - **Icon set (our own art, no third-party files).** Generate it with a script (`tools/make_button_icons.py`) as original vector shapes. That makes it reproducible at any resolution and the license is clean. AI-generated art is also allowed under `assets/README.md`. Either way, record each file in `assets/MANIFEST.toml`. Each family needs:
    - face buttons
    - shoulders/triggers (LB/RB/LT/RT, L/R/ZL/ZR, L1/R1/L2/R2)
    - Start/Select equivalents (Menu/View, +/−, Options/Share/Create)
    - D-pad directions and stick clicks

    Families: Xbox, PlayStation (3/4/5 shapes; 5 has Create/Options labels), Switch, keyboard keycaps.

    - **Done (Loop 18, first set):** `tools/make_button_icons.py`, dependency-free: signed-distance shapes plus our own stroke font, written straight to PNG. It writes `assets/icons/<family>.png` (native 16x16 / 16x12 and 12x9 inline), `<family>@4x.png`, `icons.toml` (rects) and its own MANIFEST block, and reproduces byte for byte. 112 icons in families xbox, playstation (+ PS3 start/select), nintendo, generic, keyboard (A-Z, 0-9, arrows, Enter/Shift/Backspace/Tab/Space/Esc). Native sizes checked at 4x zoom. Open: inline 12x9 versions are soft (hand-tuned inline shapes later); PS "Create" is a stand-in spark.

    Match the in-game look: small, readable at the game's native glyph sizes (16×16 face icons, 12×9 inline text glyphs). Also produce high-res variants for the future hardware renderer and the UI.
  - **In-game icon swap.** Vagrant Story draws its button icons from its 4-bit font page in VRAM. **Verified (Loop 18), with exact per-icon rects and order in docs/notes/button-icons.md;** the page is uploaded once at boot and never changes in the opening run. Facts from vagrantstory_recomp:
    - round face icons at (768,128), 16×16
    - L1/R1/L2/R2 caps at (768,145), 16×12
    - inline text glyphs at (850,98), 12×9
    - CLUT at (944,223)

    Approach:
    1. Hash the stock VRAM rectangles.
    2. When they match, repaint them through a host-side VRAM write, using our icons quantized to the game's palette.
    3. Re-apply after the game reloads the font page.
    4. Never touch guest RAM.

    - **Done (Loop 18, first version):** `runtime/gpu/icon_swap.h` (`IconSwap`) + `[prompt_icons]` in configs/vagrant_story.toml (page, CLUT, 12 slots with stock CRC-32s). Every 10 VBlanks on the game thread, slots holding the stock icon (or ours) get the icon for the device in use, chosen through the player's bindings (`promptIconName`: rebinding moves the icon). Quantised to the page CLUT, grey pixels limited to grey entries. `PS1_PROMPTS=xbox|playstation|nintendo|generic|keyboard|off` forces a set. Verified by decoding VRAM: `runs/*-icons-xbox2`, all 12 slots repainted. 13 tests. Open: (a) ~~not yet seen on screen~~ **seen (Loop 19):** holding L2 in play shows the face-button panel with our Xbox icons (`runs/20261206-031207-l2panel`, `disp_22600.png`); (b) the inline glyphs may be drawn with other CLUTs in text, unchecked; (c) the palette has no yellow, so Xbox Y comes out red on screen; (d) the d-pad and Start/Select pills on the page aren't mapped.

    Later, the hardware renderer can substitute high-res icons by detecting draws from those texture coordinates.
  - **Prompts everywhere.** Menus, tutorials ("Press ○ to …"), the HUD, and the save/load screens all draw from the same font page. Verify each screen.
  - *Done when:*
    - Switching between an Xbox pad, a PS5 pad, a Switch Pro pad and the keyboard mid-game changes every visible button icon within a frame or two.
    - A small accidental mouse bump while playing on a pad does **not** change the prompts.
    - Screenshots of the menu ring, a tutorial prompt and the battle HUD show the right glyphs for each device.
    - Bindings persist across restarts.
- [ ] **Debug tools (user request: early, once in-game).** Needed to test the rest of the game without replaying it. Behind a `--debug` flag or a hidden settings switch, off in normal play.
  - **Debug menu:** an overlay opened with a hotkey, drawn by the host (for example Dear ImGui, MIT), never by the game.
  - **Warp:** jump to any map and room (zone/room ID list, named where rood-reverse names them), and to an event or boss fight where that's practical.
  - **Fill inventory:** all weapons, blades, grips, gems, armour, items, keys, sigils and grimoires, written into the game's inventory tables.
  - **Max level:** max HP/MP and stats, RISK to 0, all Break Arts, Battle Abilities and spells learned. Plus toggles such as invincibility, which are cheap once the stats are mapped.
  - **Save states:** quick save and load to numbered slots with hotkeys, separate from the game's memory-card saves. Snapshot guest RAM, VRAM, SPU RAM and hardware state.
    - **Hard part:** in a static recompiler, the guest's call stack lives on the host's C++ stack, so a state can't be resumed at an arbitrary instruction. Plan: take and load states only at a quiescent point, such as the main loop's VSync wait, and restart the game thread there. Needs a design pass (mips-analyst on the main loop, reviewer on the runtime change).
  - The RAM addresses for stats, inventory and map IDs come from our own analysis plus rood-reverse names (CC0, names and addresses only). Record them in `docs/notes/`.
  - *Done when:* each tool works from the debug menu in a smoke run (warp to a later area, full inventory shown in the menu, maxed stats on the status screen), and a save state survives a save, change and load round-trip.
  - **First piece (Loop 23): cheats.** `--debug` / `PS1_DEBUG=1` turns on debug mode. In it the game's `[[debug.cheats]]` (configs/vagrant_story.toml; format in `runtime/debug/cheats.h`) hold guest values every VBlank. `PS1_CHEATS=<names>|all` switches them on until the menu exists.
    - Each cheat is a pointer chain plus an offset, holding a constant or copying another field.
    - VS has `invincible`, `full-mp` and `risk-zero`, via `vs_battle_actors[0]`→`stats` (0x800F1928, +0x3C; stats seen at 0x8011FA40).
    - Verified: the dragon fight with `invincible` keeps HP 250/250 past the point where Ashley died without it, and GAMEOVER is never read (`runs/20261206-092353-invincible`). 4 unit tests.
    - Next: the host-drawn debug menu (toggle the cheats), then warp (map/room IDs).
- [ ] MDEC/STR FMV playback. User play test 2026-12-06: the intro movie seemed to have no sound. **Sound fixed 2026-12-06 by the XA item below**; video quality still unchecked. Upstream VLC decoding is incomplete. Target `MOV/TITLE.STR` and the ENDING movies.
  *Done when:* the intro FMV plays with correct colours and at its correct speed (the user reports it runs at a fraction of full speed, 2026-12-05).
  - **Merged 2026-12-06:**
    - **Decoder accuracy:** 15bpp rounding, 9-bit wrap, truncated blocks; DuckStation comparison 77% exact bytes, max error 4.
    - **Correction:** VS has only TITLE.STR, no ENDING movies.
    - **Still open, pacing:** DuckStation shows 71% 4-VBlank gaps and no 2-gaps; ours shows 48–62% and some 2-gaps. Tie CD sector delivery to guest cycles, not host ticks, then re-measure with the same DecDCTin breakpoint method.
- [x] XA ADPCM streaming audio (CD-XA, Form 2 sectors) through the SPU CD input. Used for music and voice.
  *Done when:* title music is audible and the log shows XA sectors decoded.
  - **Done 2026-12-06 (parallel agent, merged).**
    - **Added:** the psx-spx decoder and zigzag resampler; Setfilter/Setmode filtering; Mute/Demute; the ADPCTL and ATV volume matrix; SPU CD volume and SPUCNT bits 0/2.
    - **CD port map fixed:** bank 2/3 port writes are the ATV/ADPCTL registers, not interrupt acks.
    - **After the video:** with XA on, the drive keeps the disc's pace once the game stops taking sectors (TITLE.STR carries the title music for ~37 s after the video).
    - **Result:** the intro movie and the XA title music are audible (`runs/20261206-134737-xa-fix3` in the agent worktree). Against a DuckStation recording: correlation 0.989, level ratio 1.001.
    - **Checks:** reviewer fixes applied (no data sector lost on host hitches; the queue trims backlog and flushes on speed change). 1400 tests, regress 5/5.
    - **Not part of the game:** DuckStation's sound during the logos is the BIOS boot chime, which our HLE BIOS skips.
    - **Not modelled:** XA emphasis, and the exact 18.9 kHz filter.
- [x] Menus (MAINMENU + MENUx sub-overlays) open and close without crashes. **Done (Loop 22):** one scripted run opens and closes all five COMMAND entries in the first fight: Items 0x44, Status 0x45, Data 0x47, Options 0x48, Quick Manual 0x4A (`runs/20261206-063129-menu-walk4`). Fixed on the way: the BATTLE entry 0x800C01E0 that MAINMENU calls.
- [x ] Battle-effect plugins (`EFFECT/EFFPURGE.BIN` + non-empty `PLG*.BIN`). These are all at 0x800F9800 and already in vsmap. Include them in overlay generation and verify that spell and art effects run from recompiled code.
  - **Done 2026-12-06:**
    - **Compiled:** all 119 non-empty PLG effects (67 distinct images + EFFPURGE, 443 functions).
    - **Dispatch:** a discriminator word picks between identical-looking plugins.
    - **Jump tables:** constant-base detection now covers a base register set once inside a loop with no calls.
    - **Forced in the first fight with `PS1_DEBUG_EFFECTS`:** all 119 started from recompiled code, 92 finished cleanly, and 27 stayed in state 4 under the test driver (likely the driver; watch for them in play-testing: 51, 52, 60, 66, 73–82, 87, 221, 248, 258, 259, 263, 265, 272, 273, 291, 297, 300, 301).
    - **Checks:** no dispatch misses; 228 recompiler tests; regress 6/6.
- [x] Memory card save/load round-trips.
  - **2026-12-06:** a save in the first fight (via `PS1_FLAGS=saveanywhere`) survives a restart and loads from Continue (see PROGRESS).
  - **Done 2026-12-06:** the slot 2 and overwrite saves are covered by regress (save-overwrite(+reload), save-slot2(+reload); 10/10 passed). Saving at a real save point is left for play-testing, since none is reachable from the first fight.
- [x] Regression suite: recorded input scripts that reach checkpoints (title, first room, first battle, first menu). Run them in CI-like fashion with `tools/smoke.py`.
  - **Done (Loop 22):** `python -I tools/regress.py [--build] [names]`, with checkpoints in `configs/regress.toml`: boot-to-new-game, first-fight-menu, every-submenu and l2-shortcut-panel. All 4 pass (`runs/20261206-0656..0700-regress-*`), and a must-fail config fails with exit 1.
  - Add a checkpoint whenever a new area or feature works, for example the first room after the fight or a save/load round trip.

- [ ] **Any disc-image format, with dump verification (user request, 2026-12-05).** Players supply their own copy in whatever form they have it.
  - **Formats:** BIN/CUE (single and multi-track, incl. multi-BIN), raw ISO (2048-byte, can't hold the XA/STR sectors VS needs, so detect and warn), IMG/CCD/SUB (CloneCD), MDF/MDS (Alcohol), NRG (Nero), CDI (DiscJuggler), ECM (`.bin.ecm`), CHD (MAME, via libchdr, BSD), PBP (PSP eboot, compressed, incl. multi-disc), CSO/ZSO, and the same inside ZIP/7z archives. Cue sheets with odd paths or case are resolved like emulators do.
  - **One reader interface** (sector-level, raw 2352 + subchannel where the format has it) behind the existing CD-ROM controller and `extract_disc`, so every tool works on every format.
  - **Verification:** hash every file in the image's ISO 9660 tree (and each track) and compare against a table of known-good hashes for each release (NTSC-U SLUS-01040, PAL SLES, JP SLPS, demos). The table holds only hashes and file names, no game data. Redump's published track hashes give the whole-disc check. Report: "verified good dump", "differs in N files: <names> (likely problems in <areas>)", or "unknown release". Also flag missing subchannel/LibCrypt data for PAL discs (VagrantStory-Port notes the PAL disc hangs at NOW LOADING without its .sbi).
  - *Done when:* each format above boots to the title screen, and a deliberately corrupted image is reported with the right file names.
  - **Merged 2026-12-06:**
    - **Done:** BIN/CUE, raw 2352/2336/2048, CCD/IMG/SUB, MDS/MDF, ECM, CHD (libchdr), unencrypted PBP; redump verification cached in game_assets/disc_verify.txt; parsers hardened against crafted headers.
    - **Booted:** BIN, CHD, ECM, CCD.
    - **MDS/MDF dropped (user, 2026-12-06):** no in-game check needed; the parser stays as it is, untested in game.
    - **Still open:** PBP in-game boot check; the "corrupted image names the right files" check run end to end; **CSO and CDI to add (user, 2026-12-06)**; NRG/ZIP/7z/m3u skipped (user); LibCrypt subchannel to the CD controller; ECM index built at start-up (blocks); errors shown in-game (First Boot menu), not just the log.
- [ ] **Texture and model replacement, with dumpers (user request, 2026-12-05).** Let users supply HD textures and higher-quality 3D models.
  - **Dumpers:** command-line tools that read the user's disc image (any format above) and export the game's textures (TIM, and the textures inside MPD/ZND/WEP/SHP files, with their CLUTs) to PNG, and models (WEP weapons, SHP characters, MPD rooms) to glTF, each named by a stable content hash. Output stays on the user's machine, never in this repo.
  - **Texture replacement at runtime:** the renderer identifies a texture by hashing its VRAM page region and CLUT when it's uploaded (as DuckStation and Beetle do), and draws the user's PNG (any resolution) instead. Needs the hardware renderer.
  - **Model replacement:** match the game's model data by hash at load time and draw the replacement mesh (glTF, with its own textures and higher poly count) with the original skeleton/animation where it has one. Needs mapping the game's model formats (rood-reverse has the file formats).
  - **Packs:** a folder per pack with a manifest; enable and order packs in the Settings menu.
  - *Done when:* a test pack replaces one character's textures and one weapon's model in-game, and the dumpers round-trip a sample of each format.

- [ ] **Text dumper/rebuilder and translations (user request, 2026-12-05).** Let fans translate the game into new languages.
  - **Dumper:** a command-line tool that reads the user's disc image and exports every game string (dialogue in the MPD/EVT event scripts, item/skill/menu names, help text, battle messages) to editable text files: UTF-8, one entry per string, with an id, the original, and control codes (line breaks, pauses, colours, names) written as readable tags. Output stays local.
  - **Rebuilder / runtime loader:** the game loads a translation pack (a folder of those files plus a font) and substitutes strings when the game reads them, so the disc image is never modified. Needs the game's text encoding and font table (rood-reverse documents the formats); new glyphs (accents, other scripts) go into a pack font that's built into VRAM at runtime like the other real-art UI.
  - **Layout:** the speech balloons size themselves from the text, so longer translations must fit; check line widths and offer automatic wrapping.
  - *Done when:* a dumped and re-imported English pack round-trips byte-identically, and a test pack with changed lines and accented characters shows in-game.
- [ ] **Smooth gradients and a dithering toggle (user request, 2026-12-05).** The PS1 draws Gouraud shading and blending in 15-bit colour, with a 4×4 dither to hide the banding.
  - **High-precision colour:** an option to shade, blend and store colour at 8 bits per channel (or more) in the hardware renderer, so gradients (sky, fog, lighting, the red gradient backgrounds) are smooth.
  - **Original dithering:** a toggle for the PS1 dither pattern, default on until we've compared how both look (user's call). Off in high-precision mode unless chosen.
  - *Done when:* both options work in the Settings menu and a gradient scene shows the difference.

  - **Merged 2026-12-06:**
    - **Done:** true colour (8 bits per channel through the software renderer), a dither setting (auto/on/off; F2), the GPU recorder + `tools/gpu_replay` for A/B checks, and the flat-textured modulation accuracy fix.
    - **Still open:** the Settings-menu entries (Settings menu item), and the user questions in PROGRESS.md.
- [ ] **Sound accuracy pass (after the render bugs).** User, 2026-12-05: music sounds right, but SFX glitch and sometimes the wrong effect plays. Suspects: voice allocation and key-on/key-off ordering within a tick, ADSR, sample start/loop addresses, pitch, noise, reverb, SPU IRQ. Compare against an emulator (PCSX-Redux/DuckStation) on the same scene.
  - [x] ADSR and volume sweeps per psx-spx (Loop 24): sustain level and release-rate fields were misread, and slow rates had no counter.
  - [x] Gaussian interpolation (Loop 24).
  - [x] Reverb (Loop 24), and the noise generator rewritten to spec.
  - [x] Register writes replayed in order at their sample position (Loop 24): voice settings no longer reach the old sound before its key-on, and short notes keep their length.
  - [ ] User listening test. First play test (2026-12-06, build of 10:55): "Pretty good so far", but **sound effects sound like they play too slow and/or reverb for much longer than they should**. **Fixed (2026-12-06):** the sound driver ran at 45% tempo because root-counter-2 ticks merged, and the SPU itself matched DuckStation. Our output now tracks a DuckStation recording of the opening cutscene (correlation 0.97, level within 1 dB). Needs the user's next listen; music is faster now too.
- [ ] **Framebuffer effects as the original showed them (user request, 2026-12-06: next after sound).** Make the game's own screen effects look as they did on a PS1.
  - **Already known:** both earlier reports are fixed, the logo overlap and the mangled balloons.
  - **User play test, 2026-12-06:**
    - **Map menu:** the screen isn't cleared between frames, so moving around the map leaves tracers.
    - **On-screen minimap:** only its border is drawn.
    - Both may come from GP0(E6) mask bits, which were ignored until the audit fix (VS draws with the mask bit set in some frames), from fills, or from VRAM copies. Check these first.
  - **Survey:** the semi-transparency modes (B/2+F/2, B+F, B−F, B+F/4) on every primitive type; the mask bit; fills; VRAM-to-VRAM copies, and effects that texture from the framebuffer (screen blurs, transitions, menu backdrops); the 4×4 dither on shaded and blended primitives; the display area and offsets.
  - **Method, step 1 (audit):** capture GP0 packets (`smoke.py --gp0`) in the opening cutscene, the first fight (attacks, Chain abilities), the menus and a room transition. List which features VS actually uses: blend mode per primitive type, mask bit, VRAM-to-VRAM copies, texture windows, dither. Check each against psx-spx with unit tests and fix the software GPU.
  - **Method, step 2 (reference frames):** `tools/ds_ref.py` only captures RAM. A frame comparison needs DuckStation screenshots at matching moments. Add that if step 1 leaves differences the user can see.
  - Post-process looks (CRT, scanlines) are the separate "Screen filters" item in Phase 3.
  - *Done when:* the known cases match a reference frame, and a pass through the opening, the first fight and the menus shows no effect that differs from the reference.

## Phase 3: Enhancements
- [ ] **Performance and multi-core (user request, 2026-12-06).**
  - **Constraint:** the PS1 has one CPU core and the recompiled game code must run in order on one thread. Spreading the game's own code over cores isn't possible.
    - What can be spread out: everything that runs *beside* the CPU on real hardware (GPU, SPU, MDEC, CD), plus our own post-processing.
    - **Today:** the game thread runs the recompiled code and the software rasterizer, SPU mixing and MDEC decode inline. The SDL main thread does input and presenting (Vulkan). The SDL audio callback and the disc verifier run on their own threads.
  - **Measure first:**
    - A per-frame profile (game-code time vs rasterizer vs SPU vs MDEC vs present), with `PS1_PROFILE=1` logging a breakdown.
    - Headroom at 1x on a handheld-class CPU (Steam Deck, ROG Ally) as well as the desktop.
    - Record the numbers in PROGRESS.md before optimising.
  - **Then, in order of expected payoff:**
    1. **Threaded GPU:** the game thread queues GP0/GP1 commands and a worker rasterizes them, synchronising only on VRAM reads (VRAM→CPU, GPUSTAT busy bits) and at VBlank (as DuckStation's threaded GPU does; idea only, not code).
       - Later the hardware renderer moves rasterizing onto the graphics card entirely.
       - Within the software rasterizer, split large primitives by scanline bands across worker threads.
    2. **SPU mixing** on a worker, ahead of the audio callback, fed by register writes timestamped in cycles.
    3. **MDEC decode** on a worker, with the DMA completing when the frame is ready.
    4. **CD reads and image decoding** (CHD/ECM) prefetched on a worker.
  - **Keep determinism:** lockstep, regress and save states must give identical results with threading on and off. Every worker change needs a `reviewer` pass (threading).
  - *Done when:* the profile is logged; there is a measured speed-up from the threaded GPU on the desktop and on a handheld-class CPU; and regress gives identical results threaded and unthreaded.
- [ ] **Hardware renderer.** Replace the VRAM-upload presenter with a GPU renderer that consumes GP0 primitives directly. This is required for widescreen and internal resolution scaling. Vulkan first, OpenGL as the fallback (see the Vulkan presenter item in Phase 1).
  - Phase 3a: internal resolution scaling (2x/4x/native), with VRAM kept in sync for readbacks.
  - Phase 3b: optional texture filtering, and a dithering toggle (the F2 hook exists).
- [ ] **Geometry precision: original wobble and PGXP-style de-wobbling (user goal).** A setting with two modes; the clean mode is the default.
  - **Original:** reproduce the PS1 look exactly. Vertices snap to whole pixels (the GTE's integer screen X/Y), and textures map affinely with no perspective correction. That gives the familiar texture warping and polygon jitter.
  - **Clean (PGXP-style):** keep sub-pixel precision and depth for every vertex the GTE projects, carry it alongside the integer coordinates the game sees, and render with sub-pixel positions and perspective-correct texturing. That removes the jitter and the texture warping.
    - Our own implementation of the technique. The idea is described publicly (PGXP in Beetle PSX/DuckStation); check docs/references.md licences before reading any code.
    - Track precise values through the GTE (RTPS/RTPT results, SXY FIFO), the GTE register moves and the loads/stores that copy them into GPU packets. Then match each GP0 vertex back to its precise value, and fall back to the integer vertex when there's no match, so 2D/UI primitives stay pixel-exact.
    - Needs the hardware renderer above. Watch for Vagrant Story's hand-written asm in BATTLE: it packs GTE results through the scratchpad and `$gp`/`$fp`, so tracking must follow those copies or fall back cleanly.
  - *Done when:* the same scene captured in both modes shows the original's texture warping on large floor and wall polygons, and none in the clean mode. UI and text are identical in both. The setting can be switched at runtime.
- [ ] **Title screen and other 2D screens in widescreen (user decision, 2026-12-06):**
  - The 512×448 title stays stretched to a 4:3 frame, like a real TV and the same as gameplay; this is the current behaviour, so keep it.
  - In widescreen it is pillarboxed (black bars at the sides), never stretched to fill. This applies to the title and other fixed 2D screens until a later item gives them widened art.
- [ ] **Widescreen (16:9 / 21:9).** **Hard rule (user, 2026-12-06):** this is true widescreen, never a stretch.
  - The camera frustum and the projection widen, so the game renders more of the scene beyond the original 4:3 edges.
  - Pixels keep their original shape and stay sharp.
  - Anything that can't be widened yet (the title and fixed 2D screens) is pillarboxed.
  - **"4:3 cutscenes" toggle (user request, 2026-12-06; on by default).** While a scripted cutscene plays, the game renders and shows the original 4:3 view with pillarboxes, even in widescreen. Cutscenes were framed for 4:3, so a wider frustum will probably show unbuilt geometry, missing actors or garbage.
    - Detect "in cutscene" from the game's event-script/camera state (mips-analyst: find the flag), and switch smoothly, without a pop, when gameplay resumes.
    - FMV movies are always 4:3 (pillarboxed) whatever the toggle says.
    - With the toggle off, test widened cutscenes. If they break, say so in the Settings text; don't hide the option. Patch the game's GTE projection (H register / screen offset) and field-of-view culling, and widen the 2D layers. Needs mips-analyst work on the camera setup in BATTLE.PRG.
- [ ] **Screen filters (user goal).** Selectable output filters, applied to the final image after scaling:
  - **Bilinear** (smooth scaling).
  - **Scanlines** (simple dark-line overlay, adjustable strength).
  - **Lottes-style CRT** (shadow mask, scanline beam shape, bloom, curvature; our own shader written from the published description of the technique).
  - **LCD** (subpixel grid, as on a handheld screen).
  - **In-game live preview (user request, 2026-12-06).** When Filter or Signal is chosen from the Settings menu after the game has booted (not First Boot, which has its own preview):
    - switch to the current in-world view, with the game kept paused and the HUD hidden;
    - show a small panel at the bottom of the screen with two rows, **Filter** and **Signal**;
    - Up/Down picks the row and Left/Right flips through that row's options, applied live, so the player can mix and match;
    - when Filter is CRT, a third row, **Curvature**, appears above the other two and adjusts live;
    - Confirm keeps the choices, Cancel restores the old ones, and both return to the Settings menu with the HUD back;
    - the panel uses the game's menu font and frames, as the other port menus do.
  - Settings UI with a live preview. Filters are post-process passes, so they work with the current presenter and later with the hardware renderer.
  - *Done when:* each filter can be switched at runtime, and a screenshot of the same frame in each mode shows the expected look.
  - **2026-12-06 (parallel agent, merged):** all four filters, plus "none", work in Vulkan and OpenGL from one shared GLSL file.
    - **Switching:** F3 cycles the filter and F4 sets scanline strength. They can also be set with `--filter`, `PS1_FILTER` or `[display]` in controls.toml.
    - **CRT curvature** (user request) is a separate setting, 0..1, with **flat by default**. F5 adjusts it, or `PS1_CRT_CURVATURE`.
    - **Video signal emulation** (user request) is a separate setting that stacks with any filter: rgb (the default, bit-identical to before), component, svideo, composite and rf. It uses an NTSC YIQ encode, band-limiting at the PS1 dot clock, and subcarrier crosstalk with dot crawl driven by the emulated VBlank. F6 cycles it, or `PS1_SIGNAL`.
    - **Captures:** `PS1_SHOT_FILTERS` / `PS1_SHOT_SIGNALS` render one frame through every combination (e.g. `runs/20261206-115654-sig-field`).
    - **Review:** three reviewer passes, with the fixes applied (shader compile errors fail the build; Vulkan 1.0 SPIR-V). The CRT warp credits Lottes (public domain), and the noise hash credits Wellons (public domain).
    - **On main:** 1350 tests, regress 5/5.
    - **Still open:** the settings-menu UI with live preview, and the user's questions in PROGRESS.
- [ ] **Frame generation: FSR (user goal).** Generate in-between frames on the host, for example to show Vagrant Story's 30 fps 3D at 60 fps or more.
  - Needs the hardware renderer, plus motion vectors and depth from it. FSR needs Vulkan or D3D12, which the Vulkan-first renderer provides; frame generation is not offered on the OpenGL fallback.
  - **FSR 3 frame generation** (AMD FidelityFX SDK, MIT) works on any modern GPU.
  - Mind the 2D layers: menus and the HUD should be composited after frame generation so text doesn't smear.
  - Compare with the 60 fps item below: real 60 fps game logic gives lower latency than generated frames, and the two can be combined.
  - *Done when:* frame generation can be switched on in settings and doubles the presented frame rate in the field, with the HUD and text unsmeared.
- [ ] **60 fps.** Vagrant Story renders 3D at 30 or lower and drops under load. Options: unlock the VSync(n) divisor and fix up timing-dependent logic, or interpolate frames on the host. Investigate which game timers assume 30 fps.
- [ ] **HUD/UI.** Crisper fonts and UI scaling. Real game art is built at runtime from the user's disc into `game_assets/` (see CLAUDE.md).
- [ ] **Widescreen UI layout (user goal, toggleable).** In 16:9 (and wider), anchor UI elements to the screen edges instead of keeping the original 4:3 layout centred.
  - **In the field and in battle:** HP/MP/RISK, the map and compass, Chain and Defense ability gauges, target info, and message boxes move to the corners and edges they belong to.
  - **Menus:** the status screen, equipment, inventory, workshop and the other menu screens are laid out across the full width, not boxed in the middle.
  - **How:** find the code that places each element (its screen X/Y, usually constants or a layout table) with mips-analyst, and move it with the guarded patch/hook tables, per element and per aspect ratio. Elements anchor left, centre or right. Where the game draws a menu as one fixed block, widen its frame and spread its contents.
  - **Toggle:** a setting switches between widescreen layout and the original 4:3 layout at runtime. The 4:3 layout must stay pixel-identical to the original.
  - Depends on the Widescreen item (the 3D view must be wide first). Shares the element map with the dual-screen item.
  - *Done when:* in 16:9 the HUD sits at the screen edges and the status and equipment menus use the full width, with no clipped or overlapping elements, and the toggle restores the original layout.
- [ ] **Android build.** Prerequisite for the dual-screen item below.
  - Cross-compile the runtime and the generated code with the NDK (arm64-v8a); SDL already runs on Android.
  - The disc image comes from a file the user picks with Android's storage picker; `game_assets/` is built on the device as on desktop.
  - Touch and gamepad input; Vulkan by default, as on desktop, with GLES 3 as the fallback.
  - *Done when:* the game boots to the title screen on an arm64 Android handheld, from the user's own disc image.
- [ ] **Dual-screen support (user goal).** On dual-screen Android handhelds such as the AYN Thor and the RG Pocket Duo, show UI such as the map on the bottom screen, so the top screen holds only the game.
  - **Candidates for the bottom screen:** the area map, HP/MP/RISK and status, the equipment and inventory menus, the Chain/Defense ability gauges and the battle target info.
  - **How:** draw the bottom screen as our own UI from game state read out of RAM (map data, character stats), not by cutting pieces out of the game's frame. Hide the same elements on the top screen by skipping their draw calls, which needs the hardware renderer and the HUD/UI item's map of which code draws what.
  - **Android side:** find the second display with `DisplayManager`, then open a second window on it (a `Presentation`, or an activity started with `ActivityOptions.setLaunchDisplayId`). Touch on the bottom screen can drive the menus. Detect hot-plug, and fall back to the normal single-screen layout when there is only one display.
  - The same layout works on desktop as an optional second window.
  - Which elements move by default is a design question for the user; see PROGRESS.md.
  - *Done when:* on a dual-screen device the map and status appear on the bottom screen and are gone from the top, the layout can be switched off in settings, and single-screen devices are unaffected.
- [x] **Faster loads.** Make CD reads instant (no seek/read timing), with an optional turbo during load screens.
  - **Done 2026-12-06: the load turbo.**
    - **Detection:** 8× while the game is loading: the CD queue or disk state, gated by the BATTLE screen-transition step.
    - **Music:** the sound driver's 240 Hz tick is held to real time (239–243/s measured).
    - **Timings:** New Game 2.7 s → 1.0 s, zone entry 1.8 s → 0.36 s, warps 0.69 s → about 0.4 s.
    - **Fades stay at normal speed (user decision):** 1 s is short enough.
    - **Setting:** `PS1_LOAD_TURBO=<speed|0>`.
  - **Decision (user, 2026-12-06): option (a), a load turbo.**
    - While the game is loading (CD reads pending or a loader busy), run the guest faster than real time so New Game, area transitions and so on finish well under 1 s. Today it is about 2.2 s, of which the game's own one-file-per-frame pacing is about 1.4 s.
    - **Music must stay at normal speed and in sync.** The SPU, sequencer tick and XA/CD audio keep running on real time, not guest frames, during the turbo, with no tempo jump, pitch change or skip when it starts or stops.
    - "More work is fine": decouple the sound driver's tick from VSync if needed. Visible screen effects (fades) should look the same.
    - **Detect "loading"** from the game's file-load state (mips-analyst: the libds/loader queue), not a timer. Never turbo during gameplay or input-driven screens.
    - *Done when:* New Game and two area transitions load in under 1 s; a recording shows the music continuous at the right tempo across loads; and regress passes.
- [ ] **Settings menu on the title screen (user request, 2026-12-05).** A port-settings menu reached from the game's own title menu (NEW GAME / CONTINUE / SOUND), with every port feature in it.
  - **Nested categories:** Audio, Video (presenter, scaling, filters, widescreen, frame generation, brightness/gamma, HDR), Gameplay (fast forward, faster loads, controls, swap confirm/cancel) and Modern/Classic features (clean or original geometry, widescreen UI layout, 60 fps, button prompts). Every later feature gets its entry here as it lands.
  - **Fully controller-navigable:** D-pad or stick moves, Cross/Circle (or the device's confirm/back) enter and leave, L1/R1 switch category. Keyboard and mouse work too. It uses the button icons from the controller item.
  - **How:**
    - add the entry by patching TITLE's menu (guarded `configs/patches.txt` / entry hooks) and draw our own menu over the paused title. Don't build the menu out of the game's code.
    - Its look can use the real menu frames and font built from the user's disc into `game_assets/` (see CLAUDE.md), with an original fallback.
  - **Storage:** settings live in a config file next to the save data. Changes apply live where possible, otherwise on restart, with a note saying so.
  - *Done when:* the title menu shows a Settings entry, every category opens and closes with only a controller, and a changed setting survives a restart.
- [ ] **First Boot menu (user request, 2026-12-06).** A one-time setup screen the first time the game is run.
  - **When:** it shows **before anything else**: before the PS1 logos, the Square logo and the intro movie (user requirement).
    - So it is drawn by the host engine before the guest program starts, or with the guest held at reset, not from inside the game's own code.
    - It doesn't show again once completed: a `first_boot_done` flag in the settings file. It can be reopened from the Settings menu, and with `--first-boot`.
    - **Skipped under `--debug` / `PS1_DEBUG=1` (user request, 2026-12-06),** so a debug boot goes straight into the game. The skip doesn't set `first_boot_done`, so a later normal launch still shows the menu.
    - Also skipped when the host runs headless or scripted: smoke.py, regress.py, lockstep and `PS1_INPUT_SCRIPT` runs. Those tools must never have to navigate it.
    - `--first-boot` forces it on even with `--debug`, for testing the menu itself.
  - **Look:** made in engine, out of the game's own assets or art that looks like them.
    - Use the real menu frames and font built at runtime from the user's disc into `game_assets/` (CLAUDE.md "Assets").
    - The fallback is original art matching the game's native UI resolution and style (assets/README.md "Matching the game's look").
    - The disc is needed for the real art anyway, so the menu can show after the disc is found and verified. A bad dump or wrong disc message (disc verification item) also belongs here.
  - **Contents:** each with a live preview where possible.
    - video mode (full screen/windowed) and size;
    - **scaling (user decision, 2026-12-06):** "Integer" (sharpest; one shared multiple, so gameplay, menus and the title are always the same size, never shrinking when a menu opens) or "Fill screen" (non-integer `fit`: the 4:3 picture as large as the screen allows, also the same size in every mode). Show both with a live preview. The same toggle is in Video settings; the runtime already has `--scaling integer|fit|stretch` and F7.
    - **screen filter (user decision, 2026-12-06):** there is no default filter. The First Boot menu asks which filter to start with, shows each with a live preview, and has no option preselected as "recommended". Runs that skip First Boot (debug, scripted) use "none". Also CRT curvature and signal type;
    - widescreen on/off, once widescreen exists;
    - brightness/gamma: a calibration screen ("adjust until the symbol is barely visible"), also added to Video settings;
    - controller check: a button prompt style preview;
    - **storage chest limits:** Classic or Modern (doubled). It is shown with an asterisk and a footnote: "* A savegame using a Modern chest can't be exported to other versions of the game." See the instant storage chest item;
    - **confirm/cancel layout:** modern (Cross confirms) or the game's original (Circle confirms). Modern is preselected. Show the two layouts side by side with the real icons. See the confirm/cancel item below;
    - audio volume.
  - **Controller-first:** every step works with a pad alone, as the Settings menu does. Keyboard and mouse also work.
  - **On-screen button prompts (user request, 2026-12-06):**
    - A prompt bar along the bottom of the screen shows what each button does on the current step ("✕ Select  ○ Back  L1/R1 Page"), drawn with the button icons for the active device (controller item: icon families, follow the last-used device).
    - It reflects the confirm/cancel choice the moment it changes.
  - **Shared code:** shares its widgets and storage with the Settings menu (item below). Build the shared menu toolkit once.
  - *Done when:* deleting the settings file and starting the game shows the menu before the first logo; choices made there are applied and survive a restart; and it is never shown again until reset.
- [x] **Instant storage chest (user request, 2026-12-06; on by default).** **Done 2026-12-06** (`psyq/vs_chest.cpp`, MENU7 0x80109778 entry hook):
  - Opening reads the chest from the current save in the card image, with no prompt and no card screen.
  - Closing with ✕ or △ (user decision: both commit) saves the whole game to the current file through the game's own `packageGameSaveData`, with no screens (user decision: OK).
  - Classic: `[game] storage_chest = "classic"` / `PS1_CHEST`.
  - Regress: instant-chest, instant-chest-triangle and classic-chest pass. The Classic/Modern limits below are still open. Opening a Container at a workshop or save point skips the memory-card load screen, and closing it skips the save screen; it just opens.
  - **Facts (rood-reverse):**
    - `vs_ContainerData` (0x3C00 bytes) holds weapons 32, shields 32, blades 64, grips 64, armour 64, gems 192 and misc items 256 kinds (stacks of up to 100). Checks are in MENUD `countContainerItems`.
    - The container lives in the memory-card save (`vs_Savedata.containerData`). The original reads it from the card when you open a chest and writes it back when you leave.
  - **Plan:**
    - Keep the container in RAM, loaded with the save.
    - Open the chest UI directly, with no card screens.
    - Persist it the way the original does (the card's copy is updated), but silently in the background with no menus.
    - Keep the original flow as an option ("Classic").
  - **Design question for the user** if the semantics differ: e.g. whether a chest change should persist without a full game save.
  - *Done when:* a chest opens and closes with no card screens, items moved in and out survive saving, reloading and a restart, and "Classic" restores the original screens.
  - **Chest limits: Classic or Modern (user request, 2026-12-06).** A toggle that doubles every chest limit:
    - **Modern limits:** weapons 64, shields 64, blades 128, grips 128, armour 128, gems 384 and misc items 512 kinds. Stack size stays at 100 unless the user says otherwise.
    - **Storage:** the card save has a fixed 0x3C00-byte container block (and only 0x220 bytes of padding), so the extra half can't live in the PS1 save. Keep it in a port-only sidecar file next to the memory card, tied to the card and save, so the PS1 save itself stays valid.
    - **Code:** the game's capacity checks and menus (MENUD `containerItemCapacities`, `countContainerItems`, the list views) need patching for the larger counts.
    - **Export caveat:** a save with a Modern chest can't be exported to other versions of the game (a real PS1, other emulators) without losing the extra items. Warn about this wherever the option is shown.
    - **Extended slots look different (user request, 2026-12-06).** In the chest lists, the slots beyond the Classic limit (the half stored in the sidecar) are drawn in a distinct tint, e.g. a different row/frame colour via a recoloured CLUT. A player who wants to export a save can then move items out of the tinted slots into normal ones: everything in untinted slots is in the PS1 save and exports cleanly. A short legend (e.g. "Tinted slots stay in this version only") on the chest screen. **Colour chosen (user, 2026-12-06): amber.**
      - Hue-shift only the row's gouraud colour bar to amber (about hue 0.09, keeping its lightness and saturation), e.g. the unselected pair 0x330500→0x6B4100 recoloured. Text, cursor and counts stay unchanged.
      - The mockup is at `runs/mockups/chest_extended_tint.png` (local, ignored).
      - Make the tint a single constant so the user can tweak it later.
    - **Switching back to Classic** with more items than fit: decide a safe behaviour (refuse, or keep the overflow in the sidecar untouched). Ask the user if unclear.
    - Asked in the First Boot menu (see there) and in Settings → Gameplay.
- [x] **Fast saves and loads (user request, 2026-12-06).** **Done 2026-12-06, measured: already fast.**
  - VS saves through the BIOS file calls, which our HLE completes immediately: "Game saved." appears about 0.75 s after YES, and a load takes about 0.5 s.
  - Card writes were already atomic (`.tmp`, then rename).
  - The 40 s regress saves were only scripted waits; they are now about 11 s.
  - Left open: there is no fsync before the rename; the raw SIO path IRQs once per VBlank (VS doesn't use it); checking the cards in another emulator. On real hardware a new save took about 20 s, because the card writes 3 blocks (92 sectors of 128 bytes) at the slow SIO rate with per-sector acknowledgements.
  - **Goal:** card reads and writes finish in a fraction of a second and stay safe.
  - **First measure:** time a save and a load from the fixture with the current runtime, and find out what sets the pace: the SIO byte or ACK timing, the BIOS card events, the game's own per-sector VSync waits, or fixed "Saving…" message timers.
  - **Then speed it up safely:**
    - shorten the emulated card's per-byte and per-sector latency (keeping the order of IRQs and events intact);
    - and/or complete whole sectors at once at the BIOS card-function level;
    - keep the game's state machine and checksums untouched.
    - Don't cut the message timers to zero: the player should still see "Saved" briefly.
  - **Safety:**
    - Write card files atomically (write a temp file, then rename), and only when a write completes.
    - Never leave a half-written file if the game is closed mid-save.
    - Run the save-overwrite and slot-2 regress checkpoints many times, and save then immediately load, to show no race.
  - *Done when:* a new save and a load each take under about 2 s of wall time, regress passes repeatedly, and the card files are valid in another emulator.
- [x] **One save list of 50 slots (user request, 2026-12-06; on by default).** **Done 2026-12-06** (`vs_savelist.cpp`, 10 entry hooks):
  - The game's own 5-row file screen pages across 10 card files (R1/L1, or wrapping past the first or last row).
  - There is no slot picker; the list opens on the newest save's card.
  - "S<card>" label, hidden with `save_list_labels`.
  - Classic: `save_list = "classic"`.
  - Regress 20/20, including slots 1, 7 and 50 with reloads.
  - **Follow-ups:**
    - The header still reads "MEMORY CARD slot 1"; it should name the current card.
    - CONTINUE on the title only checks card 1; it should check all 10.
    - Asked the user: should rows show 01–50 instead of NO.01–05 per card?
    - `tools/symbols/MENU7.txt` names 0x80102A60 `loadIntroSaveFile`, but it is `testMemcardEvents`; the real one is 0x801085B0. There is no "Memory Card Slot 1/2" picker: save and load go straight to one scrollable list of 50 slots.
  - **Layout:** each group of 5 slots is one memory-card file, 10 cards in all. Slot N lives on card ceil(N/5): slot 1 is on card 1, and slot 20 is on card 4.
  - **Card files:** cards are created and formatted silently the first time a slot on them is used. Each is a 128 KB `.mcr`, so all 10 come to about 1.3 MB.
  - **Facts (rood-reverse memcard.h):** a VS save is 92 × 256 bytes (3 blocks), and the game lists 5 files per card.
  - **Mapping to the game:** the game only knows ports 1 and 2. The port mounts the card that holds the chosen slot into port 1 for the read or write; the list itself reads the headers of all 10 card files.
  - **Card label:** each save's location thumbnail shows "S#" in its upper-left corner, giving the memory card that file is on. Settings has a toggle to hide it.
  - **Classic** restores the slot picker with two cards.
  - **Export:** each card file stays a standard PS1 card, usable by emulators or a real PS1.
  - *Done when:*
    - saving to slots 1, 7 and 50 writes card files 1, 2 and 10, and loads from them work;
    - the list scrolls across all 50 slots and shows the S# labels;
    - the toggle hides the labels;
    - Classic works.
- [x] **Swap confirm/cancel (user request, 2026-12-06).** **Done 2026-12-06** (`vs_confirm.cpp` and `input/confirm_swap`):
  - In modern mode, ✕ and ○ swap only during menu time: non-BATTLE frames, a menu id ≠ 0x3F, or control mode 3/5. Field and battle buttons are unchanged, and a held button keeps its routing until it is released.
  - Prompt icons follow the swap.
  - The setting is `[menus] confirm` / `PS1_CONFIRM`. Smoke runs default to original, and `every-submenu-modern` covers the modern layout.
  - Regress 14/14.
  - Watch in play-testing: yes/no prompts at doors, save points and chests (examine mode 9 isn't counted as a menu).
  - **Quick Manual icons (user decision, 2026-12-06): always show the button that really does the described action under the current config.** **Done 2026-12-06:**
    - The MENUE drawSprite hook (`vs_manual_sprite`) swaps only the tagged menu lines (`kManualIcons`: HELP01 Menu Mode and L2 shortcut, HELP13 Area Map).
    - Regress: quick-manual-icons-modern/original.
    - The "blank pages / □ doesn't turn" note was wrong: hold □ and press ↓ to turn pages.
    - A line about a field or battle action (e.g. "○ attacks") keeps the native icon, because those buttons aren't swapped.
    - A line about confirming or cancelling in menus shows the swapped icon.
    - With "original", every icon is native.
    - This needs a per-text decision. Tag the Quick Manual strings that describe menu confirm/cancel (or the reverse), and don't apply the menu-time icon swap to the rest. A setting in Settings → Controls that flips the confirm and cancel buttons. It is also asked in the First Boot menu.
  - **Default: modern.** Cross (bottom face button) confirms and Circle (right face button) cancels. That is flipped from the game's native layout, where Circle confirms.
  - **Original:** the game's own layout, for purists.
  - **Scope:**
    - Applies to the game's menus and to our own (Settings, First Boot).
    - It must not break combat and field controls that use those buttons for other things. Find where the game reads confirm/cancel (mips-analyst) and swap only there. If that isn't separable, swap the physical buttons and record the effect on field controls.
    - **Possible user question:** what happens to field/battle actions on those buttons? Ask under "Questions for the user" if a choice is needed.
  - **Prompts follow it:** the game's own on-screen prompts (icon swap item) draw the swapped icons, so the screen never says "○ OK" when ✕ is OK. The same goes for the First Boot prompt bar. This sits alongside the existing per-position mapping and the Nintendo swap in controls.toml.
  - *Done when:* with the default, ✕ confirms and ○ backs out of every game menu and our menus, the prompts show the matching icons, and "Original" restores the stock behaviour.
- [x] **Scaling clean-up (user decisions, 2026-12-06).** **Done 2026-12-06:**
  - `Scaling::Stretch` is removed, so F7 cycles integer/fit, and "stretch"/"fill" map to fit with a log note.
  - `chooseWindowSize()` grows the default window by the desktop scale (SDL hdpi/96), snapped to a 320×240 multiple, and re-picks it on a display change.
  - 1515 tests pass; regress 13/13.
  - Untested: a real scaled desktop and the monitor move.
  - **Remove `stretch`.** Never scale one axis without the other: any non-integer scaling (`fit`, "Fill screen") scales width and height together and keeps the 4:3 shape (pillarbox or letterbox as needed). Drop `stretch` from `--scaling`, F7's cycle, controls.toml and docs, and treat an old config value as `fit`.
  - **Windowed size on scaled desktops (125/150%…).** Keep per-monitor DPI awareness, so pixels stay sharp and Windows doesn't blur-resize the window. Choose the default window's integer multiple from the monitor's scale factor, so the window looks the expected size beside other apps. Re-pick it when the window moves to a monitor with a different scale. Fullscreen is unaffected: it always uses the monitor's real resolution.
  - *Done when:* F7 cycles only Integer/Fill screen; `--scaling stretch` maps to `fit` with a note; and on a 150% desktop the default window is about 1.5× larger in real pixels than at 100%, still an exact integer multiple.
- [x] **Brightness and gamma (user request, 2026-12-06).** **Done 2026-12-06 (runtime part):**
  - `adjustColor()` in the shared filter GLSL, after the filters, in both Vulkan and OpenGL; it is an identity at neutral.
  - Settings: `[display] brightness/gamma`, `PS1_BRIGHTNESS/PS1_GAMMA`, and F8/F10 (Shift lowers, Ctrl resets), with an OSD banner.
  - Regress 14/14.
  - The First Boot and Video settings entries belong to those items. A brightness/gamma adjustment applied in the presenter, after the filters and before output, in both Vulkan and OpenGL. It appears in the First Boot menu and in Video settings. The default is neutral, bit-identical to today.
- [ ] **HDR output (user request, 2026-12-06; for a future agent).** Render and present in HDR on HDR displays, with a toggle in Video settings (off by default).
  - **Vulkan:** an HDR10 swapchain (`VK_COLOR_SPACE_HDR10_ST2084_EXT` with A2B10G10R10, or scRGB FP16 where supported).
  - **Inverse tone mapping:** map the SDR game image to HDR with a paper-white setting (nits) and a peak-brightness setting. The CRT filter's glow and mask can use the extra range.
  - **Fallback:** to SDR when the display or driver lacks HDR; OpenGL stays SDR.
  - **Settings:** paper white, peak brightness, and the brightness/gamma above, under Video.
  - *Done when:* on an HDR display the toggle switches HDR output on and off live, highlights use the extra range without clipping the UI, and SDR output is unchanged when it's off.
- [ ] Quality of life: rebindable controls, analog stick, borderless fullscreen, quick save/load states (`save_state.cpp` exists). The settings UI is the Settings menu item above.
- [ ] **Display modes for every device; borderless full screen and integer scaling by default (user request, 2026-12-06).** On handhelds, players can't easily resize a window and use only a controller, so the view must fit the screen by itself.
  - **Default:** borderless full screen on the current display, with the picture integer-scaled to the largest multiple that fits, centred on black.
    - On a 1080p screen the 320×224 gameplay image is 4× (1280×896); on 1440p it is 6× (1920×1344).
    - Re-fit when the game changes display mode (320×224, 512×448 interlaced, 320×240 at boot) and when the display changes.
  - **Windowed:** stays an option, sized `PS1_WINDOW_SCALE` × 800×600 (default 2, today's desktop default).
  - **Controller-only:**
    - switch mode and scaling from the Settings menu;
    - no step may need a mouse or keyboard (no OS dialogs);
    - a safe default that always fits, whatever the panel's orientation or DPI.
  - **Scaling (user decision, 2026-12-06):**
    - **Default: pure integer scaling** with square pixels, the largest multiple that fits. VS's 320×224 shows at 10:7, slightly wider than a TV's 4:3.
    - **Video menu option: non-integer scaling.** Fill the screen, or the aspect-correct 4:3 view with the sharp-bilinear filter.
  - Belongs with the presenters (Vulkan first, OpenGL fallback). Do it after the screen-filters work merges, since both change the final blit.
  - *Done when:* on a 1080p and a 1440p display the game starts borderless at the expected multiple, with no resizing needed, and switching modes from a controller works.
  - **2026-12-06 (parallel agent, merged):**
    - **Default:** borderless desktop full screen, integer-scaled.
      - The multiple comes from a fixed 320×240 envelope, so the picture never jumps when the game switches between 224/240/448i/480i lines.
      - Hi-res modes fill the same frame, with sharp-bilinear horizontally.
      - Examples: 1080p 4×, 1440p 6×, 4K 9×, 5120×1440 6×.
    - **Scaling modes:** `fit` and `stretch` (F7 cycles).
    - **Toggling:** F11 or Alt+Enter toggles windowed (`PS1_WINDOW_SCALE` × 800×600).
    - **Settings:** `[display] mode/scaling`, `PS1_DISPLAY_MODE` / `PS1_SCALING`, and `--fullscreen` / `--windowed` / `--scaling`.
    - **Other behaviour:**
      - the window is created hidden, so there is no flash at start;
      - per-monitor DPI awareness;
      - interlace comes from GPUSTAT;
      - reserved keys in controls.toml are warned about.
    - **Tests stay windowed:** smoke forces windowed. `PS1_SHOT_WINDOW` captures the window.
    - **Checks:** reviewer fixes applied; 1376 tests and regress 5/5 on main.
    - **Still open:**
      - the controller-reachable Video-menu switch (Settings menu);
      - testing on a real 1080p panel and a handheld.

## Known issues / parking lot
- ~~**Freeze after loading a save / stairs scene**~~ **Resolved 2026-12-06: not a runtime bug.**
  - **Cause:** the scenes after the dragon (the "Lea Monde" title card, N_LEA.GIM at LBA 135431) only advance on a button press. The checkpoint's scripted presses ended at a fixed VBlank, so long fights left the run sitting there.
  - **Gap test:** with input withheld for 4000 VBlanks after N_LEA, the next read (MUSIC115) came on the first press, and play continued to the Wine Cellar.
  - **Other failures:** the 4000-line CD trace cap hid the target=2846 line after long fights.
  - **Fix:** past-the-dragon presses for its whole window, and `PS1_CD_TRACE=<n>` sets the cap.
  - **Result:** 6/6 from boot and 20/20 from the save reached the Wine Cellar.
- **Conditional branches into other functions** (review, 2026-12-05): `tools/gen_overlays.py` makes cross-function `j`/`b` targets into entry points. Its back-crossing check rejects any entry point that would split a loop. BATTLE still has 45 *conditional* branches into the middle of another function (e.g. 0x800B63D0 → 0x800B6424, 0x80082C08 → 0x80082C38). Each is a dispatch miss if taken, and some may point to bad symbol starts. Handle them the same way, with the same check, when the census shows one.
- **`[[local_jumps]]` is overlay-only.** BOOT has the same rotation unpacker: `RotMatrixYXZ_gte` (0x80040F8C) and `func_80041200` share blocks at 0x80041104. The analyzer also split it at its resume points (`func_80040FC8`, `func_80040FE8`). Support the boot path when a census shows a miss there. Also, the overlay content hash doesn't cover blocks below a local_jumps entry.
- CD controller gaps found in review (2026-12-05), not hit by Vagrant Story's boot so far:
  - Reads of the data port (1F801802) return 0 and don't consume the FIFO, so a game that copies sectors by polling status bit 6 would spin forever.
  - In native-IRQ mode nothing retries a CD DMA started while no sector was ready (`checkAndRunTransfers` only runs from `triggerCdromEvent`), so the game would wait on CHCR forever.
  - `cmdSetMode` reads the XA filter from bit 4; it is bit 3 (bit 4 is "ignore bit", bit 6 is XA-ADPCM). There's no XA routing yet: XA sectors still raise INT1. Fix both with the XA ADPCM item.
  - The sector-hold timeout counts drive ticks, which follow wall-clock VBlanks, so a very slow game thread could still see an overrun.
- Root counter 2 is programmed for 240 Hz ticks (sysclk/8, target 17640), probably the sound sequencer. The runtime delivers root-counter events only at VBlank rate. Model timer IRQs properly when audio timing matters.
- SysEnqIntRP/SysDeqIntRP sit at the wrong C-table slots (C(01h)/C(02h) instead of C(02h)/C(03h)) and are stubs. Vagrant Story doesn't use them; a game that does will need real chains run before the HookEntryInt handler.
- `[[idle_loops]]` addresses aren't tied to a module, so an overlay sharing the address range would get the idle yield too. Only matters once an idle loop is listed inside an overlay slot.
- Use `tools/symbols/` names in the recompiler output and runtime logs (e.g. "unmapped call to 0x... (in vs_main_foo)"). Do it when a log needs it.
- `tools/import_symbols.py` skips names where its function-start count doesn't match the source (BOOT `main.c`: 160 of 162 skipped; also libcd/BIOS, libcd/SYS, libds/DSSYS_2). Better boundary detection there would name most of the rest.
- Not needed yet. Lockstep mode on Windows: `step_control` uses POSIX FIFOs. Port it to Windows named pipes or a localhost TCP socket, and add a Python client in `tools/step.py`.
  *Done when:* a script can step N frames, press buttons, and take a shot, all deterministically.
- Not needed yet. Unit tests build and pass on Windows (`-DPS1RECOMP_BUILD_TESTS=ON`, ctest).
  *Done when:* ctest is green, or the failures are listed here as known issues.
- `ps1recomp` emits one giant `recompiled_out.cpp`. Builds take ~20 s for the boot EXE alone. Once BATTLE (577 KB) is added, split the emission per module or per N functions to keep builds parallel.
- Running from Git Bash: put `/c/msys64/mingw64/bin` first on PATH (`tools/smoke.py` does this already).
