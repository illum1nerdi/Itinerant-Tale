# Hardware renderer, internal resolution and widescreen: design

This note is the design pass for three ROADMAP items: "Hardware renderer" (3a internal resolution, 3b texture filtering and the dither toggle), "Widescreen (16:9 / 21:9)" with its "4:3 cutscenes" toggle, and "Title screen and other 2D screens in widescreen". It sets the architecture and the order of work in small increments, each with a "done when".

**Hard rule:** the picture is never stretched (see the never-stretch decision). Widescreen widens the camera frustum. Anything that can't be widened yet is pillarboxed.

## What we have today

- **Software GPU** (`ps1recomp/ps1Runtime/src/gpu/gpu.cpp`): it interprets GP0/GP1 and rasterizes into a 1024×512 15-bit `vram_`. At VBlank, `snapshotDisplayBuffer()` copies VRAM plus the display state under `displayMutex_`.
- **Presenters:** OpenGL (`renderer_opengl.cpp`) and Vulkan (`presenter_vulkan.cpp`). Both upload the snapshot, or a composed RGB888 picture for 24-bit, true colour, OSD or host menus. Both place it with `layoutPicture()` (`display_layout.h`: Integer or Fit, always 4:3, never stretched) and run the shared screen-filter GLSL.
- **`gpu::hostScreen()`:** a host-drawn RGB picture that replaces the game's picture (menus). It is scaled and filtered like the game.
- **True colour (`setTrueColor`)** is a precedent for the design below.
  - A parallel per-pixel buffer keeps the 8-bit colour, tagged with the VRAM word it was drawn as.
  - The display uses that colour only while the tag still equals the VRAM word.
  - VRAM stays the 15-bit truth.

### What constrains a HW renderer (docs/notes/framebuffer-effects.md)

- **Framebuffer-as-texture:** three effects texture from 15-bit pages of the framebuffer.
  - The MAP fade redraws the previous frame.
  - The cutscene glow draws an offscreen 320×224 buffer at (704,256) as 32×32 sprites.
  - The COMMAND-menu crossfade samples the display buffers.
  - All three depend on the E6 mask bit.
- **VRAM→VRAM copies:** a 2×1 no-op every frame, texture-animation strips, and UI pieces from (640,256).
- **CPU→VRAM uploads** happen all the time (textures, CLUTs, MDEC frames). VRAM→CPU reads are rare but exist.
- **Fills** happen at loads.
- **Dither** is on for most 3D. **Texture window** is 64×64 tiles in fight rooms. **Lines** go up to ~16k a frame on some field rooms.

Any design that moves pixels off the CPU must therefore either keep a correct 1x VRAM for all of these, or reproduce each of them at high resolution, which is what DuckStation and Beetle HW do. DuckStation's licence (CC BY-NC-ND) allows ideas only; Beetle is GPL-2.0, ideas only unless a file says "or later".

How the emulators do it, as ideas:
- **Beetle HW** (GL/Vulkan) keeps a scaled VRAM texture plus a 1x copy. Uploads go to both. Copies are done at scale. Readbacks downsample the scaled VRAM. Primitives draw as GPU triangles at scale.
- **DuckStation** keeps one scaled VRAM render target. It tracks dirty rectangles: when a draw samples a texture page the CPU has written, it refreshes it. VRAM→CPU readbacks are downsampled on demand. Its widescreen hack is host-side: it scales GTE projection X, and culling is game-specific.
- **vagrantstory_recomp** (all rights reserved, ideas only) does native-wide rendering with a 4:3 HUD.

## Recommended architecture: hybrid, 1x VRAM authoritative

Keep the software GPU as the **source of truth at 1x**: every GP0 command still runs on `vram_` exactly as today. Next to it, keep a **display-only high-resolution shadow** that only polygons draw into.

- **Shadow buffer:** VRAM-shaped, N× in each axis (N = 2..4; at 4x that is 32 MB of 16-bit words).
- **Per-1x-pixel tag:** the VRAM word that pixel's N×N block belongs to. A block is shown only while its tag equals the live VRAM word.
- **Polygons** (flat, Gouraud, textured, Gouraud-textured) run a shadow pass first, then their normal 1x pass.
  - The shadow pass rasterizes the same triangle with vertices ×N, samples textures from 1x VRAM, and blends against the shadow.
  - A stale block (tag ≠ word) is first filled with its 1x pixel, so a polygon edge drawn into it keeps what was under it.
  - The 1x pass then re-tags the pixels it writes.
  - The lattice samples (N·x, N·y) see exactly the 1x pixel's edge functions, so both passes cover the same pixels. UV and colour can differ since 2026-12-31: 1x uses the console's rounding (nearest texel, nearest colour step), the display-only passes interpolate exactly and cut down. So a texel boundary can sit half a texel apart, and Gouraud colours one 15-bit step (more where blended layers stack).
  - Because of that, 1x may draw a pixel whose samples are all transparent texels, or the reverse. The shadow pass therefore makes every block it covers current, transparent samples included; otherwise the 1x re-tag would revive a stale block.
- **Everything else** (sprites, lines, fills, uploads, copies) writes 1x only. Its plot drops the block back to the 1x pixel. That is always correct, and simply not sharper.
- **Display:** at VBlank, the display area is composed from the shadow (valid blocks) or VRAM (others) into an N× RGB888 picture.

This gets the visible win (sharp 3D edges and finer texture sampling on polygons) with **zero risk to game-visible state**. Readbacks, copies, the framebuffer-textured effects and the mask bit all keep working exactly as today, because they all read 1x VRAM.

**What it doesn't do:**
- Framebuffer-textured effects (MAP fade, glow, menu crossfade) are sampled from 1x VRAM, so they show 1x pixels, as sprites always do.
- It costs CPU: (1+N²)× the polygon fill work.

The second limit is why the GPU-side replay comes later (increment 4). Its design is the same, with the shadow buffer becoming a GPU render target:
- **Primitive stream:** the software GPU emits a stream of already-clipped primitives (vertices, UV, colour, tpage/CLUT, blend, mask, dither, draw area).
- **Replay:** the presenter replays the stream as triangles into an N× render target in Vulkan (GL as the fallback).
- **Coherence:** the tag test moves into a "1x-dirty" mask texture that the CPU uploads per frame, made from the plot paths that drop blocks.
- The CPU keeps rasterizing 1x for the truth. That is cheap at 320×224, and this port is already CPU-bound only in places.

### As built (increment 4, 2026-12-11; widescreen and on by default 2026-12-18)

On by default since 2026-12-18 (user decision: the CPU draws only when the player picks it). Settings > Video "Renderer" GPU / CPU (`[display] renderer = "gpu" | "cpu"`, live), or `PS1_GPU_REPLAY=0|1`, switches it. It moves the N× pass to the presenter's GPU, on OpenGL, GLES and Vulkan. 1x VRAM stays on the CPU exactly as before; only the display-only high-res copy moves. Code: `include/runtime/gpu/hr_gpu.h`, `src/gpu/hr_gpu.cpp` (recording), `shaders/hr_replay.glsl` (shader code shared by both back ends), `src/gpu/hr_replay_gl.cpp` (OpenGL 3.3 / GLES 3.0), `src/gpu/hr_replay_vk.cpp` with `shaders/hr_*.vert/frag` (Vulkan 1.0).

- **Tags stay on the CPU.** `grTriangle` runs the same setup and edge rule as `rasterShadow`, but only marks which 1x pixels the polygon covers (the tag pass, no colour work). Blocks it has to start from the 1x word are recorded as "block fills" (index, word).
- **Recording:** one 72-byte record per triangle (1/16-sample corners, UV, colours, tpage/CLUT, window, mode, 1/z). Texture and CLUT areas are sent as 16×16 VRAM tiles, only when dirty (`plot()` and `forgetHiRes()` mark tiles). Records go into segments; a segment's block fills are done before its triangles, and a new segment starts when a block that needs a fill was already drawn in the current one. Every VBlank snapshot seals the queue (also when it shows no replayed frame: widescreen, 1x modes, FMV), and the presenter drains it up to that frame.
- **Replay:** each triangle is one instance of 6 vertices (the triangle grown by a sample, or its bounding box for slivers). The fragment shader recomputes the CPU's integer edge functions, so coverage, UV and Gouraud colour match the CPU pass exactly. Blend modes 0, 1 and 3 use (ONE, SRC_ALPHA) with a per-texel alpha; mode 2 uses reverse subtract (two passes when textured). Display compose is a shader too: a 1x pixel shows the N× samples when its tag matches the VRAM word, else the 1x word.
- **Presenters:** the composed picture never leaves the GPU unless the CPU needs it: the OSD, shots (`PS1_SHOT_*`), `capture()`, and on Vulkan the beam simulation's previous picture. Then it is read back (one stall).
- **Restarts:** a presenter that falls more than 96 MB behind, loses its context or is made again makes the game thread start over (all tags stale, all tiles sent again). Frames sealed in between show 1x.
- **Falls back to the CPU pass** when a texture pack or texture dump, model pack, tag overlay, PGXP probe or true colour is on, and at 1x.
- **Widescreen (2026-12-18).** The wide buffers (`WideSlot`) are bands of one RGBA8 image on the GPU, the atlas ((428 N) × (4 × 256 N) at 16:9); its alpha holds bit 15. No blocks or tags there: every wide draw is recorded in order, in a list of its own (`Segment::wide`) so runs of draws into one image stay together, which matters on phones. `Op::epoch` ties it to the texture uploads. Sprites, fills, line runs and uploads are "rectangle" records; a framebuffer effect samples a copy of its source slot (`Op::Copy`), made once while that slot isn't drawn into. Untextured blends and draws with the mask bit get a second, alpha-only pass.
- **In widescreen the 4:3-shaped N× picture is not drawn** (either renderer) for a buffer that is shown wide: nobody sees it. The polygons before the first 3D one go by the buffer's last frame (`WideSlot::wasWide`).
- **Switching** renderer, scale or aspect, and an overflow, drops the wide pictures. The display then keeps its last picture until the game draws that buffer again (`WideSlot::hold`, at most 20 VBlanks).
- **Downsample** is done in the compose shader.
- **Known differences:** stacked semi-transparent layers are not quantized to 5 bits between blends on the GPU (the target keeps 8 bits), so where several overlap the result can be up to 2 steps (16/255) off. In the random test (every kind of polygon, a third semi-transparent, heavy overlap) that is 0.03-0.8% of samples. The mask-check bit is not tested on the GPU (counted in the `[hr-gpu]` log line every 600 VBlanks). A draw area past VRAM row 511 does not wrap on the GPU (rare). A wide buffer copied onto itself with an offset reads the picture from before the copy; the CPU reads pixels it just wrote.
- **Tested headless** (`-DPS1_HR_GPU_TEST=ON`, `tools/hr_gpu_test.cpp`; Mesa llvmpipe and lavapipe): random GP0 streams at 2x/3x/4x without semi-transparency match the CPU pass exactly on GL, GLES and Vulkan (81 runs), Vulkan validation and sync validation clean; with semi-transparency the three back ends give identical pictures. `hr_gpu_test_vk --present 1|2` (under `xvfb-run`) goes through `PresenterVulkan`. Game-thread time at 4x, 3000 polygons: 1x alone 8-10 ms, CPU pass 54-85 ms, GPU recording 15-18 ms (cloud container, not a game measurement).
- **Tested on Windows** (the same option there builds `hr_gpu_test_gl` with a hidden SDL window and `hr_gpu_test_vk`; GeForce RTX 5080): `--wide 428` and `--wide 568 --down` streams without semi-transparency match the CPU exactly on GL and Vulkan, sprites, lines, framebuffer copies, uploads and the mask bit included.
- **Timing, PC (2x, 16:9, real game):** Wine Cellar flat out 3.6x real time on the CPU, 15.7x on the GPU; in a fight the game thread's drawing is 6.4 ms per VBlank on the CPU, 1.1 ms on the GPU.

### Why not a full HW renderer with VRAM sync

DuckStation-style "the GPU owns VRAM" needs readback downsampling and dirty-rectangle tracking for texture pages written by the CPU or by render-to-texture. It also needs bit-exact mask, dither and blend in shaders. And every framebuffer-feedback effect becomes a sync point. All of that risk sits on game logic that currently works (45/45 regress). The hybrid gets the same picture for 3D with none of the risk. A later option, only if profiling demands it: move the 1x truth to the GPU as well. Nothing in the hybrid blocks that.

### Internal resolution (3a), step by step

1. **Shadow raster on the CPU** (done, increment 1): `PS1_INTERNAL_RES=2..4`, filmstrip only.
2. **Presenters take an N× picture** (done, increment 2): the layout uses the logical size, the texture region uses N×.
   - `layoutPicture()` keeps using the 1x display size (so Integer scaling picks the same window rectangle). The shader samples an N× texture over it.
   - Sharp-bilinear and the filters must use the logical pixel size for scanlines and CRT. Otherwise a 4x picture gets 4× the scanlines.
   - As built: the VBlank snapshot copies the display area's shadow samples, tags and words into a `HiResFrame` (a memcpy per row, before taking the display lock; the lock only swaps a `shared_ptr`). The presenter composes it to RGB888 on its own thread (`composePresentSnapshot`), paints the OSD at that scale, and uploads it.
   - Shaders get `uRes` (texels per PS1 pixel). `srcLinear` takes PS1-pixel coordinates and samples the N× texture; sharp-bilinear runs on the N× grid. Scanlines, CRT beam lines and mask, LCD cells and the video signal still go by `uSrcSize` (logical); `srcFetch` returns the bilinear sample at a PS1 pixel's centre (the box average at 2x), so CRT, LCD and the signal pass see a supersampled 1x picture.
   - Falls back to the 1x picture: host menus (Settings, First Boot, debug menu replace the picture at 320×240 as before), true colour (it wins), 24-bit (MDEC), blanked or switched-off displays, 480-line interlaced modes, and any mode whose N× picture would exceed 2048×1024 (512/640-wide modes at high N). A display-mode change between the shadow copy and the snapshot drops the frame for that VBlank.
   - Settings → Video "Internal resolution: 1x–4x" (`[display] internal_resolution`, default 1), applied on the next start; `PS1_INTERNAL_RES` overrides it.
   - Cost, Wine Cellar battle mode, 8-core baseline (`PS1_PRESENT_TIMING=1`): see the table under "Risks and what to measure".
3. **Settings:** "Internal resolution: 1x / 2x / 3x / 4x" (done, live; "Auto (match window)" is not built). Runtime switch: reallocate on the game thread at a GP0 boundary, as `syncTrueColor` does.
   - **As built (increment 3, 2026-12-09):** the Settings row calls `GPU::requestInternalRes(n)` (any thread). The game thread applies it at its next GP0 word (`applyInternalRes`, next to `syncTrueColor`), so it lands between primitives. `setInternalRes` now keeps what was drawn: every block whose tag is current is resampled (nearest) to the new scale, the rest shows its VRAM word; going to 1x frees the shadow. VRAM is never touched. The wide slots keep their pictures, resampled (nearest) to the new scale, so the wide picture on screen stays wide (checkpoint `internal-res-live-16x9`); the shown wide frame is not dropped.
   - **Thread safety:** the VBlank thread's snapshot reads the shadow buffers and wide slots. `hrSnapBusy_` is a counter and snapshots take turns (`snapMutex_`: the VBlank thread's and `loadState`'s share the spare frame); a store/load handshake with `hrSwitching_` (seq_cst) keeps them out while the buffers are swapped. A refused snapshot shows the plain 1x picture (microseconds), or in widescreen is skipped so the last wide frame stays. `loadState` applies a pending switch first. `internalRes()` reads an atomic mirror (`hrScalePub_`); the game thread uses its own `hrScale_`.
   - **Presenters:** frames carry their own scale (`HiResFrame::n`), so GL needed no change (its N x texture is already allocated at the largest size on first use). Vulkan now always sizes its source image and staging buffer for the largest N x picture (2304x1024) instead of only when started above 1x; the 1x paths already pass the texture size in their push constants.
   - While the Settings menu is open the game is paused, so the switch lands on the first GP0 word after the menu closes.
   - **Supersampling (downsample), 2026-12-10 (user ask):** Settings > Video "Supersampling: Off / On", right under Internal resolution (`[display] downsample = true|false`, default off; `PS1_DOWNSAMPLE=0/1` overrides it; live; greyed at 1x). On: the presenter composes the N x picture as usual, then box-averages it back to the logical size (`downsampleRgb`, vram_dump.h: the rounded mean of each n x n block) and shows it as a 1x picture, as DuckStation's "downsample" mode does. Polygon edges come out anti-aliased while the pixels keep the PS1's size; 2D sprites and text drawn at N x are flat blocks, so they come back exactly. It runs on the presenter's thread (Vulkan: `composePresentSnapshot`; GL: `uploadSnapshot`), after `composeHiResFrame` and before the OSD is painted, so the OSD is drawn at 1x. Cost: the N x shadow raster as before (the setting doesn't make it cheaper), plus one pass over the N x picture (about 0.6 M samples at 4x). The screen filters, Integer scaling and CRT see a 1x picture, exactly as at 1x. Host menus, true colour, 24-bit and the other fallbacks are 1x already and unaffected. Tests: `Downsample.*` (test_gpu_internal_res.cpp), `SettingsMenu.Supersampling`.
4. **GPU replay** of the primitive stream (above). Measure first: if CPU 2x/3x holds 60 fps game-side headroom on the 8-core baseline, this can wait.
5. **Combine with true colour:** the shadow stores RGB888 instead of 15-bit.

### Texture filtering and dither (3b)

- **Dither:** the F2 toggle already exists (`DitherMode`). The shadow dithers by the 1x pixel (the original pattern, scaled). A "scaled dither" option (the pattern per shadow sample) is a user look question.
  - **User decision (2026-12-07), built in increment 2:** one Settings → Video "Dithering" choice replaces the old dither on/off/auto and colour-depth rows (`[display] dithering`, `PS1_DITHERING`): **Original** (default: the 4x4 pattern at its original pixel size, also at 2x–4x), **High-res dither** (`GPU::setHiResDither`: the shadow pass indexes the pattern by its own sample, so it is finer at N×; the same as Original at 1x). **Revised (2026-12-07, user):** the "True gradient" choice is removed from Settings; some dither is always on. True colour stays only as a hidden debug / A-B tool (`PS1_TRUE_COLOR=1` or `--true-color`, no hotkey); the F2 and F9 hotkeys are gone, and `true_color` / `dither` keys and a stored `true_gradient` in an old settings.toml load as Original. Step 5 (true colour combined with the shadow) is therefore debug-only.
- **Texture filtering** (bilinear, or xBR-style on 2D) only makes sense in the shadow. Sampling must respect the CLUT (filter after the lookup, four taps), the texture window, and transparent texels (colour 0 stays a hole: the "JINC/3-point N64-style" pitfalls). Do it after increment 2, behind a toggle, 3D polygons only. UI sprites are not polygons, so they stay sharp automatically.

### As built (increment 5, 2026-12-09)

- **Setting:** Settings > Video > "Texture filtering": **Off** (nearest, the original look, default) or **Bilinear**. `[display] texture_filtering = "off"|"bilinear"`, `PS1_TEXTURE_FILTER` for tests; live (`GPU::setTextureFilter`; it affects polygons drawn after the switch). xBR was left out (it needs a 2D pass; the 3D polygons only get bilinear).
- **Where:** `GPU::shadowTriangle`'s span loop (`kFilt`, next to the replacement-texture path), so it only runs in the N x shadow (internal resolution above 1x). Only textured **polygons the GTE produced** (`tri.precise`, i.e. Clean geometry with tagged vertices) are filtered: sprites, rects, 2D quads and replaced textures are not, so menus and text stay sharp. With Geometry set to Original nothing is tagged, so nothing is filtered.
- **Method (premultiplied-style, not N64 3-point):** UV is carried at sub-texel precision (8.8 affine, 16.16 perspective), four taps are fetched on texel centres, each **through the CLUT** (filter after lookup, never on indices) and the texture window. The colour is the weighted average over the **opaque** taps only (weights renormalised), so a transparent texel (colour 0) never darkens or tints an edge. Coverage is decided by the **nearest** texel alone, so the cut-out silhouette is the original's, hard-edged (the PS1 has no alpha ramp). The STP (semi-transparency) bit is the nearest texel's.
- **Edges (fixed after review):** the nearest texel, which decides hole/STP, is clamped to the inclusive UV box exactly as Off samples it; only the neighbour taps stop one texel short of the far UV. Taps are clamped to the polygon's own texel box, one texel in from the far UV (a quad maps one past its last texel), so neighbouring textures in a page never bleed in. An axis with a texture window instead wraps through the window (seamless tiling). Gouraud and raw modulation, dither and blending apply to the filtered colour as to a nearest one. VRAM is untouched.
- **Cost:** four fetches per sample on filtered polygons (not measured; the shadow pass already dominates at 3x-4x).
- **Tests:** `test_gpu_texfilter.cpp` (holes never bleed black and keep the silhouette, opaque neighbours blend, CLUT order, 2D polygons skipped, VRAM identical) and `SettingsMenu.TextureFiltering`.

## Widescreen

### How the projection widens: guest-side, not host-squash

Vagrant Story projects through the GTE.
- **Projection:** SetGeomScreen at 0x80041534 sets H (distance 0x8005E248, default 0x200). SetGeomOffset(160,112) runs every frame (docs/references.md).
- **What to change:** widen the frustum by scaling the GTE screen-X output by 3/4 · aspect relative to 4:3, around OFX. Practically: patch RTPS/RTPT's SX (in our GTE, scale `(SX - OFX)` by `ws = (4/3)/aspect`, as DisruptorRecomp's "Option A") **and** render into a wider draw area.
- The guest keeps its 320-wide coordinates. The GTE squeezes X, so more of the world falls inside 0..320. The shadow raster or replay then draws at `320·aspect/(4/3)` wide, un-squeezing on the host.
- Both together give a true wider view with unchanged pixel shape. Neither alone is acceptable: the squeeze alone is a stretch.

The **cleaner** alternative is native-wide (VSR, MAC): the draw area, display width and OFX really become 427 (16:9) or 560 (21:9). That collides with VRAM layout: VS double-buffers at x=0 and x=320, and its textures start at 640. So it needs relocating the buffers. **Recommendation:** GTE-squeeze plus wide host target. It is local (GTE plus our rasterizer), and VRAM stays byte-identical to the original.

### The 2D layers

- **Classifying a primitive:** a primitive is 3D if its vertices came from a GTE projection since the last draw-area or draw-offset change (DisruptorRecomp's frame-kind idea). Tag GTE outputs in the GTE (SXY FIFO values) and match them at GP0 polygon submit.
- **Everything else** (sprites, lines, untagged polygons: HUD, text, menu frames) is 2D. It is drawn un-squeezed in the centred 4:3 region of the wide target. So the 4:3 layout stays pixel-identical, centred, with the extra 3D around it.
- **HUD re-anchoring** to the edges is the separate "Widescreen UI layout" item (patch tables per element).
- **Fixed 2D screens** (the title at 512×448, MDEC movies, ENDING): the GPU knows no GTE projection ran, so the picture is pillarboxed. That matches the user's decision for the title.

### As built (increments 6 and 7, 2026-12-07)

The design held, with one change: the wide picture can't live in the VRAM-shaped shadow (its margins would overlap the neighbouring buffer and the texture pages), so each displayed 320-wide buffer gets its own display-only **wide buffer** (`GPU::setWidescreen`, `runtime/gpu/widescreen.h`). VRAM stays the authoritative, squeezed 4:3 picture; the wide buffer is a second render of the same commands.

- **Setting:** Settings → Video "Aspect ratio: 4:3 / 16:9 / 16:10 / 21:9" (`[display] aspect_ratio`, `PS1_ASPECT`), default 4:3, on restart. Wide widths 428 / 384 / 568 (even, so the margin is whole). At 4:3 none of this code runs.
- **GTE:** `doRTPS` squeezes `(SX − OFX)` by 320 / wide width (16.16, before the saturation) and records the output word (11-bit X/Y, so sign-extended or masked copies match) with its unsqueezed X in a hash table (`gtetag`), aged per VBlank. **Age:** 8 VBlanks. The game reuses some packets for many frames (the battle-mode targeting sphere's lines match only with a long age), but a long age lets a 3D scene cover most screen positions and HUD polygons then match by chance (reviewer), which would stretch them; so the sphere is drawn as 2D for now (a fragmented, squeezed sphere in the wide picture).
- **Classification:** a polygon or line is 3D when every vertex word is a GTE output. **Sprites are always 2D:** with one vertex, HUD digits matched by chance (MP "50" was split). Fills, uploads and copies are "none".
- **Wide buffers:** one per buffer origin the display has shown (GP1 05; four slots, least recently shown reused). Every polygon, line and sprite drawn into a draw area inside a slot is drawn again into it at the internal resolution: 3D at its unsqueezed X, 2D at its 4:3 position plus the margin (with HUD anchoring, below). A fill across the whole buffer covers the margins; other fills, uploads and copies are copied from 1x VRAM. A draw area smaller than the screen (the minimap) clips where it is in the 4:3 picture.
- **Frame kind:** a buffer counts its 3D primitives since the display last left it. The snapshot of a buffer with any 3D is the wide picture (`HiResFrame::direct`); anything else (the title, movies, 2D-only screens, 24-bit, interlaced) is the 4:3 picture, which the presenters pillarbox.
- **Presenters:** `layoutPicture(..., boxW)` picks the scale for the wide box (Integer: the envelope is at least `boxW` wide; Fit: the largest box of that shape), so a 4:3 frame and a wide one have the same height and pixel shape. The windowed default size widens by the same factor.
- **Overlay (increment 6):** `PS1_TAG_OVERLAY=1` (debug only) tints the displayed 1x picture: green 3D, magenta 2D (and turns off the N x / wide pictures).

**Fix pass (2026-12-07):**
- **Full-screen menus are pillarboxed 4:3** (user decision). `main_host` polls `vs_battle_menuState.currentMenu` (0x800F51C0) every VBlank: submenus 4-10 (Items, Status, Map, Data, Options, Score, Quick Manual; `| 0x40` when opened from COMMAND) are full-screen; 0 (COMMAND) and 1-3 (the battle lists) are popups over the field and stay wide. While one is up, `GPU::setPillarbox` turns the GTE squeeze off (the game draws its own 4:3 picture, the status screen's Ashley included) and `hudShift` is inert. Each GTE tag remembers whether it was projected squeezed, and only squeezed 3D makes a frame wide, so a frame drawn before the cut stays wide and the cut never shows a squeezed frame (`[display] full-screen menu open: 4:3` / `closed: wide`).
- **Frozen ordering tables:** under the COMMAND menu the game draws the field's packets again every frame without projecting them, so their GTE tags aged out and the field (and the COMMAND popup over it) showed as a squeezed 4:3 box. A 3D polygon is now also remembered by its RAM address in the DMA list (`packetTags_`); the same packet with the same vertex words is the same 3D polygon. Polygons only: lines (the targeting sphere) are unchanged. The targeting sphere's segments are handled separately (next item).
- **Battle sphere (2026-12-09):** the dome is a set of short green GP0 0x42 segments (R == B, G >= 3R); one end is a GTE output, the other a point the game steps or interpolates off it (a pixel or a few away), so `classify` called them 2D and the sphere drew squeezed in the wide picture (~80% of the wide pass's line segments). `GPU::lineNeighbour` (only that colour signature, one matched squeezed end) unsqueezes the other end relative to the matched end (distance x den/num; no OFX needed: the squeeze is linear in X). Checked at 16:9 with the COMMAND menu, the map screen and the field: 0 sphere matches. Mean green bounding box over the fight: 4:3 230 x 142 px, 16:9 before 202 x 144, after 230 x 144. The `[widescreen] lines vblank N: a 3D, b 2D, c battle-sphere` log (every 300 VBlanks, wide mode) is what checkpoint `battle-sphere-16x9` asserts. The matcher is intentionally narrow (colour signature plus one matched squeezed end) to avoid HUD line false positives.
- **Framebuffer as a texture:** a 15-bit sprite textured from a buffer that has a wide picture (the COMMAND crossfade, the MAP fade, the menus' backdrops) copies that wide picture, margins included at the buffer's edges, instead of squeezed 1x VRAM (`wideFramebufferRect`); that buffer then counts as wide. A frame drawn while a full-screen menu is up is shown as the centre 4:3 of its wide picture when it holds such a copy (so the field fading out behind a menu is unsqueezed), else as VRAM. This fixes the map screen's ghosted HUD copies.
- **First frame:** a whole 320-wide draw area at a 64-aligned origin gets its slot when drawing starts, so the first frame into each buffer is wide too.
- Regress `map-field-button-16x9` checks the shapes: every field and COMMAND shot is 428 wide, the map screen has no wide picture (`pixels` with `image = "hires"`, `min_width`/`max_width`).

**HUD anchoring (user decision, 2026-12-07, supersedes "HUD centred at 4:3"):** edge-anchored HUD pieces move out to the screen edges with the same padding they had from the 4:3 edge; centred ones (messages, dialogue) stay centred. Built as a first pass by screen position (`GPU::hudShift`): a 2D primitive narrower than 160 whose centre is in the top-left band (y < 34: HP, MP, RISK) moves left by the margin, in the top-right band (y < 20: the mode label BATTLE MODE / MENU / COMMAND) right; the COMMAND menu's entries below the label stay centred; the bottom-right corner (x ≥ 200, y ≥ 140: the minimap) moves right, except a menu row's bar (112 or more wide, at most 12 tall; the minimap frame is 98: COMMAND's SETTINGS row is that low with a main-game row list); the bottom-left corner below y 190 (Ashley's silhouette) moves left; sprites skip the bottom corners (message text); a draw area smaller than the screen moves as one piece with its 3D. Everything else stays centred. Full-screen menus are pillarboxed 4:3 (fix pass, above). A per-element table (the game function that draws each piece) is the "Widescreen UI layout" item.

**Known misclassifications (increment 6's overlay, Wine Cellar):**
- Some near-camera wall quads (gouraud-textured, GP0 3C, top right of the battle-mode view) are never RTPS/RTPT output, even with an unlimited tag age, so they stay 2D: in widescreen they are drawn at their squeezed position. The room renderer's own subdivision does use RTPT (mips-analyst: `0x80097AEC`/`0x80097CF0` subdivide in object space and project with RTPT), so these come from another emitter. Next step: find it (one mips-analyst question) and tag its packets. **Re-measured 2026-12-08 (geometry increment 2, `PS1_PGXP_MISS`):** no textured polygon in the Wine Cellar (4:3 and 16:9, battle mode, walking and turning), the first fight or Snowfly Forest has an untagged vertex any more; the near-camera wall quads are RTPT output around an ambiguous corner word (see "Geometry precision").
- Lines and polygons whose vertices the game offsets from GTE output stay 2D.

**Known limits (to fix with later increments):**
- ~~Popping at the wide edges~~: increment 8 found no 4:3 culling under the squeeze (see Culling); the empty Wine Cellar margins are the void beyond the loaded room (yaw-based hiding still to check). The Snowfly Forest margin seam is fixed (increment 9, full-width layers).
- **Snowfly snow in the margins (2026-12-09):** the falling snow is GP0 `62` translucent flat rectangles (1x1 and 2x2, three per flake as a trail) placed by the game in x 0..319, so at 16:9 the margins had none (and flakes in the HUD-corner zones took `hudShift` and left a gap). `GPU::wideRect` now, for a flat translucent <= 2x2 rectangle outside the last window (`primSprite_`, so the minimap's markers keep the old path) and outside the HUD corner zones (`hudShift` 0), draws it at its 4:3 place and repeats one in the outer margin-width columns of an edge in the opposite margin (the pattern wraps: same density and size, no stretch). Gate: the wrap runs only when the previous frame of that wide slot drew at least 24 such rectangles (`snowPrev_`, latched at the flip), so a spark or glint is never copied; switch: `[widescreen] edge_wrap` in `configs/vagrant_story.toml` (shared runtime). `[wide] edge-wrap n=` is printed once a second (copies drawn). Checked by regress `snowfly-snow-16x9` (counter above 0; `check_snow` secondary: changed margin pixels per shot pair, before 0 / 8 left / right, after ~23 / ~29), `snowfly-snow-4x3` (no counter) and `edge-wrap-off-21x9` (the opening fight at 21:9 never copies), and unit tests `SnowFlakesAtTheEdgesWrapIntoTheMargins`, `ALoneSparkAtTheEdgeIsNotCopied`.
- Framebuffer-textured polygons and VRAM-to-VRAM copies between display buffers still copy 1x VRAM (only sprites copy wide-to-wide); none seen on screen yet.
- A game that nudges GP1 05 for screen shake would get new slots each time.
- The margins are cleared only by a fill across the whole buffer; a frame drawn without one keeps older margins.
- `hudShift` is Vagrant Story's layout hard-coded in the GPU (inert at 4:3); it should move to config with the "Widescreen UI layout" item.

### Culling

The wider view shows geometry the game culls at the original screen edges. Known tests (docs/references.md, from VSR):
- Map-renderer quad at 0x80098014, triangle at 0x8009820C.
- Upper-edge `<320` tests: 0x800980BC/C4/CC/D4 and 0x80098304/0C/14.
- Lower-edge `<0` tests: 0x80098094/9C/A4/AC and 0x800982E4/EC/F4.
- Actor culling at 0x800B28A8.
- The view-facing octant mask `func_8008AC78` and per-tile hiding `cullGeometryForView` (docs/notes/battle-room-render.md).

Widen each edge test by the margin, `(320/ws − 320)/2` on each side, with guarded patches. **Never force-keep**: fixed-size primitive lists overflow.

The self-modifying clip immediates (0x80097590/0x800978F8/0x800980FC/0x80098114) are already emitted as RAM reads, so their patch must go where they are written.

The octant mask may hide whole objects at the new edges. That needs one mips-analyst question per function when the increment gets there.

**Increment 8 result (2026-12-07): no screen-space culling patch is needed with our model.** Still open: the yaw-based hiding (octant mask, per-tile `cullGeometryForView`) never sees SX, so the squeeze does nothing for it. It hides occluders by camera angle, not by field of view, so an object it hides is hidden at 4:3 too; but an object tuned to sit just outside the 4:3 view could be missing from the margins. Not seen in the Wine Cellar, Snowfly Forest or the first fight; to check in a room with section-0x11 records (force `renderAllGeometry` 0x800F186C at 16:9 and diff the margins). The list above is VSR's, whose native-wide model (option B) projects to −54..374 and so must widen the 0..320 tests. Ours squeezes X inside RTPS/RTPT, so every screen-space test the game makes already sees the wide screen as 0..320. What each site actually is in our BATTLE image:
- **Map renderer** `0x80098014` (quads): rejects a polygon only when all four squeezed SX are < 0 or all ≥ 320 (immediates at 0x80098094.. and 0x800980BC.., self-modified; their setter `0x800981B8` has no caller, so they stay 0/320). `0x80098194` (`setFarClip`, script op `overrideFogDepth`) writes the depth immediates 0x80097590/0x800978F8, not screen edges. 0x800980FC/0x8009810C/0x80098114 are the OTZ range. The sky dome `0x8009820C` tests constant 0/320/224 immediates on squeezed SXY too.
- **Actors:** `0x800B28A8` is the per-actor skeleton build and draw, not a cull (mips-analyst). The only geometric gate is `func_800B3A68` (all vertices at SZ 0, i.e. behind the camera); bit 0x2 of actor+0x8 is a script visibility flag (`vs_battle_setActorFlags`); the mesh drawers test NCLIP and OTZ < 1984. No horizontal frustum test anywhere.
- **Measured:** widening the map renderer's tests by a further 300 px on each side at 16:9 (an RAM-immediate experiment, not shipped) drew the same pictures; it only added off-screen packets (+~100 a frame while turning). GP0 packets a frame in the settled view: Wine Cellar 4:3 ~730, 16:9 ~760, 21:9 ~765; Snowfly Forest 4:3 ~585, 16:9 ~595; first fight 4:3 ~890, 21:9 ~970 (+9%). The room renderer's own budget is 64 KB of packets per draw (`0x8009723C`); a room draw is ~10-15 KB.
- **What the dark margins are:** the edge of the loaded room. VS draws only the current room, and the 4:3 camera keeps the void beyond its walls out of frame; the wider view shows it (black beyond the Wine Cellar's walls). That is faithful, not culling; filling it would mean drawing neighbouring rooms.
- **A real margin gap, not culling:** in Snowfly Forest the right margin showed the trees without the fog colour behind them, with a seam at the 4:3 edge. It was not the (704,256) blur buffer (a GP0 capture of The Hunt Begins never draws to or samples it) but the room's backdrop: the first primitive of every field frame is a 2D quad over the whole screen (0,0)-(320,240) sampling a 2x2 texel patch (the sky or fog colour), and the frame has no other clear. Drawn at its 4:3 position it left the margins with stale pictures. Fixed in increment 9 (full-width layers, below).
- Regress `map-field-button-16x9` checks the left margin holds lit room geometry ("left margin filled").

### "4:3 cutscenes" detection (mips-analyst answer, 2026-12-07)

**Cheap host poll, once a frame, while BATTLE is resident** (code-word check in references.md). The three globals:

| Global | Type | Address | Values used |
|---|---|---|---|
| `eventState` | u8 | 0x800F4C34 | 0 idle, 1 requested, 2 starting, 3 loading, 4 running |
| play mode | u32 | 0x800F196C | 3 = event |
| `cameraMode` | u32 | 0x800F18F0 | 2 = the script drives the camera |

**In cutscene** = `eventState >= 2 && playMode == 3`. Optionally also require `cameraMode == 2`, for the stretch where the script owns the camera.

**Caveats:**
- Rooms with an entry script count as events. So do short trigger events ("door is locked", text boxes).
- Debounce:
  - Enter 4:3 only after the state has held for about 15–30 frames, or immediately if `scriptSkipMode` (u8 0x800F4C2C, set by opcode 0D) marks a skippable cinematic. That last part still has to be verified against the big cutscenes.
  - Leave promptly.
- `eventState` stays 4 while the camera tweens back, so the end is slightly late.

**Switching (user decision, 2026-12-07): a hard cut**, no easing. Switch the squeeze and the pillarbox together on the frame the cutscene camera takes over, and back on the frame it lets go. FMV is always 4:3: a 24-bit display means MDEC, which never gets the wide treatment.

### As built (increment 9, 2026-12-07)

**4:3 cutscenes.** Measured on the opening fixture (load cinematic, the wyvern's death and the scenes after it) and Snowfly Forest's room entry, with `PS1_CUTSCENE_TRACE=1` (prints the signals on change):
- `eventState >= 2 && playMode == 3 && cameraMode == 2` is too wide: it also holds for the in-fight events at the player's camera with the HUD up (the wyvern's lines, ~200 VBlanks each) and for a room's entry script (Snowfly Forest, ~50 VBlanks).
- The **scene byte** 0x800EB9AF (US; VSP's port map: the byte the camera may not turn under, set by 0x800CB654) is 1 only in the cinematics (and full-screen menus). `scriptSkipMode` 0x800F4C2C is 1 there too, but drops to 0 while the next scene of a cinematic loads (eventState 2-3), where the scene byte stays 1.
- **In a cutscene** = `eventState >= 2 && playMode == 3 && sceneByte == 1`.
- **Where:** `vs_widescreen_frame` (ps1Runtime `src/psyq/vs_widescreen.cpp`), from the BATTLE frame-swap entry hook (0x8007629C, the field frame hook in vs_chest.cpp, so the interpreter runs it too). At the swap every projection of the frame just built is done and none of the next one's has started, so the GTE squeeze switches between frames: no frame mixes squeezed and 4:3 projections. Hysteresis: in on the first frame, out after 3 frames without the signal. `main_host`'s VBlank poll ORs the state with the full-screen menus and forgets it when BATTLE is not resident.
- **On screen** (16:9, opening fixture): the field wide, then the cinematic pillarboxed from the frame the HUD starts fading out (the camera is still at the player's angle for a few frames, then sweeps), then wide again on the frame after the scene byte clears (the camera has tweened back; the HUD fades in wide). No squeezed or stretched frame either side. The in-fight events and Snowfly's room entry stay wide.
- Regress `cutscene-16x9`: no wide picture from the load to the scene byte clearing, every fight shot after it 428 wide.

**Full-width layers.** A 2D primitive across a wide slot's whole 320 columns is drawn across the whole wide picture (0..320 mapped onto 0..wide) when widening cannot show: untextured (flat or gouraud: fades, clears, bands), or textured with at most 4 texels across (VS's backdrop patch). A full-screen picture with real texture detail stays centred (never stretched). This is VSP's rule ("full-width one-colour layers are not squashed"). A flat opaque one covering the whole buffer, or a full fill, marks the slot `cleared`.

**Offscreen buffers as textures.** A framebuffer-textured sprite may now sample a slot the display never showed (the cutscene glow's buffer at (704,256), a 320x224 draw area) once it is `cleared` and holds squeezed 3D, so 3D drawn into its margins reaches the frame's margins; the copy's edge test allows the glow's ±2 px offsets. Not yet seen on screen at 16:9: the glow seen so far is in cinematics, which are 4:3 now.

## Geometry precision (ROADMAP "Geometry precision"; increments 1-2, 2026-12-08)

Settings → Video "Geometry": **Clean** (default) or **Original** (`[display] geometry`, `PS1_PGXP=1/0`, switches live; `PS1_PGXP_AB=<n>` alternates every n VBlanks for A/B captures). Our own implementation of the PGXP idea, value-keyed like VagrantStory-Port's notes describe (no DuckStation code read).

- **GTE:** `doRTPS` keeps the 16 fraction bits its SXY word drops (X after the squeeze, the unsqueezed X, Y) and SZ3 in the gtetag entry of that word (`gtetag::Precise`). None when a coordinate saturates or the divide overflows, and none for a word that a far and a near point (depths more than 1/16 apart) projected to in the same VBlank (ambiguous: they would swap depths and warp the texture; requiring exact equality instead dropped a quarter of the polygons). Value matching follows the game's copies through registers, scratchpad and BATTLE's `$gp`/`$fp` code, and works the same on both CPU executors (one GTE).
- **GPU:** `classify` looks every polygon vertex up; the word must be the GTE's own (a masked 11-bit copy that reads differently as int16 doesn't count). All vertices found → `primPrecise_`, and the display-only passes (N x shadow, wide buffer) draw it with vertices in 1/16 sample, moved half a pixel up-left (so they sit within half a pixel of the console's truncated vertex), and perspective-correct UV (u/z, 1/z; one divide per 8 samples, linear between, clamped to the polygon's UV range). Gouraud colour stays affine. Any vertex missing → the whole polygon takes the unchanged integer path (never mixed). Frozen ordering tables keep their sub-pixel data through `packetTags_` (now also on at 4:3 with N > 1).
- **VRAM is unchanged:** the 1x pass is the same. Since the sub-pixel shadow need not cover every pixel the 1x pass draws, `plot()` drops (instead of re-tagging) a block the shadow pass left stale. Integer-degenerate triangles that are not degenerate at sub-pixel precision are drawn into the shadow only (no cracks).
- **Measured** (Wine Cellar, 3x, `PS1_PRESENT_TIMING=1`): 99.1% of 3D polygons get sub-pixel data; shadow pass 3.3 → 4.25 ms per VBlank. At 1x without widescreen there is no display-only pass, so Clean changes nothing there (1x widescreen's wide buffer does use it).
- **Limits (increment 1):** 2D-classified 3D (offset vertices, sprites) stays whole-pixel. A sub-pixel polygon next to a whole-pixel one (a vertex without data, an ambiguous word) can leave a sliver up to half a pixel showing what was under the edge.

**Increment 2 (2026-12-08):**
- **The "near-camera wall quads" are RTPT output.** `PS1_PGXP_MISS=<n>` logs the first n polygons drawn without every vertex's data, with each vertex's `gtetag::state` (P data, 2 two points, A ambiguous, N no data, - not a GTE output). No textured polygon in the Wine Cellar (4:3 and 16:9, battle mode, walking, camera turns), the first fight or Snowfly Forest has an untagged vertex. The top-right wall corner's word is ambiguous (a far point projects to the same whole pixel in the same VBlank), so increment 1 drew every quad around it whole-pixel; vertices nearer than H/2 overflow the GTE divide (the minimap cube) and had no data.
- **Two points per word:** an ambiguous word keeps both (`gtetag::lookupCandidates`; a third gives up), and `classify` takes the one nearer in depth to the polygon's vertices that have a single point.
- **Divide overflow:** the vertex keeps the fraction of the position the console draws (saturated quotient) with the depth that projects it there, H / quotient, so its texture maps without a warp.
- **Mixed polygons instead of all-or-nothing:** a vertex without data stays on its whole pixel (fraction one half after the half-pixel shift) and the polygon maps affinely; the others stay sub-pixel. Every polygon then puts a vertex word at the same place, so neighbours meet without a crack. (Not quite for a two-point word: a polygon with no single-point vertex leaves it whole-pixel while its neighbour picks a point, up to a pixel apart; reviewer, 2026-12-08.)
- **Coverage** (3x, `PS1_PRESENT_TIMING=1`, fully sub-pixel 3D polygons, increment 1 → 2): Wine Cellar walk 99.6 → 100%, Snowfly Forest (with its "So many snowflies" scene) 96.6 → 100%, first fight with camera turns 99.7 → 99.7% (the rest are saturated quads at (-1024,-1024), off screen), the opening cinematic 99.98%, the map screen's 3D 97.9 → 100%. What is left untagged is 2D by design: the field's black clear fan, the lighting gradients, speech bubbles, the map screen's frame.
- **Cracks** (`PS1_PGXP_PROBE=1` paints the frame clear magenta in the shadow only; `tools/pgxp_holes.py` counts magenta slivers at most one PS1 pixel wide inside the HUD-free rows; `PS1_PGXP_LEGACY=1` is increment 1's matching for A/B): Wine Cellar walk 5.7 → 1.2 samples per frame (Original 0.9; all of them at the grate window onto the void when the save loads), first fight 40.4 → 0.2 (increment 1's were floor-tile seams). The Original fight run wandered into the targeting sphere, whose lines over the open void the metric counts (32.2).
- **Tests:** two points per word, divide overflow, the depth pick, mixed polygons and their neighbours, the winding swap, frozen packets after the tags age out, and the wide buffer's unsqueezed fraction at 16:9. Wide buffer at 16:9 and 21:9 (`GeometryWideN` in `test_gpu_pgxp.cpp`): the edge at the unsqueezed fraction, a sub-pixel winding flip still drawing, a frozen packet keeping its unsqueezed fraction after the tags age out (and fresh tags for the same words winning over the remembered ones), and no cracks along shared sub-pixel edges.
- **Regress `pgxp-wide-cellar-16x9` / `-21x9` (2026-12-09):** Clean at 3x with the COMMAND menu open for 300 VBlanks (the frozen packets) and a walk; the `pgxp` check (tools/regress.py `check_pgxp`) sums the `[perf]` precise counters (`PS1_PRESENT_TIMING_N=200` prints one per 200 VBlanks) and counts cracks on the widened shots (`PS1_PGXP_PROBE=1` now paints the wide buffers' frame clear magenta too). Measured: 100% of 3D polygons precise (242k at 16:9, 264k at 21:9, none mixed); about 20 (16:9) and 24 (21:9) crack samples per frame, all of them the grate window onto the void and the room's edge, which Original shows too (23 per frame at 16:9). No bug found in the wide precise path.
- **Minimap cube missing in wide frames: fixed (2026-12-08).** Not geometry: wide slots overlap, and a stale slot keyed (512,16) (an earlier buffer origin) contains the (320,0) buffer's right half. `currentSlot` took the first slot holding the draw area's top-left, so every frame drawn into (320,0) sent the minimap window (DR_AREA x 536-631) into the stale slot. It now ranks the matches: the slot whose origin the area starts at, then the slot of the last whole-buffer draw area (`wholeSlot_`), then the one shown last. Ashley's "+" marker in the minimap (two 1x3 / 3x1 GP0 60 rectangles drawn after the full draw area is back) stayed at its 4:3 place, as sprites skip the bottom corners; tiny flat rectangles inside the last window now move with it. Measured at 16:9 and 21:9, Clean 3x and Original 1x, and 4:3: the cube is in every field shot, bounding box 30x34 (0.88) in all of them. Regress `map-field-button-16x9` "minimap cube anchored" counts its green pixels (`green_over_red`) in every field shot: ~320-390 now, 0 in most shots before.

## Increments, in order

| # | Increment | Done when |
|---|---|---|
| 1 | **CPU shadow raster** behind `PS1_INTERNAL_RES=2..4` (default off); filmstrip writes `hires_<vblank>.ppm` | Unit tests: VRAM byte-identical with it on and off; lattice samples equal 1x; edges finer; sprites, fills and uploads drop blocks. Regress 45/45 with it off. A field shot at 2x shows sharp polygon edges with 1x UI. **Done 2026-12-07.** |
| 2 | **Presenters show the N× picture** (GL and Vulkan), with logical-size layout and filters | Same window rect and same filter look at 1x and 2x, apart from sharpness. `PS1_SHOT_WINDOW` shots compare. Fps measured at 2x/3x/4x in the first fight. **Done 2026-12-07** (measured in the Wine Cellar; Settings rows "Dithering" and "Internal resolution", the latter on restart; regress checkpoint `map-field-button-2x`). |
| 3 | **Runtime setting** (Settings > Video > Internal resolution, applied live; the dither option is its own row) | Switches live without a crash or a black frame. Memory is released at 1x. **Done 2026-12-09** (see "As built (increment 3)"; regress `internal-res-live`: 1x, 4x, 2x in the Wine Cellar, no corruption). |
| 4 | **GPU replay** of the primitive stream into an N× Vulkan target (GL fallback), with the dirty mask from the CPU | Frame matches increment 2's picture within a tolerance on the regress shots. CPU time per frame drops. |
| 5 | **Texture filtering** option (3D only, CLUT-aware, holes kept) | Before/after shots of a fight room. No halo around transparent texels. UI unchanged. **Done 2026-12-09** (Settings > Video "Texture filtering": Off / Bilinear; see "As built (increment 5)"). |
| 6 | **GTE tagging of 3D primitives** (done, `PS1_TAG_OVERLAY=1`) (diagnostic overlay colouring 3D vs 2D) | In the first fight, the opening and the menus, every HUD element is 2D and all room/actor geometry is 3D. |
| 7 | (done, see "As built") **Widescreen projection:** GTE X squeeze plus wide shadow target, 2D centred, the rest pillarboxed | 16:9 shot shows more room left and right, HUD identical to 4:3 and centred, nothing stretched (circle test on a sprite). Title pillarboxed. |
| 8 | **Culling patches** (map renderer edges, actors; one mips-analyst question per function) | Panning in the Wine Cellar and the first fight shows no popping inside the wide edges, and the primitive census stays under list limits. **Done 2026-12-07: no screen-space patch needed** (the GTE squeeze puts the screen tests in wide-screen space; yaw-based hiding still to check, see Culling). |
| 9 | **4:3 cutscenes** toggle with the poll above and a **hard cut** into and out of 4:3 (user decision, 2026-12-07: no easing). Only cutscenes that take the camera off the default gameplay camera go 4:3; scripted moments at the default camera stay wide | Opening cutscene after the first fight is 4:3 pillarboxed. Gameplay before and after is wide. FMV always 4:3. **Done 2026-12-07** (the scene byte 0x800EB9AF, switched at the frame swap; see "As built (increment 9)"; regress `cutscene-16x9`). |

## Risks and what to measure

- **CPU cost of increment 1:** (1+N²)× polygon fill. Measure fps and frame time in the first fight and on the heaviest field room at 2x/3x/4x before making it a user setting. That number decides whether increment 4 comes before increment 3.
  - **Measured 2026-12-07** (Wine Cellar, battle mode, real speed, Vulkan, 800×600 window; `PS1_PRESENT_TIMING=1`, averages over 600 VBlanks / 300 frames):

    | Scale | Shadow pass (game thread) | Snapshot (VBlank thread) | Presenter (compose + upload + draw) |
    |---|---|---|---|
    | 1x | 0 | 0.07 ms | 0.30 ms |
    | 2x | 5.7 ms per VBlank | 0.12 ms | 0.74 ms |
    | 3x | 10.1 ms per VBlank | 0.19 ms | 1.35 ms |
    | 4x | 11.8 ms per VBlank | 0.31 ms | 2.25 ms |

  - The game held 60 VBlanks/s at every scale, but the shadow pass is the cost that matters: at 3x–4x it takes most of a 16.7 ms VBlank on the game thread (at `--speed max` the field ran 1290 VBlanks/s at 1x, 220 at 2x, 147 at 3x, 117 at 4x). The presenter side is cheap. So before 3x/4x are recommended: speed up the shadow raster (incremental edge and attribute stepping instead of per-sample 64-bit multiplies and divides, tight spans instead of the bounding box), or bring increment 4 forward.
  - **Span rasterizer (2026-12-07):** the shadow pass now walks each row's exact span (three floor-divides per row from the stepped edge functions, no bounding-box samples) and steps every attribute as quotient and remainder (no divide per sample; the numerator is never negative inside, so it equals the old truncating divide exactly). The texture page, CLUT row, window and dither decision are set up once per triangle, the loop is specialised on textured/Gouraud, the last texel is reused while UV stays put (about 4 samples per texel at 4x), and a block's tag is checked once per row. Output is unchanged sample for sample: a unit test compares random triangles (flat, Gouraud, 4-bit and 15-bit textured, raw, dithered) at 2x–4x against the old per-sample form, and replaying a 100 s Wine Cellar recording (`tools/gpu_replay.cpp --internal-res 4 --hires-hash`) gives the same hash for all 5864 4x pictures and the same VRAM. Replay time for that recording at 4x: 89.3 → 37.9 s (1x alone 5.3 s); about 6 G shadow samples, now ~5 ns each, of which texture fetch is about a quarter.
  - Shadow pass per VBlank on the game thread after the change (same scene and method as the table; before = this session's re-measure):

    | Scale | Before | After |
    |---|---|---|
    | 1x | 0 | 0 |
    | 2x | 5.69 ms | 2.64 ms |
    | 3x | 10.03 ms | 5.41 ms |
    | 4x | 13.9–14.1 ms | 8.3–8.4 ms |
  - **Not done (user, 2026-12-07: render time is not a priority):** moving the shadow pass to a worker. A prototype fed a second "display replica" GPU on a worker thread with the same input stream (GP0/GP1 words, GPUREAD reads, VBlanks, host VRAM writes, row-tint and dither changes; snapshots as numbered stream markers): it matched the inline shadow hash for hash on the same recording, leaving the game thread only the queuing (not measured in game; not merged, to keep threading risk out). It stays a ready option if 4x needs to be cheaper on slower machines; tile binning and increment 4 are further off.
- **Half-pixel bias:** shadow samples are at (x + k/N), not centred. The shadow shifts by (N−1)/2N of a pixel down-right against VRAM. That is invisible at the shown scale, but must be remembered when comparing against DuckStation.
- **Framebuffer-feedback effects stay 1x** until increment 4 can sample the scaled target. Check the MAP fade and the glow for low-res pixels standing out.
- **Self-sampling polygons:** the shadow pass samples textures before the 1x pass writes. A textured polygon whose texture page overlaps its own target therefore reads older texels in the shadow than at 1x. That is display only (VRAM is unaffected), and VS isn't known to do it.
- **Changing the scale at runtime:** `setInternalRes` reallocates buffers that the VBlank thread reads. It is startup-only until increment 3 moves the switch to a GP0 boundary with a handshake (the Settings row says "on restart"). Since increment 2 the snapshot copies the raw shadow samples every VBlank (about 0.1–0.2 ms on the VBlank thread at 2x–4x) and the RGB composition runs on the presenter's thread.
- **Coincidental tag match:** a block is shown while tag == word. Every 1x write path drops the tag (plot, fill, upload), so a stale block can only reappear if the same word comes back through a path that bypasses them. Today the only such path is true colour, which resets all tags when it switches.
- **Widescreen 2D/3D misclassification:** a 2D element built from GTE output (lens flares, damage numbers in 3D space, the targeting circle) would squeeze with the 3D. Increment 6's overlay exists to find these.
- **Culling overflow:** never force-keep. Watch the census (`clipped_tri`, list overflow) per run.

## Questions for the user (look and feel)

1. Dither in the high-res picture: the original pattern at the original pixel size (blocky, faithful), finer at the internal resolution, or off by default at 2x and above?
2. Framebuffer effects (MAP fade, cutscene glow, menu crossfade) stay at 1x pixel size until the GPU replay lands. Is that acceptable in the meantime?
3. Widescreen HUD: decided, edge-anchored pieces move to the screen edges with 4:3-equal padding, centred ones stay centred (done for the field/battle HUD; full-screen menus stay 4:3, the map screen is still wrong).
4. 4:3 cutscenes: should short trigger events (text boxes, "door is locked") also switch to 4:3, or only longer and skippable cinematics?
5. Transition into a cutscene: decided, a hard cut.
