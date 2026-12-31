# Framebuffer effects

This note answers one question: which GPU features does Vagrant Story actually use, and does our software GPU (`ps1recomp/ps1Runtime/src/gpu/gpu.cpp`) do each one as psx-spx describes? It covers step 1 of the ROADMAP item "Framebuffer effects as the original showed them".

## How the audit was done (2026-12-07)

GP0 packets were captured with `smoke.py --gp0`, which dumps the frame after each shot as one hex packet per line. Each capture started from a regress save fixture, so no run played the opening:

| Capture | Fixture and script | Frames |
|---|---|---|
| First fight to the next room | `opening`, ○ repeated (as `past-the-wyvern`); includes the cutscene and camera cuts after the fight and the room transition | 353 |
| Menus | `opening`, the `every-submenu` tour: COMMAND, Items, Status, Data, Options, Quick Manual | 100 |
| Field and MAP screen | `wine-cellar`; opens the map, then pans, rotates (L1/R1) and zooms (L2/R2) | 60 field, 140 map |

A Chain ability was not captured: its timing window is hard to hit from a script.

The dumps were summarised by tracking the E1, E2 and E6 state and each textured polygon's own tpage word. The dumps themselves are game output, so they stay in `runs/`, which is ignored.

## What VS uses

| Feature | Used by VS | Where | Our GPU vs psx-spx |
|---|---|---|---|
| Semi-transparency, all four modes | Yes: B/2+F/2, B+F, B−F and B+F/4 all appear. B−F is mostly on Gouraud triangles (shadows, darkening); B+F/4 is on lines and textured quads; B+F on sprites | everywhere | Matches. Texels blend only if their bit 15 (STP) is set; untextured primitives always blend. Each textured polygon's tpage sets the mode for later primitives. Tests: `GpuBlendTest.*` and the semi-transparency tests in `test_gpu_primitives.cpp` and `test_gpu_textures.cpp` |
| Mask bit, GP0(E6h) | Set (E6=1) on the MAP screen and for the offscreen glow; set+check is never seen | map, cutscenes, fight | Matches. Polygons, lines, rectangles, CPU→VRAM and VRAM→VRAM obey both bits; fills ignore them. Tests: `MaskBitsForceAndProtect`, `GpuMaskEffectsTest.*` |
| Dither, E1 bit 9 | On for most 3D (Gouraud and modulated textured polygons); off for UI | everywhere | Matches. Shaded and modulated-textured polygons dither; lines dither, flat ones included; flat untextured polygons, raw textures and rectangles never do. Tests: `Dither*` |
| Fill, GP0(02h) | Rarely: a full-screen black at boot, then 32×240 strips at (640,256) and (768,256). All are 16-pixel aligned | loads | Matches for every fill VS sends. We deliberately skip psx-spx's 16-pixel rounding of X and width (see the comment in `executeFillRect`); VS never sends an unaligned fill. Tests: `FillIgnores*` |
| VRAM→VRAM copy, GP0(80h) | Every frame a 2×1 copy of (0,0) onto itself, a no-op that looks like a sync. Texture animation: small strips inside the texture pages (e.g. (84,416)→(64,416) 4×32), and UI pieces from (640,256) | everywhere | Matches; zero size means the full dimension, and the mask bits apply. Tests: `VramToVram*`, `VramCopyObeysMaskBits` |
| Texture window, GP0(E2h) | Only 0x00318 (U and V masks of 0xC0: a 64×64 repeating tile), on fight-room geometry; 0 elsewhere | fight rooms | Matches the psx-spx formula. Tests: `GpuTextureWindowTest.*`, `TextureWindow*` |
| Framebuffer as texture (15-bit pages) | Yes, three effects; see below | map, menus, cutscenes | Matches. We sample live VRAM; there is no texture cache to go stale. |
| Lines and poly-lines | Flat lines (field markers, ~16k a frame in some rooms); B+F/4 Gouraud lines on menus and the map | field, map | Matches (`Line*`, `Polyline*`) |

## The effects that texture from the framebuffer

- **MAP screen fade.** Before drawing the map, the screen sets E6=1 and redraws the previous frame (the other display buffer) as raw semi-transparent 15-bit sprites over the menu background.
  - Mask-set pixels carry bit 15, so the copy blends B/2+F/2, and old map lines fade out over a few frames.
  - This only works if E6 is honoured. Before bea34a9 the copy was opaque and every old line stayed: the user's "tracers".
- **Glow in cutscenes** (seen in the cutscene after the first fight):
  - The draw area moves to an offscreen 320×224 buffer at (704,256). It is cleared with an opaque black rectangle; the pixel value 0x0000 is a transparent texel.
  - The glowing objects are drawn there with E6=1.
  - Back in the frame, the buffer is drawn as 32×32 15-bit sprites three times: opaque at colour 0x60, then B/2+F/2 offset by (−2,−2), then B+F/4 offset by (+2,+2).
  - Only the masked texels draw at all, and only they blend, so this effect also depends on E6.
  - Test: `OffscreenGlowCompositesOnlyMaskedTexels`.
- **Menu backdrop crossfade.** Opening and closing the COMMAND menu draws sprites from the display buffers (pages (0,0)/(256,0) and (320,0)/(576,0)) under the menu, which gives the ghosted field visible as the menu fades.

## The 2026-12-06 play-test reports

- **MAP tracers: fixed by bea34a9** (GP0 E6 mask bits).
  - On screen, panning, rotating and zooming the Wine Cellar map leaves no trail: the room moves and its old position is clear in the next shot.
  - Guarded by regress `map-field-no-trails`: in every map shot, the room's colour covers 180–630 pixels, and the check allows at most 800.
  - The check was tested by making the GPU ignore E6: the trails then pile up from about 800 to 2000 pixels, and the checkpoint fails.
- **Minimap shows only its border: fixed by adcd35f** (HLE ResetGraph now fills libgpu's environment block, so the minimap's DR_AREA is no longer empty).
  - On screen, the Wine Cellar minimap shows its green room box.
  - Guarded by the same checkpoint: about 300 room-coloured pixels in the minimap's corner, against about 30 in the scene.
- The `pixels` check in `tools/regress.py` (`check_pixels`) counts the pixels of a colour range inside a box, in the display shots between two script lines.

## Not covered yet

- A Chain ability's effects. Neither the menus nor the fight showed anything wrong; checking a Chain needs a scripted hit inside its timing window.
- A frame-for-frame comparison with a reference emulator (step 2 of the ROADMAP item). Nothing seen in this audit needs one.
