# Reference map: vagrantstory_recomp and psxrecomp

Read-only references, cloned under `external/` (ignored by git):

- `external/vagrantstory_recomp`: a static-recompilation port of Vagrant Story (SLUS-01040). **No licence.**
- `external/psxrecomp`: the PS1 recompiler/runtime framework it builds on. **PolyForm Noncommercial.**

**Licence rule.** Neither licence lets us copy into this public repo. This file records facts only: addresses, behaviours, file and function names, line references and algorithms in our own words. Do not paste or closely paraphrase their code. Re-derive anything we adopt from the hardware behaviour or from our own disassembly. Line numbers are approximate and drift between versions.

Paths below are relative to each repo root. `VS:` means the port repo, `FW:` means psxrecomp.

---

## 1. How the two repos fit together

- FW is generic. It has no Vagrant Story text anywhere. All VS knowledge is in VS (`game.toml`, `src/*.c`, `patches/`, `aot/`, `mods/`).
- VS pins FW as a subtree plus a catalog of 50 patches (`VS:patches/psxrecomp/0001..0050`, plus `patches/recomp-ui/0001`).
- VS hooks the game through FW's mod plugin API (`FW:runtime/include/mod_plugins.h`). Plugins are statically linked and registered with a constructor macro.
- Design stance of FW: a "faithful core". The real BIOS (SCPH1001, or bundled OpenBIOS) is recompiled and runs as low-level emulation. HLE is a small, qualified replacement layer. Per-game hacks belong in the enhancement phase.
- Difference from us: we HLE BIOS and PsyQ. FW runs PsyQ as ordinary compiled game code and lets the real BIOS run.

---

## 2. Recompiler (FW:recompiler/src)

### 2.1 Execution tiers (FW:docs/EXECUTION_MODEL.md, ARCHITECTURE.md)

| Tier | What | Notes |
|---|---|---|
| 1 | Static AOT of BIOS and game EXE to C | Continuation-passing style (CPS). `--cps` must match the runtime. |
| 2 | Native overlays | At CD-DMA time the runtime captures the overlay bytes and the PCs that executed (`overlay_captures.json`). They are compiled with the same recompiler into DLL shards keyed by content hash, cached under `<game>/<gcc or tcc>/<os-arch>/cg<N>_<hash>/<phys>_<crc>.dll`. Compilers: gcc, else bundled TinyCC. |
| 3 | Dirty-RAM interpreter (`runtime/src/dirty_ram_interp.c`) | Safety net for runtime-installed or self-modifying code, and for any overlay shard that is not valid. |

- A shard is dispatched only while its source RAM still matches (content CRC check on dispatch). It is revoked if the RAM is overwritten. Several variants per address are chained; the matching one wins (`overlay_loader.c` ~1062-1161).
- `docs/OVERLAY_CACHE_V2.md` records known weaknesses: region-CRC build keys cause redundant builds, per-dispatch CRC cost, main-thread work. It also records a bug class we should avoid: the same bytes registered twice because an interior entry gets its own alias body as well as its host body. The fix was to roll interior and alias entries into one host body with an entry switch.

### 2.2 Function discovery (docs/FUNCTION_DISCOVERY.md; function_analysis.cpp, function_discovery.cpp, analysis_db.cpp)

- Modes: `discovery = "whole-image"` or `"reachable"`, plus explicit `seeds`. VS ships 503 JAL-target seeds from Ghidra (`VS:seeds/ghidra_funcs.txt`).
- Prologue and delay-slot rules: function_analysis.cpp ~239, 270, 475-484, 825-893.
- Kernel dispatch thunks (A0/B0/C0) are recognised by pattern and named via `bios_call_names.cpp`.
- A bounded "returning leaf" check rejects traps and requires every path to hit a `jr ra` whose delay slot is not itself a branch (function_analysis.cpp ~985-1010).

### 2.3 Jump tables and computed jumps

Three strict resolvers are tried in order. All refuse to guess when evidence is thin.

| Resolver | function_analysis.cpp | Idea |
|---|---|---|
| `resolve_exact_bounded_jump_table` | ~1017 | Needs a bounds compare (SLTIU), shift, LUI/ADDU base and LW feeding the `jr`. Checks the producer range and that no outside branch jumps into the middle of the sequence. |
| `resolve_computed_stride_jump` | ~1391 | Table-less: the target is base plus index times a stride. Requires at least 2 groups of identical-shape instructions. Looks back a bounded window through straight-line code only. |
| `resolve_self_limited_jump_table` | ~1547 | Table whose own contents bound it. |

- Callers: ~1835-1857 and ~2424-2427.
- The analyzer tool `psxrecomp-analyze` labels results proven, guarded or scanned.
- The emitter has its own fallback for the BIOS: it scans back up to 40 instructions from a `jr` for the SLTIU/LW/LUI pattern, caps the count below 512 and reads the table from the image (`full_function_emitter.cpp` ~1563-1640). It registers every target as a cross-function continuation before deciding which ones become local labels, because tables can legally branch into another function. Unknown values fall back to a CPS tail dispatch (set pc, return).
- Dedup by runtime address to avoid duplicate switch cases.

### 2.4 Cross-function targets, shared epilogues, hand-set $ra

- `register_cross_function_target` (full_function_emitter.cpp ~247-310, 1184-1540) turns any jump or branch target outside the current function into a re-enterable continuation.
- Longjmp-return pattern: `$ra` loaded from a non-stack save buffer then `jr ra`. code_generator.cpp ~3269-3317.
- Every basic-block leader is re-enterable and carries an interrupt check (`PSX_BLOCK_EDGE`; `emit_interrupt_check` at code_generator.cpp ~424).
- Fall-through at the end of a function is emitted as a tail dispatch to the next address (full_function_emitter.cpp ~1640-1690).
- Compare ours: we already have "resume at hand-set external $ra" (commit 79409b6). FW's route is generic continuation registration instead.

### 2.5 Delay slots and load delays (code_generator.cpp)

- Branch targets, jr/jalr targets and branch conditions are latched before the delay slot runs, because the slot may overwrite the source register (~3052-3100). Link register writes happen before the slot.
- MIPS-I load delay is modelled as value semantics: LB/LH/LW/LBU/LHU and MFC2/CFC2 write one instruction late (`delayed_gpr_dest`, ~35). LWL/LWR use forwarding. Pairs inside a block use a temp; a load in a delay slot is deferred past the successor's first instruction (~2704, 2947-3006, 3142-3160).
- Branch-likely opcodes 0x14-0x17 are reserved on the R3000A. They are compiled into an inline reserved-instruction exception (Cause code 10) and the block ends there (~3016, 5100).
- A delay slot that is a separate block leader is cloned (~2565, 5078).
- Optional per-instruction timing mode (`cycle_per_insn`) models load interlocks.

### 2.6 Self-modifying code and live immediates

- Dirty-RAM interpreter handles code the game writes at runtime.
- **Live immediate sites** (VS patch 0039; `live_immediate_sites` in game.toml): the recompiler reads an SLTI/SLTIU immediate from the live instruction word in RAM and removes the word from code-validity ranges. Before this, those functions fell back to the interpreter at about 20 fps. This is the relevant lesson for VS's map renderer (see section 5).
- `[[recompiler.patch]]`: declarative guarded patches (id, address, expected word, replacement). Applied before discovery so patched branches do not leave a stale graph. Main EXE fails on mismatch; overlays pass through on mismatch (docs/internal/upstream/guarded_mips_patches.md).
- `mod_immediate` selector groups let a mod change an immediate per site (config_schema.md ~546).

### 2.7 Overlays: which are compiled, bases, dispatch

- FW compiles overlays lazily from runtime captures. VS adds an ahead-of-time seed list so the first run does not need to play the game: `VS:aot/vs_overlay_seeds.json` (592 records, schema "vs overlay seeds v1", each with file, offset, load address, size, sha256, executed/dispatch PCs, segments).
- Generated by `VS:tools/vs_make_overlay_seeds.py`. Bases it uses:

| Code file | Load base |
|---|---|
| SLUS_010.40 | 0x80010000 minus 0x800 header |
| BATTLE/BATTLE.PRG, TITLE/TITLE.PRG | 0x80068800 |
| BATTLE/INITBTL.PRG, MENU/MAINMENU.PRG, GIM/SCREFF2.PRG | 0x800F9800 |
| MENU/MENU3,4,5,7,8,9,B,C,D,E.PRG | 0x80102800 |

- Records are 4 KiB pages. Pages the game rewrites at runtime differ from disc and are left to runtime capture.
- Background precompile: `VS:tools/vs_overlay_precompile.py` plus `VS:src/vs_overlay_precompile.c`. Low priority, 15 s delay, Windows job object. README warns first launch can take an hour or more, then it is cached (`[runtime] overlay_cache = true`).
- Residence checks (which overlay is loaded) are done by comparing words at fixed addresses, see section 5.

### 2.8 Interrupts and yield points

- Interrupt check at every block edge and at function-return transitions.
- Delivery has a post-exception cooldown counted in guest cycles (128 for a claimed non-SIO IRQ, 8192 for unclaimed; SIO exempt), so both compiled and interpreted backends decide identically (interrupts.c comment block ~540-560). Counting calls instead of cycles made the two backends fork.
- Nested exceptions are tracked with a depth counter and a setjmp target; a longjmp must run on the fiber that set it (interrupts.c ~590-620).
- A same-thread RFE fix keeps the handler's real `$k0` rather than restoring the snapshot (docs/internal/upstream/same-thread-rfe-k0.md).

---

## 3. Runtime

### 3.1 VBlank, root counters, timing

- Guest clock is cycle counted. Devices are scheduled on deadlines against it.
- VBlank period: 564480 cycles NTSC, 677376 PAL, chosen live from GP1(08h) bit 3 (`runtime/include/psx_video_timing.h`). HBlank: 2146 / 2157.
- `fire_vblank_edge` (interrupts.c ~500) in order: consume the edge (subtract one period, carry overshoot), record ring events, raise IRQ_VBLANK, toggle the field bit (`gpu_vblank_tick`), run guest-cycle-scale gate, tick timers and CD (non-block-cycle builds), pump SPU audio. The loop in `interrupts_service_scheduled_events` can defer a VBlank while SIO is mid-transfer.
- Root counters (`timers.c`) are real hardware models; the BIOS code handles the events. This is how the VS sound driver ticks: it uses the BIOS root-counter event path (OpenEvent/EnableEvent on a counter), which works because the real BIOS and timer IRQs are modelled precisely (`timers_cycles_to_irq`, `cycles_to_next_event`). We solved the same thing in commit d6c2b9a with root-counter events.
- SPU sample event: one every 768 CPU cycles (interrupts.c ~440-500), serviced only when the SPU IRQ-compare is enabled.
- `[timing] guest_cycle_scale` (1..64, gated by RAM predicates at VBlank) charges instructions 1/N cost. Not used by VS.

### 3.2 Frame pacing

- `runtime/src/frame_pacing.c/.h` (single counter read, clamped sleep). `sdl_vblank_present` (main.cpp ~12417): sync cadence to video standard, present, render-thread VBlank, selfcheck flush, dynamic resolution tick, then wall pace via `frame_pacer_wait`. Present cadence region main.cpp ~3950-4260.
- Fast forward: `fast_forward.h`, hotkey default is Select+L1 held (main.cpp ~1478), toggle option, target multiplier `PSX_FAST_FORWARD_SPEED`.
- Idle skip (`[runtime] idle_skip`, `idle_skip_store_counters`, site allowlist): PsyQ's `v_wait` spin (the VSync(0) loop) is skipped to the next device event. R4 `v_wait` 0x8008B4A8 was the audited reference. VS registers its own wait loop at 0x8001F864 (function 0x8001F83C) in `VS:src/vs_perf.c`.

### 3.3 BIOS and PsyQ handling

- LLE baseline. Optional HLE (`runtime/src/bios_hle.c`, plan in `bios_hle_plan.c`): B0 events DeliverEvent 07, OpenEvent 08, CloseEvent 09, TestEvent 0B, EnableEvent 0C, DisableEvent 0D plus boot shell skip. EvCB table: base at kernel [0x120], size [0x124], stride 0x1C; status 0x1000 disabled / 0x2000 enabled / 0x4000 ready; mode 0x1000 callback / 0x2000 mark. Everything else falls to LLE. Knobs: `[runtime] bios_hle`, `bios_hle_keep_intro`, `fast_boot`; env `PSX_BIOS_HLE=0`.
- PsyQ is never HLE'd. Game libraries run as compiled code.
- Memory-card events have a special guard in some titles (PSX_TOMB_CARD_EVCB_PROTECT); VS does not use it.

---

## 4. Vagrant Story hooks, patches and addresses (the main table)

All addresses are RAM, from VS unless noted. "Hook" means a `mod_instruction_sites` instruction plugin or a function-entry filter.

### 4.1 Game identity

| Item | Value |
|---|---|
| Serial / EXE | SLUS-01040, `SLUS_010.40`, load 0x80010000, entry 0x8001F544, text 0x52000, stack 0x801FFFF0 |
| Reference disc | Redump md5 8531bc73ea7cd33a4c8e97bdf139ba9c |
| Controller default | digital |
| Video | GL renderer, render thread, frame generation "redraw", PGXP on (tolerance -1.0, no position fallback, no projection preserve) |

### 4.2 Logo skip (the `--skipintro` reference)

| Address | What | What they do | Why |
|---|---|---|---|
| 0x8006F6EC | TITLE.PRG `_displayPublisherAndDeveloper`, end-of-iteration compare `slti v0,s2,364` (word 0x2A42016C) | Instruction hook. s2 (reg 18) is the frame counter 0..363. While s2 is in [32, 331) and a skip button is down, set s2 to 331 | 331 is where the fade-out begins, so the logo still fades out cleanly instead of cutting. First 32 frames are the fade-in and are left alone. The first logo never reads the pad; the second ends on any button by itself |
| 0x80068900 == 0x8006CB3C and 0x80069800 == 0x3C048006 | TITLE.PRG resident signature | Used to know when it is safe to run | Overlay may not be loaded yet |

- Buttons: keyboard Enter / keypad Enter, Circle (0x2000) or Start (0x0008) in the keyboard pad word, gamepad East or Start. `VS_SKIPLOGOS_FORCE=1` forces "pressed" for tests. Source: `VS:src/vs_skip_logos.c` (95 lines).
- Also registers a VBlank plugin that pauses the freeze watchdog until 1200 VBlanks have elapsed and the title overlay is resident, so a long load before the logos is not flagged as a hang.
- Takeaway for us: it is a two-register write at one compare, not a state-machine rewrite. Same technique works for any counted-frame loop.

### 4.3 Title menu and Exit Game

| Address | What | Detail |
|---|---|---|
| 0x8006FC3C | `_setMenuItemFadeIn`, `sll a0,a0,3` (0x000420C0) | Hook |
| 0x8007156C, 0x8007163C (wrap `andi s2,v0,3`), 0x80071640, 0x80071684, 0x800716C4 | Title wheel selection and wrap | Hooks so the wheel has a fifth entry |
| 0x80070EBC, 0x80071144 | Sound settings open and close | Hooks |
| 0x800EFDF8 | Item states, 10 x 8 bytes | The unused "Easy" slot 8 is reused for "Exit Game" |
| 0x8006FF20, 0x8006FF30, 0x80071658, 0x80071698 | Caller return addresses | Used to tell callers of shared helpers apart |
| VRAM (800,480) 32x32 | "Easy" label | Repainted at runtime, checksum guarded |
| VRAM (0,448) 36x64, (480,0) 32x64 | New Game glow, slot-8 glow | Same |

Source `VS:src/vs_exit_menu.c` (663 lines). Exit is requested through an SDL quit event.

### 4.4 In-game menu (12-row version)

Function 0x800C930C (signature words 0x27BDFFC0 and 0xAFB00018) is replaced by a function-entry filter. Tail call into `vs_main_resetGame` 0x80042364 is made by setting `$ra`.

| Address | Meaning |
|---|---|
| 0x80060021 / 0x80060022 | Settings cursorMemory / menuFlags |
| 0x8005E1D0 / 0x8005DFDC / 0x8005E238 | Buttons pressed / repeat / state |
| 0x8008D400 | getCurrentSceneId |
| 0x800C02E8 / 0x800C02F0 / 0x800C02F8 | Sfx leave / select / change |
| 0x800C6BF0 setTextBox, 0x800C8E04 initInformationTextBox, 0x800C8E5C setMenuItem, 0x800C9078 renderMenuItem | Menu text API |
| 0x800CCC1C rMemzero, 0x800CCD40 drawCursor | Helpers |
| 0x800EB9C0 (0x40 each) menuItems, 0x800EB9DC menuStrings, 0x800EBA78 "can't use" message, 0x800EBBC8 rowAnimationSteps | Tables |
| 0x800F4CC0 cursor anim, 0x800F4E70 submenuStates, 0x800F4EA0 menu locks, 0x800F514C info box state, 0x800F5190 stringContext | State |

- Text encoding: digits 0-9 map to 0..9, A-Z start at 0x0A, a-z at 0x24, '.' 0xA0, ',' 0x9F, '!' 0x90, '?' 0xA5, Circle glyph '@' 0xB0, newline 0xE8, space 0x8F. Help strings start with a "|!" prefix.

### 4.5 Overlay residence and game state (`VS:src/vs_game_state.c`)

| Address / signature | Meaning |
|---|---|
| 0x8009723C == 0x3C071F80 and 0x800C8C50 == 0x27BDFFD8 | BATTLE.PRG resident |
| 0x80068900 == 0x8006CB3C and 0x80069800 == 0x3C048006 | TITLE.PRG resident |
| 0x800FFB68 == 0x10800006 and 0x800FFB8C == 0xA04422DC | MAINMENU.PRG resident |
| 0x800F51C0 | `vs_battle_menuState.currentMenu`: 0x3F closed, 0x1F closing, 0x40 OR item is a full-screen submenu |
| 0x800F19FC | Ashley actor pointer; weaponDrawn is bit 0 of byte at actor+0x20 |
| 0x801022D8 | mainMenu backgroundFadeStep (0..16) |
| 0x800F186C | First-person flag (`vs_stick_camera.c`) |

Wide-scene predicate is debounced: 2 frames to go to 4:3, 10 frames to return to wide.

### 4.6 60 fps engine (`VS:src/vs_frame_rate_mod.c`, docs/ENGINE_FRAME_RATE.md)

| Address | Meaning |
|---|---|
| 0x8007A5F4 | Draw start (jal word 0x0C023B12 to map draw func 0x8008EC48) |
| 0x8007A634 / 0x8007A63C | Queue call / queue done |
| 0x8007A670 / 0x8007A6D4 | Sound loop / sound done |
| 0x8007A794 | Swap call (jal word 0x0C01D8A7 to func 0x8007629C) |
| 0x80028CB4 PutDrawEnv, 0x80028C44 DrawOTag, 0x80028650 DrawSync | PsyQ in main EXE |
| 0x80055C80 | OT table (OT submit index 2081) |
| 0x8005E0D0 | DRAWENV[2], 0x5C each |
| 0x8005E188 | DISPENV[2], 0x14 each |
| 0x8005E210 frameBuf, 0x8005E24C tickspeed, 0x8005E218 camera rotation | Frame state |
| 0x1F800014 / 0x1F800034 / 0x1F800044 / 0x1F800054 | Scratchpad: view matrix / position / look-at / angles (12-bit, 4096 per turn) |
| 0x800B3A68 | Actor bones function (function-entry filter); 0x800F3C58 draw copy of bones |
| 0x800EB9BC | GIM card pointer: no extra render passes while a full-screen card is up (e.g. opening credits) |
| 0x800F18F0 camera mode, 0x800F19D0 camera spherical, 0x800F1928 actors list | Camera and actors |
| 0x800B28A8 | Third function-entry filter (listed in `mod_function_entry_funcs`) |
| 0x8001F864 / 0x8001F83C | Wait loop and PsyQ v_wait (idle skip) |

Mechanism: stop the machine at draw start, replay the draw as extra render passes with a blended camera and interpolated bones in a sandbox (guest time frozen, RAM/GPU/VRAM restored), using a helper pass-worker process. Event scenes are skipped. Actor layout: bone count at +0, 42 matrix bones starting +0x6C.

### 4.7 Widescreen

- game.toml `[widescreen]`: `hud_sprt_squash`, `auto_ui_squash`, `auto_ui_anchor = "edges"`.
- `[widescreen.cull]` map-renderer compares in BATTLE.PRG: slti sites 0x800980BC, C4, CC, D4, 0x80098304, 0C, 14; lower sites 0x80098094, 9C, A4, AC, 0x800982E4, EC, F4. Quad funnel 0x80098014, triangle funnel 0x8009820C.
- `live_immediate_sites` 0x80097590, 0x800978F8, 0x800980FC, 0x80098114: SLTI clip compares the game rewrites as the camera tilts. One compiled body reads the immediate from the live word.
- `VS:src/vs_widescreen_mod.c`: aux blur layer at VRAM (704,256), 224 high; ghost buffers at (0,0) and (320,0); black edge rectangles; row wipe; edge-mirror pictures from 64x15 sprite cells; present guard 16 px.

### 4.8 Button icons (`VS:src/vs_glyphs.c`)

Repainted in VRAM, checksum verified, every 4th VBlank: round icons (768,128) 16x16; caps (768,145) 16x12; text-font glyphs (850,98) 12x9; CLUT (944,223). Uses `gpu_host_vram_read/write`. `vs_prompts.c` swaps these when not in a movie: movie filter is "display is 24-bit or MDEC active in last 30 frames".

---

## 5. GPU (FW:runtime/src/gpu.c, gpu_sw_renderer.c, gpu_gl_renderer.c, gpu_sw_edges.h)

| Topic | FW behaviour |
|---|---|
| Fill (GP0 02, `gp0_exec_fill_rect` ~6502) | X rounded down to 16 pixels (mask 0x3F0), width rounded up to 16. Ignores draw area, mask bit and drawing offset. Wraps around VRAM. Native-wide mode also clears the wide surface |
| Triangle fill rule | PS1-style biased 32.32 fixed-point edge DDA with exclusive right and bottom edges (`gpu_sw_edges.h`, bias (1<<32)-(1<<11)). Quads are split as (0,1,2) and (2,1,3) |
| Oversize reject | `gpu_primitive_reject.h`: polygons and lines are dropped when their vertex span exceeds 1023 horizontally or 511 vertically; checked on parsed coordinates before offset/widescreen transforms; each quad triangle rejected independently; texture page still latches |
| Polyline terminator | Checked before alternating colour/vertex decode so it is accepted in either slot |
| Texpage in a textured poly | Updates draw-mode state (`set_tpage_from_poly`) |
| GP0 E1 | Dither bit forwarded; texture-disable forced 0 |
| E2/E3/E4/E5/E6 | Window, draw area, sign-extended 11-bit offset, mask set/check all implemented |
| GP0 A0 upload | Dimension 0 means maximum (0x400 x 0x200); 128-entry upload history |
| VRAM to VRAM copy (`sw_copy_rect`) | Wraps, row-by-row overlap safe, honours mask check/set, marks dirty rows |
| GPUSTAT LCF | Toggled each VBlank |
| Accuracy docs | `docs/accuracy/axis5_gpu.md` lists discrepancies D1-D12 (dither, fill rule, sprite flip, GPUSTAT bits, 5-to-8 expansion). It is partly stale; re-verify before trusting |

- Widescreen and hacks: native-wide surface, cull-site rewriting (opt-in guarded LUI transform across static, overlay, SLJIT and interpreter paths), picture mirroring, PGXP sub-pixel precision with tolerance options, `fov_scale` (GTE projection-distance scale), texture filter and hi-res framebuffer feedback (VS patches 0014-0017 exist because the VS menu crossfade redraws the frame it just rendered, darkened).
- Renderer stack: software, GL (`gpu_gl_renderer.c`, ~12k lines), Vulkan pipeline cache vars exist, dynamic resolution, render thread, present thread.

---

## 6. CD-ROM, loading, MDEC/FMV, SPU/XA

### 6.1 CD-ROM (`runtime/src/cdrom.c`)

- Sector time: 451584 cycles at 1x, half at 2x (mode bit 0x80). First-read latency 2 sectors at 1x. Far seek 4 sectors, near seek 0x800.
- Speed divisor is 1x during BIOS boot; the configured game divisor takes effect when the game entry fires (`cdrom_notify_game_started`).
- Instant mode: bounded to 32 sectors per frame by default (`instant_period`, minimum delay 500).
- XA and FMV timing stays authentic (`xa_stream_active`); data-read acceleration is skipped when mode bits 0x48 are set.
- Warm routes: opt-in, per-LBA arming (up to 16 routes, 64 LBAs each), `[[runtime.warm_cd_routes]]` with `arm_lba`, `lbas`, `instant_max_per_frame`.
- HINTSTS bits 0-2 are an encoded reason, and the IRQ line is asserted when mask AND status is nonzero; a mask of 0x07 must deliver INT1-5 (docs/internal/upstream/kem0x-pr14-cdrom-encoded-interrupts.md).
- CD-DA with CUE INDEX 00 pregaps, GetlocP, track end handling (upstream notes).
- Always-on 128-entry CD burst ring and a single-outstanding INT latch.
- Speed mods: `psx.enhancement.cd-speed` (divides sector delay, hidden, off by default), `psx.enhancement.fast-loading` (deprecated host pacing). `turbo_loads` keys are ignored. Details in `docs/disc-speed.md`.

### 6.2 FMV skip (main.cpp ~10759-10980)

- Detection: MDEC activity plus `cdrom_xa_stream_active`, with a hold counter. Per-movie frame totals in a table, otherwise START is injected. While skipping, audio is sunk fast and presents are decimated. Config: `auto_skip_fmv`, `fmv_skip_*`; plugin call `psx_mod_set_auto_skip_fmv`.

### 6.3 MDEC and SPU

- `mdec.c`: Beetle-faithful IDCT with an SSE2 path, zig-zag table, colour-decode activity stamp (`mdec_recently_active(frames)`), decode count.
- `spu.c`: Gaussian interpolation (512-entry table), ADSR, noise, volume sweeps, 22050 Hz reverb, capture buffers, IRQ address compare. An ADPCM block with END but no REPEAT must jump to the repeat address, enter release and clear the envelope immediately.
- Private-voice API lets mods play their own samples (`psx_mod_spu_private_voice_*`).

---

## 7. Debug and dev tooling

### 7.1 TCP debug server (opt-in `PSX_DEBUG_SERVER=1`, port 4370; `debug_server.c`, ~18k lines; docs/TCP_COMMANDS.md)

Philosophy: always-on ring buffers that you query; no pause/step. Useful commands: `read_ram`, `write_bulk`, `set_input`, `input_route_start`, `gp1_dump`, `mmio_dump`, `wtrace_range` / `wtrace_dump` (write trace with PC, return address, registers, frame, width, DMA attribution), `frame_fingerprint`, `gcp_ring`, `dma_hold_ring`, `hle_dump`, `overlay_static_entries`, `dirty_ram_stats per_pc`, `gr_record`, `present_shot`, `screenshot_hires`, `turbo`, `watch`. Client: `tools/debug_client.py`. A Beetle PSX oracle on port 4380 does co-simulation (`PSX_COSIM_*`).

### 7.2 Playable replays (.psxrpl; `replay_session.c`, `replay_file.c`, include/replay_file.h; docs/PLAYER_REPLAYS.md)

- Container "PSXRTI3" version 3, 12-byte records (one-based frame, active-low 16-bit buttons, LY LX RY RX, analog flag). One record per guest VBlank, port 1 only.
- Tagged entries: identity (build commit, disc serial, disc SHA-256, BIOS stem, boot mode lle/hle/hle-calls/hle-boot), anchor save state or power-on (with memory-card images), host timing settings, state digests every N frames, END checkpoint, markers, optional thumbnail/name/product, native overlay code set and a code log of when units may run.
- Skippable tags have bit 31 set. Unknown mandatory tags are refused so a replay is never played with a field ignored.
- Env/CLI: `--replay <file> --replay-verdict <json>`, `PSX_REPLAY_FILE`, `PSX_REPLAY_RECORD_*`, `PSX_REPLAY_FAST`, `PSX_REPLAY_EXIT_AT_END`. Playback takes over from the player when a stick leaves a 0x30 deadzone (takeover).
- Verdict compares digests; divergence reports first bad frame and part.

### 7.3 Checkpoints / TAS (docs/TAS_CHECKPOINTS.md; `tas_checkpoint.c`)

`PSX_TAS_SAVE_STATE_AT`, `PSX_TAS_SAVE_STATE_PATH`, `PSX_TAS_RESUME_STATE`, `PSX_INPUT_ROUTE_FILE`; scripts in `tools/tasreplays/`.

### 7.4 Playtest diagnostics (docs/PLAYTEST_DIAGNOSTICS.md; `playtest_diagnostics.cpp`) - closest to our bug-report logger

- Output folder `saves/diagnostics/session-<timestamp>` containing `baseline.pst`, `session.json`, `inputs.csv` (format tag "psxrecomp-input-v2", header comments, per-VBlank latched P1/P2 SIO buttons and sticks) and `telemetry.csv`.
- Telemetry columns cover: sequence, host elapsed and interval microseconds, incident flag, CD state (reading, pending, lba, data read, xa), render passes (count, aborted, verify checks and mismatches), GPU draw commands, host presents and errors, video snapshot (renderer, preset, aspect, widescreen), composed render sizes, verify availability, capture request. (`include/playtest_diagnostic_telemetry.h`.)
- Incident marker: press both stick buttons (L3+R3) together; it also takes a screenshot.
- A sampled digest hashes 16 KiB of RAM per VBlank so all RAM is covered in 128 frames.
- Env: `PSX_DIAGNOSTIC_REPLAY`, `PSX_DIAGNOSTIC_INPUT_ONLY`, `PSX_DIAGNOSTIC_BASELINE`.

### 7.5 Other

- Run report `psx_last_run_report.json` (docs RUN_REPORT_*.md); savestates (`savestate.c`: 12 slots plus a quick slot, F7 menu, per-BIOS folder, `.pst` full machine image, version 3); `boot_state.c`; rewind `psx_rewind.c`; freeze heartbeat and dump (`freeze_heartbeat.c`); `PSX_RUNTIME_PERF_DIAG`, `PSX_BENCH_WINDOW` fingerprints, `PSX_RENDER_PASS_VERIFY`, `PSX_FRAME_TRACE`, `PSX_DEVTRACE`, `PSX_WTRACE_BOOT_RANGES`, `PSX_HEADLESS`, `PSX_HIDDEN_WINDOW`.
- Complete env var list is in `runtime/src/*.c*` (about 300 `PSX_*` names); grep `getenv("PSX_` there.

### 7.6 Mod plugin API (runtime/include/mod_plugins.h; docs/MOD_PACKAGES.md, MOD_MEMORY_ADDRESSES.md)

Instruction plugin (needs the site in `mod_instruction_sites`, exact instruction word must match; may change registers and data but cannot redirect pc or re-enter the guest), memory-address plugin (redirect one load/store's effective address), function entry/filter plugins, guest-function plugins, VBlank/activation/session-reset/savestate/option plugins, `psx_mod_read_*` / `write_*`, `psx_mod_call_guest`, `psx_mod_run_guest_span`, pad transform, wait loops, fixed display aspect, world-scene predicate, render pass APIs, SPU private voice, `psx_mod_set_auto_skip_fmv`, `psx_mod_set_load_acceleration`. Packages declared in `manifest.toml`. VS mods: `vs.enhancement.{exitmenu,framerate,prompts,skiplogos,stickcam,widescreen}` plus a PGXP override.

---

## 8. Dialogue, balloons, fades, FMV, background geometry, NOW LOADING

State of the port: **there is no dedicated handling of these in VS.** Searching the VS sources finds only:

- Dialogue/text boxes: only the game's own text-box functions used by the exit menu (0x800C6BF0, 0x800C8E04, 0x800C8E5C, 0x800C9078) and the "|!" help-line prefix. No speech-balloon patching.
- Fades between logo screens: only the logo skip jumping the counter to the fade-out start (331), and the MAINMENU background fade step at 0x801022D8.
- Opening FMV: only the generic skip (section 6.2) and the "movie active" predicate (display depth 24 or MDEC activity), plus the GIM card pointer 0x800EB9BC which suppresses extra render passes during full-screen cards such as the credits.
- Background geometry: the map renderer clip compares and funnels (section 4.7) and the 60 fps camera/bone replay.
- NOW LOADING: nothing VS-specific. Loading speed is generic CD mods (section 6.1).

---

## 9. Docs inventory (FW:docs)

Summary of the main docs (about 96 top-level plus `internal/` ~38, `upstream/`, `accuracy/`, `ci/`, `performance/`, `tasreplays/`). The read-in-depth ones are marked (R); others are skimmed from their opening.

| Doc | Gist |
|---|---|
| EXECUTION_MODEL, ARCHITECTURE (R) | Three tiers, CPS dispatch, trampoline, overlays, interpreter |
| FUNCTION_DISCOVERY (R) | Discovery modes, jump table proof levels |
| FEATURES, HLE_EXECUTION (R) | Feature list; minimal event HLE and plan |
| COMPILING_OVERLAYS (partial) | Capture to DLL toolchain, caches |
| OVERLAY_CACHE_V2 (R) | Rekeying by function identity, generation-gated validation, async publish, alias roll-up bug |
| disc-speed (R) | CD speed config and warm routes |
| PLAYER_REPLAYS, TAS_CHECKPOINTS, PLAYTEST_DIAGNOSTICS, TCP_COMMANDS (R) | Section 7 |
| config_schema (R, key sections) | recompiler, mod_immediate, runtime, timing |
| RENDER_PASSES, FRAME_RATE | Sandboxed replay of the draw section; temporal interpolation retired |
| accuracy/axis5_gpu, axis5_mdec, axis5_spu | Historical audits, partly stale |
| ENHANCEMENTS (100 KB), SEGMENT_AWARE_CODE (90 KB), RECURSION_BUG, FAITHFUL_TIMING_PLAN, AOT_SHARDING | Skimmed only; read them before relying on them. SEGMENT_AWARE_CODE covers KUSEG/KSEG1 aliases being separate function identities |
| internal/upstream/* | Provenance notes for adopted fixes: primitive-size reject, edge DDA, polyline terminator, encoded CD IRQs, CD-DA pregap, SPU END mute, SPU gaussian, same-thread RFE `$k0`, GTE projection distance scale, boot write watch, guarded MIPS patches |

VS has one doc: `docs/ENGINE_FRAME_RATE.md` (60 fps engine milestones and addresses). One-line summaries of every FW doc were generated to a scratch file in the session scratchpad (`docsum.txt`); regenerate if needed.

---

## 10. Quick lookup: "how did they handle X"

| X | Where |
|---|---|
| Skipping logos | 4.2 (counter write at 0x8006F6EC) |
| Sound driver root-counter events | 3.1 (real BIOS events plus precise timer IRQ) |
| Jump tables | 2.3 |
| Hand-set `$ra` / longjmp return | 2.4 |
| Game rewriting immediates | 2.6, 4.7 |
| Overlay bases | 2.7 |
| VBlank order of operations | 3.1 |
| Spin-wait on VSync | 3.2 |
| GP0 fill quirks | 5 |
| FMV skip | 6.2 |
| Bug-report logging and replay | 7.2, 7.4 |
