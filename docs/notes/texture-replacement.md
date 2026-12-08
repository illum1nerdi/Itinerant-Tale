# Texture dump and replacement

ROADMAP "Texture and model replacement, with dumpers", increment 1 (textures). Code: `runtime/gpu/texture_replace.h` / `src/gpu/texture_replace.cpp` (keys, PNG, packs, the dump writer), the hooks in `src/gpu/gpu.cpp` (`texSource`, `texDrawCheck`, `texLookup`, `RepSampler`, `shadowSpriteRep`), `tools/dump_textures.py` (disc dumper), `tools/make_test_texture_pack.py` (the test pack). Tests: `ps1Test/runtime/test_texture_replace.cpp`.

Dumps and packs made from the disc are the user's own and stay out of the repo: the runtime dumps to `game_assets/` and players' packs go in `texture_packs/` (both ignored). The only pack in the repo is the procedurally drawn `assets/texture_packs/test-checker/`.

## What a texture is: sources

The GPU never knows where one texture ends and the next begins. What it does know is how VRAM was filled:

- **A source** is the rectangle of one CPU-to-VRAM upload (GP0 A0, or the runtime's own `writeVramWords`) or the destination of one VRAM-to-VRAM copy (GP0 80). Sources are kept newest last (`texrep::Tracker`).
- **Key:** the source's words are hashed with its size when it is added (64-bit, no per-run seed: `hashWords`). A textured primitive's key is that hash with the colour mode it samples in (`texKey`), plus a 32-bit hash of the CLUT's 16 or 256 words as they are when it draws (0 for 15-bit). File name: `<tex 16 hex>_<clut 8 hex>.png`.
- **Which source a primitive samples:** its UV box (through the E2 texture window, as `sampleTexel` reads) in VRAM words. The newest source that contains the whole box answers; if a newer source covers only part of the box, nothing does (the box mixes two uploads). UVs whose largest value is one past the last texel drawn (a 16-pixel quad mapped 0..16) are retried one texel smaller.

So a key never depends on where the texture sits in VRAM, which room loaded it or what ran before: it is stable across runs, rooms and placement. Measured in the Wine Cellar (2026-12-08): two runs dumped the same keys byte-identical; after a room change (9:0 to 9:1) the zone's room pages were uploaded again and hit the same keys; the disc dumper computes the same keys from ZONE009.ZND (below).

### Edge cases

- **Animated CLUTs:** each palette state is its own key (in the first fight one texture had 90 palette states). A pack covers every state with `<tex>.png` (no CLUT part), which matches the texture under any CLUT; an exact `<tex>_<clut>.png` wins over it.
- **Partial uploads:** a new source that covers an older one entirely replaces it. One that covers part of it is a source of its own; the older one keeps its key (its other texels did not change) but no longer answers for boxes that touch the new one. A per-frame texture-animation strip copied into a page is therefore its own texture, and the rest of the page keeps its key. A texture uploaded in two pieces is two textures; a primitive whose UVs span both has no key.
- **Rendering into textures:** a fill (GP0 02) drops every source it touches; a polygon, line or sprite drawn into a source drops it too (checked only while the draw area overlaps a source, so ordinary frames cost nothing). Framebuffer effects (the map fade, the glow, the menu crossfade) sample drawn pixels, never a source, so they are never dumped or replaced.
- **Texture windows** (the 64x64 tiles of fight rooms): the box is the window's tile, and the replacement wraps the same way (whole texels through the window, the fraction kept).
- **Save states and `loadVram`** forget every source; textures are known again as the game uploads them.
- A rect that wraps around VRAM's edge is not tracked.

## Dump

`PS1_TEXTURE_DUMP=1`, or the debug menu's Actions page ("Dump textures: on/off", `--debug`), writes each key the first time a primitive samples it: the whole source decoded through that CLUT, RGBA, to `game_assets/texture_dump/<key>.png` (`PS1_TEXTURE_DUMP_DIR` to change it). Keys already in the folder are not written again, so a folder fills up over many runs. PNGs are encoded on a worker thread; the queue is flushed when the game exits.

Alpha: a `0x0000` texel (transparent) is alpha 0, a texel with bit 15 (semi-transparent where the primitive blends) is alpha 128, any other is 255.

Log: `[texdump] #n <key> (WxH)` per file, and every 600 VBlanks `[texrep] vblank N: S sources; textured primitives L looked up, F in a source, R replaced; D dumped this run`. `PS1_TEXTURE_MISS=<n>` logs the first n boxes no source answers for.

Measured (speed 8, from the save fixtures): Wine Cellar (Entrance to Darkness, battle mode, 45 s): 57 keys, 94% of textured primitives in a source. The misses are 1-row 4-bit strips at words (576..635, 256..511), drawn each frame where nothing was uploaded. First fight: 299 keys (one texture has 90 palette states).

## Packs

A pack is a folder of `<key>.png` (or `<tex>.png` for any CLUT), in `texture_packs/<pack>/` or `assets/texture_packs/<pack>/` (beside the executable, a few levels up, or in the working directory; `PS1_TEXTURE_PACKS_DIR` first), searched recursively.

- **Size:** a whole multiple of the source, 1x to 8x, the same in both directions. Anything else is logged and ignored.
- **Choosing one:** Settings > Video "Texture pack" (None, then each folder found), `[display] texture_pack` in settings.toml, or `PS1_TEXTURE_PACK=<name | folder path | none>`. Switching is live: the game thread re-reads the folder before its next draw. PNGs are decoded on first use (on the game thread).
- **Where it shows:** the N x shadow raster (internal resolution 2x-4x) for polygons and sprites, and the widescreen wide buffers for polygons. 1x VRAM never changes, so game logic, framebuffer effects and readbacks are untouched; at 1x and 4:3 a pack has no visible effect.
- **Sampling:** at each shadow sample's UV (16.16 when perspective-correct, 8.8 affine), offset half a sample. Nearest, or bilinear when the screen filter is Bilinear. Clamped to the primitive's own texel box, so neighbouring textures in a sheet never bleed in. Transparency and the semi-transparency bit come from the nearest pixel's alpha (below 64: a hole; below 192: semi-transparent), so cut-out edges stay hard. The colour is modulated, dithered (polygons) and blended exactly as the texel would be.

Sprites in the wide buffers still draw their 1x texels (the wide sprite path has its own HUD placement rules); that is the next step for widescreen packs.

Cost (Wine Cellar, battle mode, 3x, `PS1_PRESENT_TIMING=1`): the shadow pass took 6.2 ms per VBlank with pack None and 7.1 ms with the test pack replacing most of the room (about 8% more per polygon). Lookups run on every textured primitive only while dumping or with a pack chosen.

## Disc dumper

`python -I tools/dump_textures.py <disc image> [--files ZONE009.ZND,.TIM] [--out DIR] [--verify N]` reads the disc with `tools/extract_disc.py`'s reader (any format the runtime reads) and finds every TIM in the chosen files (default: every `.TIM` and `.ZND`), by strict TIM validation. It writes `<key>.png`, `<key>.tim` (the disc's bytes) and `index.tsv` to `game_assets/texture_disc_dump/`.

- **TIM:** 4/8/15-bit, one PNG per palette of its CLUT (`<tex>_<clut>`), or a grey index picture (`<tex>`) without one.
- **ZND** (a zone's textures): its TIM section holds length-prefixed 15-bit TIMs, one per VRAM upload, i.e. 4-bit texture pages and CLUT rows. Which CLUT a polygon uses is in the room's MPD, so a page is written as a grey 4-bit index picture named by its runtime `<tex>` key. ZONE009.ZND's five Wine Cellar pages give exactly the keys the runtime dumped there; such a PNG, painted and scaled, works in a pack as an any-CLUT replacement.
- **Round trip:** every TIM must re-encode byte-identically, and every PNG must decode back to the texels it was made from. Whole US disc: 784 TIMs in 261 files, 492 distinct pictures, 0 failures.
- **Not yet:** WEP, SHP and MPD hold no standard TIMs (`--files .WEP,.SHP,.MPD` finds none). Their texture formats are next, with the models (glTF) in the model increment.
