# Map of the reference port "VagrantStory-Port" (vsport)

Read-only reference clone at `external/VagrantStory-Port` (git shows a single commit, "Version 0.4.0").
It is a C++20 native port of Vagrant Story: a hybrid static-recompiler / interpreter runtime with a
software PS1 GPU (plus an optional Direct3D 11 upscaler), SPU, CD-ROM, MDEC, pad and memory card.

**Licence rule.** That repo has no licence and ours is public. This document records facts,
addresses, behaviours and algorithms in our own words, plus file/function names and line numbers.
No code is copied. All paths below are relative to `external/VagrantStory-Port/`; `F:L` means
file and line number as read in the 0.4.0 tree.

How to use this file: section 1 is architecture, 2 is the GPU, 3 the VS-specific table, 4 the other
hardware, 5 the bugs the tests pin down, 6 tooling, 7 the specific UI/visual topics, 8 gaps in the
port (things it does NOT do, so we do not assume it solved them).

---

## 0. Repo layout (22k lines)

| Area | Files | Lines | Note |
|---|---|---|---|
| Runtime / bus / HLE BIOS / DMA / IRQ | `src/runtime.cpp`, `include/vsport/runtime.hpp` | 2365 / 328 | Everything below the CPU |
| GPU (native, authoritative) | `src/psx_gpu.cpp`, `include/vsport/psx_gpu.hpp` | 1609 / 233 | Software rasteriser into 1024x512 u16 VRAM |
| Upscaled GPU (display-only) | `src/hr_software.cpp`, `src/d3d11_hr_backend.cpp`, `include/vsport/hr_backend.hpp`, `pgxp.hpp` | 611 / 1176 / 108 / 92 | Redraws a queued copy of primitives at Nx |
| Presenter | `src/d3d11_renderer.cpp` (+ GDI fallback in `tools/vs_host.cpp`) | 734 | Shows display area, 15/24-bit |
| CD-ROM | `src/psx_cdrom.cpp`, `src/cdrom_iso.cpp` | 426 / 480 | Command set, ISO9660, `.sbi` |
| MDEC | `src/psx_mdec.cpp` | 411 | Decodes whole command at once |
| SPU | `src/psx_spu.cpp` | 710 | ADPCM, ADSR, reverb, XA |
| GTE | `src/gte.cpp` | 557 | Plus widescreen scale and exact-vertex cache |
| Recompiler | `src/cfg_lifter.cpp`, `tools/vs_recomp.cpp`, `src/psx_exe.cpp`, `src/mips_decoder.cpp` | 669 / 241 / 270 / 249 | Emits C++ per function |
| Hosts | `tools/vs_host.cpp` (Win32), `tools/sdl_host.cpp` (Linux/Android) | 1519 / 1821 | Window, input, pacing, CLI |
| Misc | `src/free_camera.cpp`, `src/cheats.cpp`, `src/savestate.cpp`, `src/memcard.cpp`, `src/texture_replace.cpp`, `tools/achievements.cpp` | | |
| Tests | `tests/test_core.cpp` (1225), `tests/test_gpu_hr.cpp` (438) | | Each test encodes a past bug, see section 5 |

---

## 1. Architecture

### 1.1 How game code runs

* **No BIOS image, no real boot.** The host reads `SYSTEM.CNF` from the disc, extracts the boot EXE
  (`SLES_027.54` PAL, `SLUS_010.40` US; `SLPS_023.77` is recognised in `src/psx_exe.cpp:103`), and
  `PsxRuntime::load_exe` copies it to its load address and sets PC, GP, SP/FP (SP = `s_addr+s_size`,
  fallback 0x801FFF00), RA = 0x80000000 (`src/runtime.cpp:165-195`). COP0 SR is set to
  0x40000401 (COP2 on, IM2 on, IEc on) so interrupts are enabled from the first instruction. A BREAK
  word is planted at physical 0 as a return sentinel.
* **BIOS is high-level emulated** (`handle_bios_vector`, `src/runtime.cpp:1345-1706`). Jumps to
  0xA0/0xB0/0xC0 are intercepted by masked PC; function number is read from `$t1`. The three vectors
  in RAM are filled with a bare return (F:L `runtime.cpp:143-146`) so code that reads them sees something sane.
* **Hybrid dispatcher.** A table `aot_funcs_` maps KSEG0 address to one or more native functions,
  each with `byte_len` + FNV-1a-64 hash of the original code bytes (`register_func`,
  `runtime.cpp:2008-2014`). `find_aot_func` (`:2020-2063`) validates the hash only when a 4 KB-page
  "write epoch" over the function's bytes changes (every RAM write bumps its page's epoch,
  `runtime.cpp:258-311`), so **overlays that are swapped into the same slot automatically fall back
  to the interpreter or pick the matching variant** (test `test_submenu_overlay_signature_switching`).
  Env var `VS_AOT_DENY=lo-hi` (hex) disables native code in a range for bisecting (`:2021-2031`).
* **Call model.** `call_function` (`:2075-2149`): BIOS vector first; then native function if hash
  matches; otherwise run the interpreter until `PC == return RA and SP >= entry SP` (checking SP, not
  just PC, so recursion through one call site is not mistaken for the return). Native code that
  does `jr $ra` to a target inside its own function (a "pseudo call with hand-built $ra") cannot be
  expressed in lifted C++, so the remainder is finished in the interpreter (`:2093-2120`).
* **Interpreter** `step_interpreter` (`:2151-2337`): decodes each word each time, 3 cycles per
  instruction (`ctx.cycles += 3`), JAL/JALR set `pending_aot_call_pc_` so the next iteration of
  `run()` can jump into native code. `run()` (`:2339-2363`) is the top loop; it also honours
  `request_break()` for save states.
* **Recompiler** (`src/cfg_lifter.cpp`): static pass per overlay file: finds functions from JAL
  targets and `addiu sp,sp,-N` prologues (with sanity windows), ends a function at a `jr/j/break`
  past the farthest local branch, and **rejects** functions with a switch-table `jr $reg` (non-RA)
  or external jumps after touching `$ra/$sp` (`cfg_lifter.cpp:329-357`) - those run in the
  interpreter. Delay slots are emitted inline; a delay slot that is also a branch target is emitted
  twice with a skip label so it runs once (`:39-45, 469-470, 596-600`; regression test
  `test_lifter_labeled_delay_slot_runs_once`). Backward jumps call `poll_hardware` and
  `should_unwind` so loops still service interrupts (`:507-516`). Each instruction adds 3 cycles.
  Output per module registers every function with length + hash (`:648-660`). README claims 21
  modules / 3,138 functions.
* **Overlay base solver** (`src/psx_exe.cpp:134-268`): for each `.PRG` it finds `addiu sp,sp,-N`
  offsets and JAL targets and votes for a 0x800-aligned base such that target - prologue_offset is
  a candidate; picks the best with >=2 votes (fallback: a JAL page with >=4 hits).

### 1.2 Time, VBlank, interrupts, root counters

* **Master clock = CPU cycles at 33.8688 MHz.** `poll_hardware` runs the hardware tick when >=64
  cycles have elapsed (called from interpreter steps, lifted call sites and backward branches).
  `tick_hardware` (`runtime.cpp:989-1111`) advances in this order: overclock scaling, timers,
  VBlank, SIO ACK, CD-ROM, SPU, MDEC-out DMA completion, then `check_and_enter_interrupt`.
* **VBlank period follows the video mode the game programmed**: 677,376 cycles when GPUSTAT bit 20
  (PAL, GP1(08h) bit 3) is set, else 564,480 (`:1050-1053`; test `test_vblank_period_follows_video_mode`).
  `--pal60` forces the NTSC period for a PAL disc ("PAL 60" speed-up, measured: sound/text speed are
  timer-driven and do not change). Each VBlank: increments `vblank_frames_`, calls `gpu_.on_vblank()`,
  flushes the memory card to disk if dirty and >25 vblanks idle, sets I_STAT bit 0, delivers kernel
  events class 0xF0000001 and 0xF2000003, flushes the upscaled picture, then calls the host callback
  which pumps the window, presents and throttles (`:1054-1070`).
* **Root counters** (`:999-1048`): timer 0 steps by elapsed cycles (sysclk only, dot clock not
  modelled); timer 1 advances once per 2160 cycles ("HBlank", constant for NTSC and PAL) or adds 2160
  per tick in sysclk mode; timer 2 steps every 8 cycles (or every cycle with mode bit 9 clear=...see
  note) - the code uses `step=1` when mode bit 9 is set else 8. On reaching target with the reset
  bit set the counter clears, bit 11 sets, and with IRQ-on-target (bit 4) I_STAT bit 4/5/6 is set and kernel
  events 0xF2000000+n delivered. Writing a counter *mode* register **resets the counter to 0**
  (`:719-722`); reading mode **clears the reached bits 11/12** (`:399`). The BIOS root-counter calls
  (SetRCnt B0:02, GetRCnt :03, StartRCnt :04, StopRCnt :05, ResetRCnt :06) are HLE'd
  (`:1515-1558`); SetRCnt converts the BIOS mode flags to hardware mode bits (sysclk/8 for counter
  2 unless the "system clock" flag, HBlank source flag for counters 0/1, IRQ enable flag 0x1000).
  GetRCnt(3) returns the vblank frame count. **This is how the Vagrant Story sound driver is clocked**
  (root-counter events); the port does not special-case it, it just provides these events faithfully.
* **Interrupt entry** `check_and_enter_interrupt` (`:1113-1237`), only when SR IEc and IM2 are set
  and something is pending and there is a handler (HookEntryInt jump buffer, a SysEnqIntRP chain, or
  a root-counter IRQ bit `0x71`): saves the full interrupted context, pushes SR mode bits, sets Cause
  IP2, then (1) runs the priority chains 0..3 registered with SysEnqIntRP (C0:02) - each node has
  next, func2, func1; func1 is the test, if it returns non-zero func2 runs and the chain stops - using
  a private stack (0x8000F780) and return address 0x80000500; (2) services counter IRQs 4-6 and VBlank:
  auto-acknowledge I_STAT bit if the BIOS "clear" flag for that counter is set (ChangeClearRCnt C0:0A,
  default on for all four), then dispatch enabled kernel events (class 0xF2000000+n then 0xF0000005+n
  for counters; 0xF2000003 then 0xF0000001 for VBlank). Events with mode 0x1000 and a handler are
  **called as functions**; others just get a "delivered" flag that TestEvent/WaitEvent consume;
  (3) if IRQs remain, it emulates the PsyQ `HookEntryInt` path by loading registers from the jmp_buf
  and running the interpreter (or native code) until the handler calls `ReturnFromException` (B0:17).
  `restore_interrupted_context` (`:1239-1256`) restores GPRs/HI/LO/PC but **keeps COP0 as it is after
  the handler, except SR/Cause/EPC** - because LibCrypt on the PAL disc keeps its state in the debug
  registers (COP0 $3/$5/$9) and updates them from CD callbacks that run inside the IRQ.
* **Critical sections**: SYSCALL 1/2 just clear/set SR bits 0x0401 and return the previous enable
  state (`:1991-2006`).
* **Frame pacing is done by the host, not the emulator.** Win32: after each VBlank callback it
  sleeps to a 50/60 Hz QPC deadline (`vs_host.cpp:1161-1181`); resyncs if >4 frames behind;
  holding **Tab** drops the sleep (fast-forward) and the audio code drops excess queued samples
  (`win32_audio.cpp:236-243`). SDL host does the same with `SDL_DelayPrecise` (`sdl_host.cpp:1582-1593`).
  `--no-throttle` skips it. `--overclock N` (100-400) divides elapsed hardware time so the CPU gets more
  instructions per frame (reduces game slowdown and shortens loading), `runtime.cpp:990-997`.
* **Run-ahead / rewind / save states** use `request_break()` to unwind the native call stack at a clean
  point and `load_state_fast`; details in section 6.

### 1.3 DMA and bus

* All DMA is **instantaneous and synchronous** inside the CHCR write (`execute_dma`, `:846-958`).
  Channels handled: 0 MDEC-in, 1 MDEC-out (armed, completes later), 2 GPU (linked list and block),
  3 CD-ROM, 4 SPU, 6 OTC. Linked list: header word's top 8 bits = payload word count, low 24 = next;
  loop terminates on 0x00FFFFFF (guard 0x40000 nodes). OTC fills backwards and writes the
  0x00FFFFFF terminator at the lowest address. Completion bit in DICR is raised only if the channel
  enable bit is set; master flag bit 31 and IRQ3 follow `update_dicr_irq` (`:803-820`), which also
  fires kernel event 0xF0000004 on a 0->1 edge of the master flag.
* DICR/I_STAT/I_MASK byte and halfword writes are supported (the game's PsyQ code uses `sb` to
  0x1F8010F6/F7 to toggle the DMA3 IRQ per STR sector); see tests in section 5.
* GPUSTAT read (`psx_gpu.cpp:111-115`): bit 31 (even/odd line) **flips on every read** so
  `VSync`-style polling loops can never hang; bits 26-28 (ready for cmd / VRAM-to-CPU / DMA block)
  are forced on. There is no real busy time.
* SIO0: only pad slot 1 exists; the memory card is **not** simulated at SIO level but via the
  BIOS HLE (section 4.5). Details in 4.5.

---

## 2. GPU

Two layers. The **native** GPU (`PsxGpu`) is authoritative: 1024x512 u16 VRAM, GP0/GP1 state,
CPU<->VRAM transfers, and a simple software rasteriser. The **upscaled** layer (`HrBackend`) is
display-only: each primitive is also queued with the state it needs and redrawn at Nx in 24-bit
colour by a software (threaded) or Direct3D 11 backend; VRAM reads, DMA and textures always use the
native VRAM. Everything in the upscaled layer is optional (`--scale 1` = off).

### 2.1 GP1 (display control), `psx_gpu.cpp:139-209`

| GP1 | Behaviour in vsport |
|---|---|
| 00h reset | Full `reset()` incl. VRAM clear (the real chip does not clear VRAM) and GPUSTAT=0x1C802000 (display **disabled** bit set, per test `test_gpu_display_off_is_black`) |
| 01h | Clears FIFO/command state |
| 02h | Clears IRQ flag (bit 24) |
| 03h | Display enable; when off, the picture is shown black (D3D11 renderer `d3d11_renderer.cpp:543-553`, GDI path and PPM dump too). The game uses this while it rearranges VRAM before FMV |
| 04h | DMA direction bits 29-30 |
| 05h | Display start X (mask 0x3FE, even) and Y (9 bits); a change calls `interp_on_swap` (frame interpolation bookkeeping) |
| 06h | **Ignored** (horizontal display range never used) |
| 07h | Vertical range Y1..Y2; height = clamp(Y2-Y1, 16..288), doubled in 480i mode |
| 08h | Display mode: width from the 256/320/512/640 table or 368 when bit 6; PAL bit 3; 24-bit bit 4; interlace bit 5; vertical-res bit 2. Doubles/halves the stored height when the 480-line state changes |
| 10h | Info reads: 2 = tex window, 3/4 = draw area, 5 = draw offset, 7 = GPU version 2; 0-1, 6 unsupported |

`is_pal`, `is_24bit_display`, `display_enabled` are derived from GPUSTAT bits 20, 21, 23.

### 2.2 GP0 command sizes and decoding

`gp0_command_length` (`psx_gpu.cpp:42-75`): polygons 0x20-0x3F = 1 + verts (+ verts-1 colours if
gouraud) (+ verts if textured); rectangles 0x60-0x7F = 2 (+1 if textured) (+1 if variable-size);
lines 0x40-0x5F = 3 or 4 words; 0x02 = 3; 0x80 = 4; 0xA0/0xC0 = 3; everything else 1.
`write_gp0` (`:211-248`) is a word FIFO: CPU->VRAM mode consumes two pixels per word; polyline mode
swallows words until a terminator pattern (top nibble pairs 0x5000 5000 mask); command dispatch is
when the FIFO reaches the expected length.

| GP0 | Behaviour / quirk |
|---|---|
| 00h, 01h, 1Fh, 03h-1Eh | No effect (no cache, no GPU IRQ) |
| **02h fill** | X masked to 0x3F0, width rounded **up** to 16 px, height 9 bits, Y 9 bits; **ignores the drawing area and the mask bit**; flushes upscaled queue first; no X/Y wrap handling beyond `write_vram_pixel` masking (`:1020-1046`) |
| **20h-3Fh polygons** | 3 or 4 vertices; quad = two triangles (v0,v1,v2) + (v1,v2,v3). Coordinates are sign-extended 11 bits plus drawing offset. Raw-texture bit (bit 0) forces colour 0x80 (neutral). Flat polygons copy colour 0 to all vertices. Textured: vertex 0's high half = CLUT, vertex 1's high half = texpage and **also overwrites the current `texpage_`** (stored whole, 11 bits) (`:874-897`). Oversized polygons (>=1024 wide or >=512 tall) are dropped (`:757`); zero-area dropped |
| **Triangle fill rule** | Barycentric inside test with per-edge bias: an edge counts as inclusive when it goes "down" (dy>0) or is horizontal going left (dy==0, dx<0), otherwise exclusive. Gives the top-left rule; quad test `test_gpu_texture_window_and_fill_rule` requires a 4x4 quad (10,10)-(14,14) to cover exactly 16 pixels and not touch x/y = 14 (`:785-802`) |
| Gouraud | Per-pixel barycentric weights with integer division by the area (truncating); no dither (README says nothing) (`:803-808`). In the upscaled layer the interpolation is done in **double precision relative to vertex 2** because float sums turned a colour of 128 into 127 and a texture coordinate of 248 into 247.99997 (`hr_software.cpp:446-457` comment) |
| Texturing | UV interpolated affinely with integer divide, stored as u8. Texel `0x0000` = transparent. Texel is expanded as 5 bits << 3. Modulation `min(255, (texel*colour)>>7)` per channel: colour 0x80 = neutral, >0x80 brightens (clamped). Result quantised back to 5 bits with plain truncation (`>>3`), **no dithering** |
| Semi-transparency | Polygons: if the primitive is flagged semi-trans, textured pixels blend only when **texel bit 15 is set** (per-texel STP); untextured pixels always blend. Mode = texpage bits 5-6: 0 = (bg+fg)/2, 1 = bg+fg saturated, 2 = bg-fg floored at 0, 3 = bg + fg/4 saturated. Computed at 8-bit per channel from the 5-bit background (`<<3`), then truncated. For untextured polygons the mode comes from the last E1/texpage written |
| Mask bit | E6 bit 0 "set mask": drawn pixels get bit 15; bit 1 "check mask": pixels whose existing bit 15 is set are skipped. Applied in `plot_vram_pixel` (used by polygons, sprites, CPU->VRAM and VRAM->VRAM) but **not** by fill. For textured output the texel's own bit 15 is OR'd in as the pixel's mask bit (`:827-828, 1006`). Also GPUSTAT bits 11-12 mirror E6 |
| **40h-5Fh lines** | **Not rendered.** Only sets "polyline" state for the multi-segment variants; primitives counted but no pixels (`:919-925`). Nothing in VS's normal rendering appears to need them |
| **60h-7Fh rects/sprites** | Size code 0 = variable (W 10 bits, H 9 bits), 1 = 1x1, 2 = 8x8, 3 = 16x16. Textured sprites sample `(base_u + dx, base_v + dy)` with **u8 wraparound** (UV wrap inside the 256x256 page) then the texture window. **No sprite flip bits** (E1 bits 12-13 are never decoded). Sprite always uses the current `texpage_` (not carried in the packet); semi-trans per texel as polygons. Clipped per pixel to the drawing area; no offset-wrap |
| **80h VRAM->VRAM** | Reads the whole source rectangle into a temp buffer first (so overlapping copies are safe), then writes each pixel through the mask logic; size 0 = 1024/512; **no X/Y wrap on the source rectangle** other than 10/9-bit pixel masking; flushes and syncs the upscaled layer by replicating the upscaled picture (`hr_copy_rect`) so a copied frame keeps full detail |
| **A0h CPU->VRAM** | Streams two pixels per word through `plot_vram_pixel` (so mask rules apply), size 0 = full; on completion syncs the upscaled layer and registers the rectangle as an "upload" for texture packs |
| **C0h VRAM->CPU** | Cursor read, two pixels per GPUREAD |
| E1 | Texpage: stored in `texpage_` (low 11 bits) and in GPUSTAT bits 0-10. Bits 9 (dither), 10 (draw-to-display) and 11 (tex-disable) have **no effect**. Bits 12-13 (rect flip) ignored |
| E2 | Texture window: mask X/Y and offset X/Y (5 bits each, units of 8 texels). Applied per texel as `(u & ~mask) | (offset & mask)`. Test uses mask 0x18 (=0xC0 texels) |
| E3/E4 | Drawing area, 10-bit X, 9-bit Y. E3 additionally resets the optional depth buffer of the upscaled layer ("a new picture starts") |
| E5 | Drawing offset, signed 11 bit each |
| E6 | Mask bits (above) |

### 2.3 Display / presentation

* The display area is read from VRAM at `(disp_x, disp_y)` with `disp_width_ x disp_height_`
  (`export_bgra8888`, `psx_gpu.cpp:1135-1169`). No overscan/crop, no horizontal range, no per-field
  interlace weaving - a 480i picture is simply a taller block.
* **24-bit mode** (MDEC FMV): each output pixel reads three consecutive bytes of the row starting at
  byte offset `disp_x*2 + x*3`, wrapped at 2048 bytes. Same math in the HLSL shader
  (`d3d11_renderer.cpp:91-113`) and the GDI path.
* 15-bit -> 8-bit expansion uses `(c5*527+23)>>6` (exact rounding), in all paths and in the
  upscaled layer.
* The presenter keeps the chosen aspect (4:3, 10:7, 3:2, 16:10, 16:9, fill) with letterboxing;
  see `d3d11_renderer.cpp:598-620`. Filters: sharp, bilinear, CRT scanline.

### 2.4 The upscaled ("HR") renderer and its VS-motivated hacks

All of these only touch the display copy; native VRAM stays exact.

| Feature | Where | What and why |
|---|---|---|
| **Queue with delayed draw** | `hr_queue`, `flush_hr` (`psx_gpu.cpp:341-444, 542-568`) | Primitives are queued with texpage/CLUT/window/mask/area and drawn later. Anything that writes VRAM (fill, upload, copy, E3 depth reset, the native draw of a primitive that overlaps its own texture) first flushes if the queue reads that area (`hr_guard_write`, 64x16-pixel cell bitmap `tex_cells_`). Without this the upscaled picture would sample textures after the game replaced them (memory-card screen icons, animated textures) - test `test_gpu_upscaled_queue_sees_old_textures` |
| **Self-texturing sprite ("trail effect")** | `psx_gpu.cpp:410-433`, `hr_software.cpp:572-581`, test `test_gpu_mask_bit_and_self_texturing_sprite` | VS cutscenes draw a **15bpp sprite whose texture page is its own draw area, shifted 2 rows** (a smear/trail). It reads pixels it wrote earlier in the same command, so the native rasteriser's row-by-row order matters. HR detects: textured, rect, 15bpp, no texture window, texture rect overlaps destination rect -> `self_tex`; flushes the queue, draws it serially reading the upscaled picture itself; D3D draws it in row strips through a picture copy |
| **Rim light** | `psx_gpu.cpp:899-915`, `hr_software.cpp:276-287`, test `test_gpu_rim_light_modes` | In cutscenes/menus VS draws every character twice: first with colour 0xFFFFFF (over-bright, normal texture modulation), shifted about 1 native pixel toward the light, then normally on top. Detected as: textured, not semi-trans, not raw-textured, all vertices exactly white. At Nx this 1-px offset becomes a thick band, so the copy is matched to its following normal polygon (same UVs/texpage/CLUT, vertices within 4 px) and re-offset (Sharp = 1 upscaled pixel), or drawn twice at 30% and 40% opacity at full and half shift (Soft), or dropped (Off) |
| **Constant-UV polygons** | `hr_software.cpp:388-392, 446-457`, test `test_gpu_upscaled_constant_uv_has_no_holes` | VS covers the "void" around rooms with polygons whose vertices all share one UV. Float rounding sampled the transparent neighbour texel and left streak holes. Fixed with double precision and a tiny epsilon (1/4096) so exact integers stay exact |
| **Dark modulation / black rule** | `hr_software.cpp:34-38`, test (second half of queue test) | HR keeps 8-bit precision for dark textures but forces **black wherever the 15-bit native result would be 0** (colour < 8 flat, or texel*light>>7 == 0 in 5-bit). Otherwise faint texture detail showed in the black void |
| **PGXP-style exact vertices** | `pgxp.hpp`, `gte.cpp:296-303`, `psx_gpu.cpp:876-885` | The GTE stores every un-clamped projected point (float x,y,depth) under its rounded SXY word; the GPU looks vertices up by that word. VS copies GTE results through its own code, so addresses cannot be followed; matching by value hits ~90-96% of vertices. Entries expire after 8 frames; two different points rounding to the same pixel in one frame are marked ambiguous and ignored; lookup also requires floor(exact) == rounded value so a wrong pick never moves a vertex a whole pixel. Used for sub-pixel edges and for perspective-correct texturing (test `test_gpu_exact_vertex_positions`, `test_gpu_perspective_textures`; depth must be >0 for all 3 vertices) |
| **2D vs 3D classification** | `psx_gpu.cpp:14-17, 743-746, 977` | A vertex is "3D" if the GTE produced its word within 2 frames. A polygon is 3D with >=2 such vertices; **all sprites are 2D** (VS only draws 3D with polygons; damage numbers are placed at projected points so they must be treated with their 2D siblings) |
| **Widescreen "Hor+"** | `gte.cpp:282-284`, `psx_gpu.cpp:586-693` | GTE RTPS multiplies projected X by a scale k = (4/3)/aspect; the 2D layer is then squashed back by k around the draw-area centre as one piece so HUD/menus keep 4:3. Rules: full-width one-colour layers (fades, menu darkening) are NOT squashed (they must still cover everything); textured sprites taller than the screen get black side bars; sprites become two triangles with exact corners; polygons wider than the screen or leaving top/bottom are not squashed; menu/map backgrounds stay in the 4:3 area. Comment mentions the map screen background is two 240-tall sprites in a 224-tall area |
| **Frame interpolation** | `psx_gpu.cpp:1242-1585`, `interp_*` | VS (PAL) presents a new frame every 2 vblanks. Records the frame's primitives; on the swap (GP1 05h change) with a steady 2-vblank interval it builds an in-between frame (matching polygons by texture identity + best corner fit, moving the matches halfway, joining shared corners so no cracks, leaving sprites/2D/self-tex frames alone, skipping when any big upload/copy lands in the shown area or fewer than half the primitives match). Shown for one vblank, then the real frame |
| **Texture packs** | `psx_gpu.cpp:446-540`, `texture_replace.*` | Tracks CPU->VRAM uploads (hash of upload, hash of CLUT) so a primitive inside an intact upload can be replaced by a PNG; uploads are invalidated when overwritten by draws, fills or copies |
| **Depth buffer (experimental)** | `hr_software.cpp:419-428` | Per-pixel 1/z test for polygons with exact depth; reset on E3 |
| **Sprite UV grid** | `hr_software.cpp:548-605` | Sprites keep the native texel grid: texel index derived from `px/scale - rx`, never filtered |
| **Bilinear 3D filter / sharp variant** | `hr_software.cpp:498-529` | Transparent neighbours are excluded from the blend; the transparent decision follows the nearest texel |
| **D3D11 backend** | `d3d11_hr_backend.cpp:1-120` | Viewport spans -4096..12288 so polygons are never clipped (clipping would change which edge pixels are drawn); per-pixel integer texture fetch from a copy of VRAM in the shader; same fill rule; semi-trans via blend states; verified against the software backend by `tests/test_gpu_hr.cpp` on the WARP device |

---

## 3. Vagrant Story-specific patches, hooks and addresses

The port is notably **light on game-specific hooks**: nearly everything is generic hardware/BIOS
behaviour. Most "VS" behaviour is in the GPU hacks (section 2.4) and the items below.

| Address / identifier | What it is | What the port does | Why | Where |
|---|---|---|---|---|
| SYSTEM.CNF BOOT = `SLES_027.54` / `SLUS_010.40` (alt `SLPS_023.77`) | Resident core EXE, loaded at 0x80010000 per catalogue | Loaded by header; overlay catalogue entry marks it "ResidentCore" | Boot without BIOS | `psx_exe.cpp:103-106` |
| 0x80068800 | "Primary engine" overlay slot: `BATTLE.PRG` (field + battle engine), `TITLE.PRG` (title, intro, new game), `ENDING.PRG` | AOT table keyed by address + hash so each swapped-in overlay picks its own native code | Same slot reused | `psx_exe.cpp:107-118` |
| 0x800F9800 | `MAINMENU.PRG` (menu manager), `INITBTL.PRG` / `SCREFF2.PRG` (battle helpers / screen effects) | same | | `psx_exe.cpp:119-130` |
| 0x80102800 | `MENU0..MENUF.PRG` sub-menu slot (magic, inventory, status, map, workshop, save) | Hot-swapped; epoch invalidation on new load | Test hot-swaps MENU0->MENU7->unknown | `psx_exe.cpp:123-126`, `test_core.cpp:308-347` |
| 0x80060000-0x801E0000 | Window in which overlay JAL targets / candidate bases are accepted | Base solver range | | `psx_exe.cpp:163-179` |
| 0x8006D800-0x8006E400 | Window where BATTLE.PRG's camera code is searched | Free camera finds `lui v0,0x800F; addiu v1,v0,imm` pair and derives the camera struct address from it | Struct address differs between releases (0x800F19D0 vs 0x800F19C8 seen) | `free_camera.cpp:11-27` |
| 0x800F1800-0x800F1C00 | Allowed range of the camera struct | Validation | | `free_camera.cpp:18` |
| Camera struct: +0x00 yaw (4096 = full turn), +0x04 pitch (default about -384), +0x08 distance, +0x14 target yaw (L1/R1 steps), +0x1C active flag (1 in field), +0x2C pointer (0x80000000..0x80200000) | Field camera | Free camera writes yaw at +0 and +0x14 together; pitch clamped -704..-160; 2048 yaw units/s and 640 pitch units/s at full stick; only when active==1, pointer valid, distance 1..0x4000 | Right-stick camera | `free_camera.cpp:105-153`, `free_camera.hpp:9-24` |
| 0x800CA000-0x800CD000 | Window searched for "scene byte" setter functions | Finds two consecutive tiny setters (`lui; jr ra; sb a0,imm(v0)`) the second writing +0x1D further | The byte (EU 0x800EB9A7, US 0x800EB9AF) is 1 during cutscenes / full-screen menus; camera must not turn then | `free_camera.cpp:29-48`; setter addresses EU 0x800CB64C, US 0x800CB654 |
| 0x800EB000-0x800EC000 | Allowed range of the scene byte | Validation | | `free_camera.cpp:33` |
| Disc id `SLES-02754` | PAL disc volume id | Warn if no `.sbi` is loaded (LibCrypt) | New Game hangs on NOW LOADING without it | `vs_host.cpp:844-848` |
| LibCrypt / `.sbi` subchannel Q | PAL copy protection checks Q of a few sectors | `DiscImage::load_sbi` (types 1/2/3 records) and `GetlocP` returns the **previous valid sector's** Q when the current sector has an override | The drive drops Q frames with bad CRC and keeps the last valid position; passing the altered Q through yields a wrong key | `cdrom_iso.cpp:164-215`, `psx_cdrom.cpp:339-366` |
| COP0 debug regs ($3 BPC, $5 BDA, $9 BDAM) | LibCrypt state | **Preserved across IRQ return** (only SR/Cause/EPC restored) | CD callbacks in IRQ update them | `runtime.cpp:1239-1256` |
| SIO0 /ACK timing (1200-cycle delay, 100-cycle pulse) | VS pad driver | Pad ACK pulse delayed from TX write; driver clears IRQ7, waits for /ACK level (SIO_STAT bit 7) to be 0, then for IRQ7 | Without delay the driver deadlocks/misreads | `runtime.cpp:451-486, 264-265`, test `test_sio_pad_read_with_delayed_ack` |
| GetlocP after every data sector | VS CD loader re-seeks on mismatch | Report the sector most recently delivered (read_lba-1), not the next | Loader loops otherwise | `psx_cdrom.cpp:339-348` |
| BFRD (0x1F801803 bit 7) double requests | libcd / VS loader | BFRD 0->1 loads the newest sector into the host FIFO; writing 1 again is a no-op; 0 clears. Header-then-data DMA reads of one sector must not be replaced by a newer sector | | `psx_cdrom.cpp:90-107` |
| DMA3 IRQ toggled by byte writes to 0x1F8010F6/F7 | PsyQ StCdInterrupt/StartDMA3 during `.STR` streaming | Byte-granular DICR writes honoured (byte 2 = enables, byte 3 = acknowledge) | Intermediate STR sectors mask the DMA3 IRQ, the final one unmasks | `runtime.cpp:631-657`, test `test_dicr_byte_mmio_masking_and_ack` |
| MDEC DMA1 armed before DMA0 | PsyQ `DecDCTout` then `DecDCTin` | DMA1 arming is "asynchronous", completion after 1024 cycles raises IRQ3 | `DecDCToutCallback` chains strips | `runtime.cpp:822-875`, `tick_hardware :1087-1107` |
| DMA0 padding `0xFE00FE00` | MDEC input stream block padding to 32 words | Dropped; DMA0 stops feeding once the command finished and output exists | | `psx_mdec.cpp:143-146`, `runtime.cpp:857-866` |
| Texpage 0x...E2000318 | VS dialog balloons use a 64x64 texture window | Window logic must wrap u,v inside it | Test pins this | `test_core.cpp:897-935` |
| Colour 0xFFFFFF textured polygons | Rim light copy (see 2.4) | Special-cased in the upscaled layer | | `psx_gpu.cpp:899-915` |
| Self-textured 15bpp sprite shifted 2 rows | Cutscene trail effect | Special-cased in the upscaled layer; test uses 2-row shift | | `psx_gpu.cpp:410-433` |
| 0x80000000 | BREAK sentinel RA; interrupted threads never return there | | | `runtime.cpp:192-194` |
| 0x8000F780, 0x80000500 | Private stack and return address used when the HLE calls IRQ handlers | | | `runtime.cpp:976-978, 1152-1166` |
| 0x80180000-0x801F0000 | HLE `malloc` heap (bump allocator, 8-byte aligned) unless `InitHeap` (A0:39) | | | `runtime.cpp:131-133, 1466-1481` |
| 0x00006000 DCB, 0x6100 names, 0x6200 stub, 0x6300 FCBs; pointers at 0x140/0x144/0x150/0x154 | Kernel device/file tables (`tty`, `cdrom`, `bu`) | Built at reset so PsyQ libapi can find the "bu" memory-card device | libapi reports "no files" when it cannot find it | `runtime.cpp:1801-1836`, test `test_bios_memcard_file_calls` |
| Achievements: RAM 0..0x1FFFFF, scratchpad 0x200000..0x2003FF | RetroAchievements memory layout | Maps RA addresses to PS1 RAM | US disc only (SLUS-01040 set) | `tools/achievements.cpp:260-273` |
| Cheat codes (GameShark 80/30/D0-D3/E0-E3) | Per-release addresses supplied by user | Applied once per vblank on the real timeline | | `cheats.cpp:95-125` |
| Frame ~2485 PAL of opening movie | Rood Inverse emblem stands alone just before a violet burst | Android icon capture scans vblank 1800..4500 with no input and picks the calmest frame 0.5-0.9 s before the burst | Useful timeline for the intro: logo-to-FMV takes ~50 s of PAL time with no input | `sdl_host.cpp:784-833` |
| Headless auto-start | START pressed from vblank 350, 9 frames per second-ish (vb%60 in 10..18) | Gets past the title | Test harness | `vs_host.cpp:945-947` |

Not hooked anywhere (checked by search for addresses and names): no patch for logo skip, no patch
for balloons/text speed, no per-game GPU quirk table, no title/NOW-LOADING-specific code.

---

## 4. Other hardware

### 4.1 CD-ROM (`src/psx_cdrom.cpp`, `cdrom_iso.cpp`)

* Registers 0x1F801800-03 with the 4-index scheme. Status bits: PRMEMPT, PRMWRDY, RSLRRDY, DRQSTS.
  Parameter FIFO 16 bytes. Responses are queued with a per-response delay in CPU cycles and
  promoted when the previous IRQ flag has been acknowledged (`:143-169`).
* **Command timings** (cycles): INT3 acknowledge 800 for everything; completion INT2 for Standby/Init
  4000, Stop 4000, Pause 3000, SeekL/SeekP 3000, GetID 4000, ReadTOC 4000. Commands implemented:
  Nop(01), Setloc(02), ReadN(06)/ReadS(1B), Standby(07), Stop(08), Pause(09), Init(0A), Mute/Demute,
  Setfilter(0D), Setmode(0E), Getparam(0F), GetlocL(10), GetlocP(11), GetTN(13), GetTD(14),
  SeekL/SeekP(15/16), Test(19, sub 0x20 returns a BIOS-date style 4 bytes), GetID(1A),
  ReadTOC(1E). Unknown commands just ACK. **GetID always answers a licensed-disc "SCEE" id** (not region
  aware). CDDA/Play are not implemented. Seeks are **instantaneous** (position applied at ReadN).
* **Read cadence** (`:186-232`): for normal data reads, one sector every **24000 cycles at 1x /
  12000 at 2x** (about 19x/38x real speed), *but* only after the host FIFO has been taken
  (BFRD) for the previous sector; otherwise (or when XA streaming bit 0x40 of mode is on) it uses
  the **real period** 451,584 (1x) / 225,792 (2x) cycles. This is what makes "NOW LOADING" quick while
  FMV and XA audio stay at the real rate. A new data sector sets INT1 with the stat byte; XA audio
  sectors (subheader submode 0x44 set: audio+real-time) are routed straight to the SPU
  and **do not raise INT1**.
* Setmode: bit 5 (0x20) = deliver 2340-byte whole sectors starting after sync, else 2048 user bytes
  (offset 24 for Mode 2, 16 for Mode 1); bit 3 = XA filter on (file/channel from Setfilter),
  bit 6 = XA ADPCM enable, bit 7 = double speed. Mute flag suppresses XA pushes.
* `DiscImage` (`cdrom_iso.cpp`): auto-detects `.cue`/`.bin` Mode 2 XA 2352, Mode 1 2352, or 2048-byte
  `.iso` by probing LBA 16; picks up `<name>.sbi` next to the cue/bin; ISO9660 walk with
  CD-XA system-use detection (`is_xa_str`, Form 2 attribute bit 0x1000). Cooked 2048 images get a
  synthesized sync + header so raw reads work.

### 4.2 MDEC and FMV (`src/psx_mdec.cpp`, `runtime.cpp:822-875`)

* Whole-command model: command 1 collects all parameter words, then decodes **everything at once** into
  an output FIFO (no per-block timing). Supports 4-bit/8-bit mono and 15/24-bit colour; set/clear mask
  bit 15 on 15-bit; signed output flag; IQ tables (cmds 2) and scale table (cmd 3). Default tables
  are the standard ones. IDCT is a straight separable 8x8 in 64-bit fixed point
  (`>>32` with rounding), result clamped -128..127. YUV->RGB uses fixed coefficients 359/88/183/454
  with `>>8` and +128 rounding. DC-only blocks (q scale 0) use `dc*2`. Status register returns
  0x80040000 after reset (test pin).
* DMA0 feeds words; trailing alignment padding words (0xFE00FE00) are ignored. DMA1 output is armed
  asynchronously; when output is available it copies the requested block count in one go, then
  a 1024-cycle "busy" completes it and raises DICR bit 25 / IRQ3 so `DecDCToutCallback` can chain strips.
* 24-bit frames are written by the game's own code into VRAM through LoadImage (DMA2/GP0 A0h) with
  X in "16-bit units" (the 24-bit display reads byte triplets, see 2.3).
* **FMV speed** is therefore driven only by (a) the CD read cadence (real period while streaming:
  75 or 150 sectors/s), (b) the game's own VSync waits, (c) the host throttle (50/60 Hz).
  There is no frame-skip logic and no extra throttling for movies. Fast-forward = hold Tab (or rely
  on START: **the game itself aborts the intro movie on START**, the port adds nothing).

### 4.3 SPU and sound driver (`src/psx_spu.cpp`)

* 24 voices, 512 KB RAM, 44.1 kHz mix at one sample per 768 CPU cycles. Sony 4-bit ADPCM with the
  five standard filters; `shift > 12` treated as 9; ADSR (attack with linear/exponential, decay
  to sustain level, sustain increase/decrease, release) uses a simplified tick model
  (`step_adsr :394-473`), not the exact hardware counter table. Volume registers: fixed mode =
  `reg<<1`; **sweep mode is approximated** as the low 7 bits << 8 (`decode_vol_reg :80-88`).
  Pitch step capped at 0x4000. Loop flags: bit 2 latches repeat address, bit 0 = loop end sets ENDX
  and jumps to repeat, one-shot without bit 1 mutes the voice at once.
* Linear interpolation of 4-sample window; optional Catmull-Rom (`--cubic`).
* **IRQ9** (SPUCNT bit 6 and an address compare at 16-byte granularity) is raised for voice block
  fetches and DMA/manual writes; disabling bit 6 or the master enable acknowledges it. Delivered as
  I_STAT bit 9 and kernel event 0xF0000009.
* **Reverb** (`reverb_step :600-651`): runs at 22.05 kHz (every second output sample, inputs
  averaged), standard formula with same/different-side reflections, four comb taps and two
  all-pass stages over a work area from mBASE to the end of SPU RAM; write only when SPUCNT bit 7
  (reverb master enable) is on; per-voice enable bits from EON registers; `--reverb 0` disables.
  Stated rationale: VS uses it heavily for rooms and dungeons.
* CD/XA audio: `push_cd_audio_sector_xa` decodes 18 sound groups x 8 units for 4-bit stereo or mono
  XA, keeps filter history per channel, resamples 37.8 kHz (x7/6) or 18.9 kHz (x7/3) to 44.1 kHz
  with linear interpolation, and queues into a FIFO that is cleared if it exceeds 8 s. 8-bit XA is
  ignored ("VS uses standard 4-bit XA"). Mixed in only when SPUCNT bit 0 is set, with CD volume
  registers (1F801DB0/B2); routed to reverb when SPUCNT bit 2 is set.
* **Sound driver clocking**: the PSX-side sound driver is clocked by the **root-counter
  events/IRQs** (section 1.2) and by `VSync` callbacks; the port only provides faithful counter,
  IRQ and event behaviour. The "sound driver ticks (root-counter events)" feature in our own repo
  has no special counterpart in vsport.
* Output: host pulls `pop_samples`; WASAPI queue target ~40-50 ms with auto-grow when it runs dry,
  and the SPU queue is trimmed to ~2 frames if it grows (fast-forward); WinMM fallback.

### 4.4 GTE (`src/gte.cpp`)

Fixed-point model with FLAG bits; RTPS/RTPT use a Newton-less divide `min(0x1FFFF,(H<<17)/SZ3+1>>1)`
with overflow flag when `SZ3 <= H/2`; stores each exact point to the PGXP cache; NCLIP, AVSZ3/4,
lighting commands. `set_widescreen_scale` scales projected X only.

### 4.5 Pad, memory card, input

* **SIO0 pad** (`runtime.cpp:488-600`): full-duplex byte state machine for port 1 only (slot 2
  shifts 0xFF with no ACK). Digital pad: command 0x42, ID 0x41, ready marker 0x5A, 2 data bytes;
  sticks always centred (0x80) when reported; **no analog stick input is ever passed**. Optional
  DualShock mode (enabled for vibration): config enter/exit 0x43, analog switch 0x44, status 0x45/46/47,
  0x4C, motor map 0x4D; motors reported through `pad_motor_small/large`. A digital pad answers
  only 0x42; unknown commands abort the sequence.
* **Memory card via BIOS HLE** (`bios_card_call`, `bios_file_call`, `runtime.cpp:1726-1989`): `_card_info`,
  `_card_load`, `_card_read/write` (sector 128 B), `InitCard/StartCard/StopCard`, `_new_card`,
  `_card_chan/status/wait`, and the file API (`open` with FCREAT, `read`, `write`, `lseek`, `close`,
  `format`, `firstfile/nextfile`, `rename`, `erase`) on `bu00:`/`bu10:`. Complete **immediately**, reporting
  through kernel events HwCARD 0xF0000011 / SwCARD 0xF4000001 with EvSpIOE (0x4) or timeout (0x100)
  if no card inserted. Image format = standard 128 KB `.mcr`; written to disk 0.5 s after the last
  write and on exit (`memcard.cpp`).
* Input mapping tests: XInput, DirectInput POV hat, DS4 button order, user remap table
  (`pad_mapping.hpp`, test `test_gamepad_mapping`).

---

## 5. Bugs fixed, as pinned by the tests

`tests/test_core.cpp` (all run on the CPU model, no disc needed) and `tests/test_gpu_hr.cpp`
(random primitive streams drawn by the software HR backend vs Direct3D 11 on WARP, <=15 differing
pixels allowed with tolerance 4 per channel).

| Test (file:line) | Behaviour it pins |
|---|---|
| `test_address_mapping_and_scratchpad` (`test_core:37`) | KSEG0/KSEG1 masking, scratchpad at 0x1F800000 |
| `test_unaligned_lwl_lwr_swl_swr` (`:54`) | Exact unaligned load/store merge semantics |
| `test_gte_rtps_widescreen_and_nclip` (`:97`) | RTPS projection exact; widescreen scale 0.75 gives SX 190 from 200; NCLIP determinant; LZCR |
| `test_gpu_otc_and_dma_linked_list` (`:143`) | OTC writes previous pointers and 0x00FFFFFF tail; linked-list DMA draws a rect |
| `test_lifter_labeled_delay_slot_runs_once` (`:222`) | A delay slot that is also a branch target must execute once |
| `test_vs_overlay_catalog` (`:260`) | Slot bases 0x80068800 / 0x800F9800 / 0x80102800; base solver from JAL/prologue |
| `test_submenu_overlay_signature_switching` (`:308`) | MENU0 -> MENU7 -> unknown overlay in one slot dispatches the right native function or the interpreter |
| `test_spu_dma4_adpcm_and_adsr` (`:349`) | DMA4 upload, KON clears ENDX bit, loop-end sets it after 28 samples, non-zero PCM |
| `test_mdec_dma0_dma1_rgb24_and_rgb15` (`:402`) | Reset status 0x80040000; DMA1 armed before DMA0; 24-bit block ~gray 188; DMA1 completion raises IRQ3 and clears busy; 15-bit with STP bit |
| `test_dicr_byte_mmio_masking_and_ack` (`:463`) | `sb` to DICR+2 masks DMA3 IRQ for non-final STR sectors; final sector unmask fires IRQ3; `sb` to DICR+3 clears flag and master bit |
| `test_gpu_upscaled_queue_sees_old_textures` (`:496`) | Queued HR draw uses the texture as it was when the command arrived; 8-bit dark precision kept but black stays black |
| `test_gpu_upscaled_constant_uv_has_no_holes` (`:547`) | Triangles with identical UVs have no transparent-neighbour holes |
| `test_gpu_rim_light_modes` (`:580`) | Soft/Sharp/Off rim light behaviour, native picture unchanged |
| `test_gpu_exact_vertex_positions` (`:630`) | Exact vertex cache semantics (rounding check, staleness) |
| `test_gpu_perspective_textures` (`:661`) | Affine samples u~100 halfway; perspective u~40; native unchanged |
| `test_save_state_round_trip` (`:703`) | State restore of RAM/CPU/VRAM; damaged state leaves machine untouched |
| `test_cheat_codes` (`:737`) | Code types and conditions |
| `test_free_camera` (`:771`) | Camera only written with engine code present and active flag; two release layouts; scene flag blocks it |
| `test_gpu_display_off_is_black` (`:822`) | GP1(03h) off -> black picture; display is off after reset |
| `test_gpu_mask_bit_and_self_texturing_sprite` (`:846`) | E6 set/check mask in native and upscaled; self-texturing sprite repeats rows and HR matches native |
| `test_gpu_texture_window_and_fill_rule` (`:899`) | Texture window wraps u=72 to u=8 with mask 0x18; quads cover exactly 16 px (no right/bottom overlap) |
| `test_vblank_period_follows_video_mode` (`:938`) | PAL 677,376 vs NTSC 564,480 cycles chosen by GP1(08h) |
| `test_sio_pad_read_with_delayed_ack` (`:957`) | Delayed ACK sequence, last byte has no ACK, button word returned |
| `test_sbi_subchannel_overrides` (`:989`) | `.sbi` record types 1/2/3 and fall-back to regular Q |
| `test_memcard_filesystem`, `test_bios_memcard_file_calls` (`:1031, 1076`) | Card image format and file calls through BIOS vector, kernel device table lookup |
| `test_gamepad_mapping` (`:1135`) | Button mapping tables |
| `test_gpu_hr.cpp` scenes | edge fill rule over six triangles in both vertex orders incl. polygons reaching outside the picture (D3D11 must not clip), random opaque/semi-trans/masked/texture-window primitives, perspective, self-texturing, texture dump/replace round trip, frame interpolation placing a triangle exactly halfway (x=60) |

Other comments inside source files that record bugs: GPUSTAT bit 31 toggle (hang prevention),
CD BFRD semantics (`psx_cdrom.cpp:90-107`), GetlocP last-valid-Q (`:339`), IRQ return keeps COP0
debug registers (`runtime.cpp:1239-1256`), pad ACK ordering (`:451-459`), `call_function` return
check uses SP (`:2130-2134`), a lone-call "jr into own function" resume (`:2093`), hr_software
double-precision note (`:446-449`), D3D viewport -4096..12288 note (`d3d11_hr_backend.cpp:65-69`),
Fill ignoring mask, texture upload tracking skipping wrapped writes (`psx_gpu.cpp:485-489`).

---

## 6. Debug and dev tooling

| Tool | Where | Details |
|---|---|---|
| Console log | stdout/stderr; windowed build writes `VagrantStory.log` next to the exe with elapsed seconds (`host_log`, `vs_host.cpp:167-196`) | Start/shutdown steps, adapters, speed line every 10 s (frames/s vs target, Tab state), right-stick camera diagnostics, state saves/loads, settings, achievements; 8 s exit watchdog kills a hung process |
| CD command log | `PsxCdrom::debug_log` first 40 commands (`psx_cdrom.cpp:236-242`); printed at the end of headless runs |
| BIOS TTY capture | `tty_output()` collects printf/puts/putchar and writes to 0x1F802023/80 (`runtime.cpp:659-663, 1482-1496`); printed by headless runs |
| Crash trace | 64-entry rings of recent interpreter PCs and calls (`g_trace_ring`, `g_call_ring`), dumped by `dump_halt_trace()` plus register file and stack words when the CPU halts (unknown opcode / BREAK) |
| RAM write watch | Build with `VSPORT_RESEARCH`: env `VSPORT_WATCH=lo-hi` (hex) logs every CPU write in a range with PC/RA to `VSPORT_WATCH_FILE` (interpreter only) (`runtime.cpp:43-72`) |
| Native bisect | env `VS_AOT_DENY=lo-hi`, and `--no-aot` flag |
| Debug picture env | `VSPORT_SHOW_FLAT=1` paints 2D primitives magenta in the upscaled picture; `VSPORT_COVER_DEBUG` |
| Headless mode | `--headless --cycles N` with `--press BTN@VBLANK[:FRAMES],...` (buttons SELECT START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE, plus RS_LEFT/RIGHT/UP/DOWN); default hold 8 frames; `--auto-start`; `--until-vblank N`; `--break-every N` (stress the unwind path) |
| Dumps | `--dump-vram`, `--dump-display`, `--dump-series DIR N` (every N frames, optionally from a frame), `--dump-ram`, `--dump-wav` (whole headless run), `--window-dump FILE N`, `--dump-interp`, `--dump-wav`, F12 saves `vram_snapshot.ppm`, F2 shows the full VRAM live |
| Perf | `--perf` prints speed every 250 vblanks and primitive count |
| Save states | `--save-state FILE N` / `--load-state FILE`; in-game F5 save, F7 load, F6 slot 1-5, autosave on exit (slot 0 "continue"), hold F8 rewind (a snapshot every 50 vblanks, 30 kept, ~110 MB); format magic "VSST" version 2 includes RAM, scratchpad, CPU, GTE, GPU (VRAM, FIFO, state), SPU, CD, MDEC, pad, timers; excludes memory cards and host-only upscaled picture. `load_state_fast` + `runahead_snapshot` provide run-ahead (1-3 frames; re-runs hardware N times) |
| Input record/replay | **Not present.** Only the scripted `--press` list and the save states |
| Skip logos / intro / boot to title | **No dedicated option.** The README says the game skips its intro FMV on START by itself. The only automation is `--auto-start` (headless) and `--press`. A separate "cover capture" run simply plays the opening with no input to measure its length (about 2485 PAL vblanks to the emblem). `--load-state` of a saved state is the practical way to skip to a point |
| Inspectors | `vs_inspect` (disc list, extract, disassemble core or `.PRG` at an address), `vs_recomp` (single file or full-disc recompile, `--base`, `--max-funcs`), `--self-demo` (GTE/OT/DMA test scene), `--test-d3d11` |
| Settings | `VagrantStory.ini`; `--settings-dump`; shift-at-start reopens the launcher |
| Cheats | `--cheats FILE` (GameShark 80/30/D0-D3/E0-E3) |

---

## 7. Specific visual / UI topics: what vsport does about them

| Topic | What the code does (or does not) |
|---|---|
| **Speech / dialogue balloons, text boxes** | No special code. The only fact recorded is that balloons set a 64x64 texture window (E2 with mask 0x18 on both axes, i.e. word 0xE2000318) and depend on `sample_texture`-style per-texel window wrapping. Implication for us: implement the window as `(u & ~(mask*8)) | ((off & mask)*8)` for **polygons and rectangles**, including inside the CLUT/4bpp lookup path (vsport applies it before the 4/8/15bpp decode) |
| **Fades between logo screens** | No logo-specific handling. Fades are ordinary untextured flat semi-trans (or colour-modulated) full-screen primitives; vsport's only comment is that a one-colour layer as wide as the screen (fade or menu darkening) must keep covering the whole screen. So fades work because semi-transparency modes and 8-bit/5-bit quantisation are correct (see 2.2 blend table, modes 0-3, truncating `>>3`) |
| **Opening FMV speed** | No FMV-specific code. Speed comes from CD real-time cadence while the XA/streaming bit (mode 0x40) is on (451,584 cycles/sector at 1x, 225,792 at 2x), MDEC decode being instant, MDEC DMA1 completion IRQ after 1024 cycles, and the host pacing VBlank to 50/60 Hz. 24-bit display mode (GP1 08h bit 4) shows the decoded RGB888. The display is switched off (GP1 03h) while the game reshuffles VRAM before the movie |
| **Red gradient / background geometry** | Not named anywhere. Relevant general rules: Gouraud interpolation done with exact barycentric/area ratios (native: integer divide, truncation; HR: double precision relative to vertex 2); untextured colours truncate to 5 bits; "void" polygons with one repeated UV must sample that exact texel (opaque vs transparent texel 0x0000); very dark colours collapse to black on 15-bit; no dither is applied (so banding in dark gradients is expected, unlike hardware dither if enabled by E1 bit 9). The vsport native path **never dithers**, so if our gradient looks different from DuckStation that is why |
| **NOW LOADING speed** | Data-sector reads run at 24,000 cycles (1x) / 12,000 (2x) per sector (~19x/~38x real) instead of the real 451,584/225,792; seeks cost nothing; CD acks 800 cycles. Plus `--overclock` speeds up CPU-bound decompression. The PAL disc hangs here without the `.sbi` (LibCrypt) |
| **Intro skip** | Not implemented; relies on the game's own START handling and on `--press`/`--auto-start` for tests |

---

## 8. What vsport does NOT do (do not assume it solved these)

* No line drawing (GP0 40h-5Fh); no dithering; no E1 bit 9/10/11 effects; no sprite flip; no GP1(06h);
  no per-field interlace; no GPU busy/DMA timing (always ready); GPU reset clears VRAM.
* Textured triangle UVs are barycentric with integer truncation rather than hardware's fixed-point
  edge stepping; sub-pixel differences with real hardware are possible. Texels use plain 5-bit << 3 in
  native VRAM (not 8-bit expansion) so native colours differ from the HR layer by design.
* CD: seeks instant, GetID fixed to SCEE, no CDDA, no Pause timing nuance, sector reads far faster
  than hardware except while streaming; XA 8-bit unsupported; XA mixed even when game muted via
  CdlMute? (mute only stops push, `psx_cdrom.cpp:210`).
* SPU: ADSR tick model and sweep volumes simplified; no noise/FM/pitch-mod; reverb only at write enable.
* MDEC: whole-command decode, no per-block latency; 24-bit/16-bit DMA word counts assumed correct.
* Timers: dot clock source not modelled for counter 0 (always sysclk); HBlank fixed 2160 cycles.
* Pad: digital only for game; analog sticks reported centred.
* SIO0 memory card is not emulated at wire level; only the BIOS file/card HLE path (works because VS
  saves through libcard/libapi). If our recompiler exposes raw SIO memory-card access it is not covered.
* No input record/replay and no "skip logos" switch to borrow.
