# External references

Clones live in `external/<name>/`. That folder is gitignored and read-only: we never commit anything into it. Re-clone with `git clone --depth 1 https://github.com/<owner>/<repo> external/<repo>`.

**What each license lets us do (our repo is GPL-3.0):**

| Repo | License | What it is | How we may use it |
|---|---|---|---|
| [PS1Recomp/ps1-recomp](https://github.com/PS1Recomp/ps1-recomp) | GPL-3.0 | Our base framework (vendored in `ps1recomp/`) | Use and modify freely |
| [ser-pounce/rood-reverse](https://github.com/ser-pounce/rood-reverse) | CC0-1.0 | Vagrant Story decompilation | Symbol names, addresses, struct layouts and analysis notes are free to use. **Don't vendor its decompiled C or asm.** It is still derived from the game's code, so it falls under our game-data rule. |
| [AliGothenburg/VagrantStory-Port](https://github.com/AliGothenburg/VagrantStory-Port) | **none** (all rights reserved) | An existing Vagrant Story native port | **Ideas and facts only. Never copy code.** |
| [riotashley81-jpg/vagrantstory_recomp](https://github.com/riotashley81-jpg/vagrantstory_recomp) | **none** (all rights reserved); built on psxrecomp (PolyForm-NC) | A mature Vagrant Story recomp: widescreen with a 4:3 HUD, button prompts, right-stick camera, save states | **Ideas and facts only** (addresses, which functions to hook). Never copy code. |
| [BlackLabelHQ/RecompOne](https://github.com/BlackLabelHQ/RecompOne) | MIT | Widely used PS1 recomp framework | Code reuse OK, with attribution |
| [mstan/psxrecomp](https://github.com/mstan/psxrecomp) | **PolyForm Noncommercial** | PS1 recomp framework | **Ideas only.** Incompatible with GPL-3.0, so never copy code. |
| [RetroPortingToolKit/recomp-ui](https://github.com/RetroPortingToolKit/recomp-ui) | MIT | UI/launcher framework for recomps | Can be a dependency |
| [Tzeentchnet/Macross-VFX2-Recomp](https://github.com/Tzeentchnet/Macross-VFX2-Recomp) | GPL-3.0 | Port with Vulkan, PGXP and fast loading | Code reuse OK (same license) |
| [RecompTeam/DisruptorRecomp](https://github.com/RecompTeam/DisruptorRecomp) | MIT | Port with widescreen and HD movies | Code reuse OK, with attribution |
| [TekRantGaming/simpsons-wrestling-recompiled](https://github.com/TekRantGaming/simpsons-wrestling-recompiled) | GPL-3.0 | psxrecomp-based port with launcher and options | Code reuse OK (same license) |
| [grumpycoders/pcsx-redux](https://github.com/grumpycoders/pcsx-redux) | GPL-2.0 | PSX emulator with Lua scripting, a GDB server and GPU logging | Reference for hardware behaviour and a ground truth to compare against (run the user's disc locally). Check each file's header for "or later" before copying any code. |
| [libretro/beetle-psx-libretro](https://github.com/libretro/beetle-psx-libretro) | GPL-2.0 (Mednafen) | Accurate PSX emulator | Hardware reference; same "or later" check before copying. |
| [libretro/swanstation](https://github.com/libretro/swanstation) | GPL-3.0 | Fork of DuckStation from before its licence change | Code reuse OK (same licence) |
| [stenzek/duckstation](https://github.com/stenzek/duckstation) | **CC BY-NC-ND 4.0** | Very accurate PSX emulator | **Run the installed program as a reference only** (tools/ds_ref.py, tools/sfx_compare.py). Its repo carries an AGENTS.md asking AI tools not to work on it: agents must not read its source. Use SwanStation (GPL-3.0) for code-level questions. |

Before copying anything from an MIT or GPL repo, add an entry to `THIRD_PARTY.md` with the source, license and commit.

Other active PS1 recomps (from a GitHub search, 2026-12-05) are listed under [Further reading](#further-reading).

## Findings (research pass, 2026-12-05)

These are facts and addresses restated in our own words. **[inf]** means the address was inferred from `jal` targets and function boundaries in our own disc's EXE rather than read directly from a source. Source tags: RR = rood-reverse, VSR = vagrantstory_recomp, VSP = VagrantStory-Port, R1 = RecompOne, PSXR = psxrecomp docs, DIS = DisruptorRecomp, SIM = Simpsons, MAC = Macross.

### Memory map (confirmed by RR, VSR, VSP and our own find_overlay_base)
- The overlay slot table is at 0x80010000 in the boot EXE and holds `{0x80068800, 0x800F9800, 0x80102800, 0x800F9800, 0x800F9800}`. Overlays have no header: RAM address = base + file offset.
- **0x80068800:** BATTLE.PRG (size 0x8D124), TITLE.PRG and ENDING.PRG.
- **0x800F9800:** INITBTL, MAINMENU, GIM/SCREFF2, EFFECT/EFFPURGE.BIN and every PLG*.BIN with code. Many PLG numbers are empty files.
- **0x80102800:** MENU0-5, 7-9 and B-F. MENU6 and MENUA are not code.
- The region 0x800E8000-0x800F9800 is mostly BATTLE's variable area (bss).
- BATTLE calls directly into whatever module is resident at 0x800F9800. Dispatch therefore has to check which module's code is actually in RAM (VSP hashes each function's bytes, rechecking only when a 4KB page has been written; VSR compares two known code words per module).

### Why boot stalls: interrupts (RR, VSR, VSP, R1, our code)
- Vagrant Story links the real PsyQ libetc, libcd and **libds** and runs them as recompiled code.
  - `startIntr` (0x8001FA68 [inf]) calls setjmp, then registers that buffer with BIOS **HookEntryInt** (B(19h)).
  - On an interrupt, the kernel must resume into that saved buffer. That lands in `trapIntr` (0x8001FB40 [inf]), which goes through each pending, unmasked interrupt bit (I_STAT & I_MASK), acknowledges it, calls `handlers[i]`, and then calls ReturnFromException.
  - The VBlank handler `trapIntrVSync` (0x8001FFEC) increments `Vcount`. VSync's wait loop `v_wait` (0x8001F83C, loop head 0x8001F864) spins on Vcount, and that spin is where "VSync: timeout" comes from.
- **CD depends on VBlank too.** `CD_init` (0x80021B14 [inf]) times out after `VSync(-1)+960` VBlanks. libds `DS_init` (0x80024694 [inf]) moves its command queue forward only from a `VSyncCallbacks(0, …)` handler. So no VBlank delivery means no CD.
- 0x800324DC is **data**, libcd's static `tab` struct, which CD_init prints. It is not a function.
- **ps1-recomp bug (verified):**
  - `syscall_c.cpp` puts SysEnqIntRP and SysDeqIntRP at C(01h)/C(02h); psx-spx has them at C(02h)/C(03h).
  - Both are stubbed.
  - Nothing ever delivers I_STAT & I_MASK to the game: `drainPendingCallbacks` only calls callbacks registered through the runtime's own replacement libetc.
- **Design to adopt** (R1 `Interrupts.cs`/`BiosB.cs`, MIT; same idea in VSP):
  1. Implement SysEnqIntRP/SysDeqIntRP priority chains and record the HookEntryInt buffer.
  2. At the existing polling points (backward branches and function calls), when interrupts are enabled (SR IEc and IM2) and I_STAT & I_MASK is nonzero, enter the handler on an exception stack. Save every register first, in this order:
     1. the SysEnqIntRP chains;
     2. the BIOS VBlank and root-counter events;
     3. restore the HookEntryInt buffer and resume with v0=1 until ReturnFromException.

     Then restore the registers. Guard against re-entry.
- The **CD controller must raise IRQ2** with realistic sector timing. R1 never raises it; VSP does, at 12,000 cycles per sector with data reads at 2x.
- Speed-up: treat `v_wait` (0x8001F864) as an idle loop that jumps time ahead to the next device event (VSR).

### Other recompiler pitfalls (RR, VSR)
- **Self-modifying code.** The BATTLE map renderer rewrites four clip-compare immediates (0x80097590, 0x800978F8, 0x800980FC, 0x80098114) as the camera tilts. Emit those as reads from RAM, not constants.
- **Module jumps.** `vs_overlay_jumpToTitle` / `jumpToBattle` restore a saved `$sp` and `j` straight into another module, longjmp-style.
- **Overlay-loaded hook.** `vs_overlay_wait` (0x80010AD4 [inf]) is 1024 nops that flush the I-cache after every overlay load. It is a natural "overlay changed" hook.
- **Hand-written asm in BATTLE.** Heavy scratchpad use; `$gp` and `$fp` used as general registers; computed jumps into 0x20-byte code blocks (`addu t9,0x20; jr t9`). Indirect `jr` targets there are not function entries.
- **BIOS patching** by libgte `_patch_gte`, libapi `_patch_pad` and libcard (B(56h)/B(57h) GetC0Table/GetB0Table), plus `_96_remove`, ChangeClearPAD and ChangeClearRCnt. All need tolerant HLE.
- **Busy-waits on hardware:** RCNT1 (0x1F801110) Hcount, GPUSTAT bit 31 (interlaced title at 512x480), and CD registers.
- The field script interpreter dispatches through a table of opcode function pointers.

### Key game addresses (USA)
**Boot and main loop**
- **Boot:** entry 0x8001F544, then InitHeap 0x80026864, then `vs_main_exec` 0x80042C38. Setup: `sysInit` 0x80042998 [inf]; `sysReinit` 0x80042A64 [inf] registers empty DrawSync and VSync callbacks.
- **Per-frame pump:** `vs_main_gametimeUpdate(mode)` 0x8004261C does `VSync(mode)` and then `processCdQueue`.
- **Frame rate:** `vs_gametime_vblanksPerFrame` 0x8005E24C (2 = 30 fps, 4 = 15 fps). It is set by `setFrameRate`, by script opcode F1 (0x800BB4CC), and by cutscenes.
- **BATTLE frame swap:** `func_8007629C`, called from 0x8007A794 in `vs_battle_exec` (0x800798A4).

**Disc and overlays**
- **CD queue:** `initCdQueue` 0x80044AE4 [inf], `cdEnqueue` 0x80044BC4 [inf], `processCdQueue` 0x80044C74 [inf], `vs_main_diskLoadFile` ~0x8004493C.
- **Overlay loaders:** `loadBattlePrg` 0x80041E4C, `loadTitlePrg` 0x80041F34. `vs_main_execTitle` 0x80042BAC calls `vs_title_exec` 0x80071334.

**Graphics state**
- **Libraries:** PutDrawEnv 0x80028CB4, DrawOTag 0x80028C44, DrawSync 0x80028650, VSync 0x8001F6C4, SetGeomScreen 0x80041534, SetGeomOffset 0x80041540.
- **Buffers:** ordering table 0x80055C80, DRAWENV[2] 0x8005E0D0, DISPENV[2] 0x8005E188, frameBuf 0x8005E210.
- **Projection:** distance 0x8005E248 (default 0x200), near clip 0x8005E0C8.
- **Screen:** gameplay is 320x224, double-buffered side by side (x=0 and x=320). BATTLE screen setup is `func_800760CC(320,240,…)`, with SetGeomOffset(160,112) every frame.
- **Camera:** scratchpad view matrix 0x1F800014, position 0x1F800034, look-at 0x1F800044, angles 0x1F800054 (12-bit). Camera mode 0x800F18F0, spherical camera ~0x800F19D0.
- **Actors:** list 0x800F1928, table 0x800F4538 (17 entries); bone build 0x800B3A68.

**Game state**
- **State bytes:** menu state 0x800F51C0 (0x3F = closed). Ashley's actor pointer 0x800F19FC (+0x20 bit0 = weapon drawn). First-person flag 0x800F186C.
- **Pads:** pressed/repeat/state at 0x8005E1D0, 0x8005DFDC and 0x8005E238. Soft reset `vs_main_resetGame` 0x80042364.
- **Which module is loaded (code-word checks):**
  - BATTLE: 0x8009723C == 0x3C071F80 and 0x800C8C50 == 0x27BDFFD8.
  - TITLE: 0x80068900 == 0x8006CB3C and 0x80069800 == 0x3C048006.
- **Movies:** TITLE.PRG `initMoviePlayback`/`playMovie`, using libpress at ~0x80071D9C.
- **XA:** `vs_main_streamXa` ~0x800449E8.
- **Logo skip:** the TITLE logo loop compares against 364 frames at 0x8006F6EC (counter in s2). Setting it to 331 jumps to the fade.

### Button icons in VRAM (VSR; verified by us, see docs/notes/button-icons.md)
- The game's 4-bit font page is at x=768:
  - round face-button icons at (768,128), 16x16
  - L1/R1/L2/R2 caps at (768,145), 16x12
  - inline text glyphs at (850,98), 12x9
  - CLUT at (944,223)
- VSR's approach: hash the stock rectangles a few times a second, then repaint them through a host-side VRAM write. Guest RAM is never touched.
- Right-stick camera by rewriting the pad: L1/R1 rotate (BATTLE `func_8006E158`). In first-person, the stick acts as the D-pad.

### Enhancement techniques (survey)
**Widescreen.** Two models.
- **Option A: squash and stretch.**
  - Scale the X output of RTPS/RTPT by (4/3)/aspect inside the GTE. This is identity at 4:3, and the guest's H value is untouched.
  - Re-squash each 2D primitive about a pivot.
  - Only do it while a 3D scene is drawing, i.e. GTE projections have happened since the last draw-area change (DIS `gpu_ws_frame_kind.h`).
- **Option B: native-wide** (VSR, MAC). Render beyond 0..320 and re-anchor the HUD by walking the ordering table at DrawOTag (SIM).
- **Culling, native-wide model (B):** widen the screen-edge tests by the margin and **never force them to keep everything**, because forced keeps overflowed fixed-size primitive lists.
  - VS's map-renderer tests: quad at 0x80098014, triangle at 0x8009820C.
  - Upper-edge (<320) tests: 0x800980BC/C4/CC/D4 and 0x80098304/0C/14.
  - Lower-edge (<0) tests: 0x80098094/9C/A4/AC and 0x800982E4/EC/F4.
  - "Actor culling: 0x800B28A8" (VSR): in our image that is the actor draw, not a cull; with a GTE X squeeze none of these need widening (docs/notes/hardware-renderer.md, Culling).
  - Gate widening on BATTLE being loaded and no full-screen menu open. Switch to 4:3 after 2 frames; back to wide after 10.
- Depth-of-field blur layer: VRAM (704,256), 320x224.

**60 fps.** Game logic runs per frame at 2 VBlanks per frame. Options:
- (a) Interpolate the camera and bones between ticks and redraw (VSR replays the game's draw code in a sandbox). Hook points: 0x8007A5F4 (draw start) and 0x8007A794 (swap).
- (b) Remove the floor and patch integrators that run once per frame (SIM).
- (c) Overclock the CPU with a governor to steady 20-30 fps dips (SIM).
- Event scenes are the hard case.

**Fast loading.** Speed up host pacing while a sustained load is detected (the frame counter stalls for N VBlanks). Never make guest-visible CD reads instant by default: that froze boot elsewhere (PSXR `LOAD_TIME_ZERO`). VSP's alternative: data reads at 12k cycles per sector, with XA kept at real time.

**Renderer and precision.**
- Render native VRAM as the source of truth and redraw primitives at N× (VSP).
- An upscaled VRAM with tracked readback regions (R1, PSXR).
- PGXP keyed by guest RAM word address (PSXR) or by the rounded screen word (VSP, ~90% hit rate). **Ship perspective-correct texturing first.** Partial geometry correction cracks meshes.

**Patch mechanism to build.** Guarded `{address, expected_word, replacement | hook}` tables in our config, failing hard when the word doesn't match, with each overlay variant checked separately (DIS/PSXR concept).

**Launcher and settings.** recomp-ui (MIT): C ABI, ImGui, GL, SDL2/3. The host fills `RecompLauncherCGameInfo` and calls `recomp_launcher_run_window`. The in-game menu goes through `recomp_runtime_ui_*`. Use one settings table for both launcher and game (DIS).

### Framework decision
Stay on ps1-recomp (C++/GPLv3) and borrow designs from RecompOne (MIT, attribute in THIRD_PARTY.md):
- interrupt delivery
- per-overlay function tables, with an overlay evicted when overwritten
- later, the renderer stack: upscaled VRAM, wide margins, NativeGeometry, interpolation; also MDEC and XA as references

Why not switch:
- RecompOne is C#. Its recompiler emits C#, so switching means a full rewrite and losing recomp-ui.
- It doesn't fix our CD interrupt gap: it never raises IRQ2.
- Its upstream rejects AI-written PRs.

## Further reading
- BlackLabelHQ/MediEvilRecomp, Unchiga/YuGiOhForbiddenMemoriesRecomp, obaidr1/hercules-recompiled, BrazilianHobbyist/Project-RE-Visited-RE3: larger RecompOne/psxrecomp-era ports
- rash-pro/lionheart (FF8, MIT) and alexbeavs-ps1-ports/parasite-eve-recomp: Square titles from the same era, with similar engines (MDEC, XA, overlays)
- SomeoneIsWorking/psx-spyro and psx-spider-man (MIT): built on the "psxport" framework
- Comfubar/PS1-Recomp-Ports: catalog of RecompOne ports

## Full maps of the VS ports

Look things up here before searching the ports again (facts and our own wording only):

- [port-maps/VagrantStory-Port.md](port-maps/VagrantStory-Port.md): architecture, GPU command by command, VS-specific hooks, CD/MDEC/SPU timing, the bugs its tests pin down, tooling.
- [port-maps/vagrantstory_recomp.md](port-maps/vagrantstory_recomp.md): vagrantstory_recomp and psxrecomp: recompiler, runtime timing, the VS hook table (logo skip at 0x8006F6EC, title, 60 fps, widescreen), playtest diagnostics and replays, GPU and CD facts.

## Findings (VS ports, second pass, 2026-12-05)

Ideas and facts only; VSP and VSR have no licence.

- **Speech balloons** use a 64×64 texture window (GP0 `E2000318`). VSP's tests check that the window wraps u/v and that polygons follow the top-left fill rule (no right or bottom edge). VSP also computes barycentric UVs in double precision: float error (247.99997 for 248) picked a neighbouring transparent texel and drew streaks.
- **Logos** (VSR): TITLE's publisher/developer screens show two logos for 364 frames each, with a fade-out at the end of each.
- **Opening credit cards** (VSR): full-screen images uploaded straight into the frame buffer after the frame's OT; cards black out the screen with a grid of 64×15 black tiles and wipe in and out a scanline at a time.
- **Menu crossfade** (VSR): the game redraws the previous frame darkened every frame.
- **Cutscene trail effect** (VSP): a 15bpp sprite whose texture lies in its own draw area has to be drawn in order, row by row, so it reads its own fresh pixels.
- **Fill (GP0 0x02)** (VSP): x masked to 0x3F0, width rounded up to 16, ignores the draw area. **VRAM copy (GP0 0x80)** goes through a temporary buffer (overlap-safe), and a size of 0 means 0x400/0x200.
- **Loads** (VSP): data-read sector period cut to 12,000 cycles at 2x (hardware 225,792), kept real for XA and while the previous sector hasn't been taken. GetlocP reports the last delivered sector, because VS's loader checks position after every sector. psxrecomp's notes say a guest-visible "instant" disc speed broke another game; it uses a load turbo instead (4-frame entry, 6-frame release).
- **Overlays:** VSP compiles every `.PRG` (MAINMENU, MENU*, INITBTL, SCREFF2); neither port compiles EFFPURGE or the PLG files ahead of time.
- **Computed jumps and shared epilogues:** VSP sends such functions to an interpreter rather than compiling them; VSR's framework resolves jump tables by a backward slice (`external/psxrecomp/docs/FUNCTION_DISCOVERY.md`).

