# Texture dump and replacement

ROADMAP "Texture and model replacement, with dumpers", increments 1 and 2 (textures). Models: [model-replacement.md](model-replacement.md). Pack author guide: [../texture-packs.md](../texture-packs.md). Code: `runtime/gpu/texture_replace.h` / `src/gpu/texture_replace.cpp` (keys, PNG, packs, the dump writer), the hooks in `src/gpu/gpu.cpp` (`texSource`, `texDrawCheck`, `texLookup`, `RepSampler`, `shadowSpriteRep`), `tools/dump_textures.py` (disc dumper), `tools/texture_pack.py` (index, validate, procedural test packs), `tools/make_test_texture_pack.py` (the committed test pack). Tests: `ps1Test/runtime/test_texture_replace.cpp`.

Dumps and packs made from the disc are the user's own and stay out of the repo: the runtime dumps to `game_assets/` and players' packs go in `texture_packs/` (both ignored). The only pack in the repo is the procedurally drawn `assets/texture_packs/test-checker/`.

## What a texture is: sources

The GPU never knows where one texture ends and the next begins. What it does know is how VRAM was filled:

- **A source** is the rectangle of one CPU-to-VRAM upload (GP0 A0, or the runtime's own `writeVramWords`) or the destination of one VRAM-to-VRAM copy (GP0 80). Sources are kept newest last (`texrep::Tracker`).
- **Key:** the source's words, as the game sent them, are hashed with its size when it is added (64-bit, no per-run seed: `hashWords`). "As sent": an upload's own words (buffered while GP0 A0 streams in), a copy's source rect; never VRAM after GP0(E6)'s mask bits, so a texture uploaded with "set mask bit" on keeps its key (the disc dumper can't know the E6 state). A textured primitive's key is that hash with the colour mode it samples in (`texKey`), plus a 32-bit hash of the CLUT's 16 or 256 words as they are when it draws (0 for 15-bit). File name: `<tex 16 hex>_<clut 8 hex>.png`.
- **Which source a primitive samples:** its UV box (through the E2 texture window, as `sampleTexel` reads) in VRAM words. The newest source that contains the whole box answers; if a newer source covers only part of the box, nothing does (the box mixes two uploads). UVs whose largest value is one past the last texel drawn (a 16-pixel quad mapped 0..16) are retried one texel smaller.

So a key never depends on where the texture sits in VRAM, which room loaded it or what ran before: it is stable across runs, rooms and placement. Measured in the Wine Cellar (2026-12-08): two runs dumped the same keys byte-identical; after a room change (9:0 to 9:1) the zone's room pages were uploaded again and hit the same keys; the disc dumper computes the same keys from ZONE009.ZND (below).

### Edge cases

- **Animated CLUTs:** each palette state is its own key (in the first fight one texture had 90 palette states). A pack covers every state with `<tex>.png` (no CLUT part), which matches the texture under any CLUT; an exact `<tex>_<clut>.png` wins over it.
- **Partial uploads:** a new source that covers an older one entirely replaces it. One that covers part of it is a source of its own; the older one keeps its key (its other texels did not change) but no longer answers for boxes that touch the new one. A per-frame texture-animation strip copied into a page is therefore its own texture, and the rest of the page keeps its key. A texture uploaded in two pieces is two textures; a primitive whose UVs span both has no key.
- **Rendering into textures:** a fill (GP0 02) drops every source it touches; a polygon, line or sprite drawn into a source drops it too (checked only while the draw area overlaps a source, so ordinary frames cost nothing). Framebuffer effects (the map fade, the glow, the menu crossfade) sample drawn pixels, never a source, so they are never dumped or replaced.
- **Texture windows** (the 64x64 tiles of fight rooms): the box is the window's tile, and the replacement wraps the same way (whole texels through the window, the fraction kept). A mask that is not one run of high bits (never seen in VS) takes the exact bounds of the texels the UVs reach.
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
- **Choosing and ordering (Settings > Video > Texture packs...):** a sub-screen (`runtime/ui/texture_packs_menu.h`, look and footer of the Controls screen) lists every pack folder found, numbered, each with an On/Off picker (Left/Right or Confirm); L2/R2 move the highlighted pack up or down. Packs higher in the list win. `Controller::setPacks` takes the enabled packs in priority order; the indexes are merged lowest first (`indexPacks`, `mergeIndex`), and a higher pack's entry for a texture removes every lower entry for that texture (exact and any-CLUT), so priority is per texture, never mixed per CLUT. Models and rooms are replaced by key. Changes apply live (the controller reindexes before the next lookup; PNGs decode on the workers as before) and are saved at once.
- **settings.toml `[display]`:** `texture_packs = "a|b"` (the enabled packs, highest first) and `texture_pack_order = "a|b|c"` (every pack, in the player's order, so a switched-off pack keeps its place). The older `texture_pack = "a"` migrates to enabled-and-first and is removed on the next save (`makePackList`, `runtime/gpu/texture_pack_list.h`). `PS1_TEXTURE_PACK=<name | folder path | none>` overrides the file, and takes several separated by `|`, first wins (`a|b`).
- **Where it shows:** the N x shadow raster (internal resolution 2x-4x) and the widescreen wide buffers, for polygons and sprites. 1x VRAM never changes, so game logic, framebuffer effects and readbacks are untouched; at 1x and 4:3 a pack has no visible effect.
- **Sampling:** at each shadow sample's UV (16.16 when perspective-correct, 8.8 affine), offset half a sample. Nearest, or bilinear when the screen filter is Bilinear. Clamped to the primitive's own texel box, so neighbouring textures in a sheet never bleed in. Transparency and the semi-transparency bit come from the nearest pixel's alpha (below 64: a hole; below 192: semi-transparent), so cut-out edges stay hard. The colour is modulated, dithered (polygons) and blended exactly as the texel would be.

- **Loading (async):** choosing a pack queues its folder walk on a worker pool (1-4 threads); until the index is in, nothing is replaced. Each upload whose texture the pack has (`Controller::prefetch`, from `texSource`, for each colour mode) queues that PNG's decode, so a room's files decode while the room loads; a lookup of a file not yet decoded queues it too and draws the original. Finished work is taken by the game thread at its next lookup, tagged with the pack's generation (results for a pack since switched away from are dropped). Decoded pictures stay until the pack changes. `PS1_TEXTURE_PACK_SYNC=1` decodes inside the lookup instead (the old behaviour; tests and comparisons).
- **Measuring:** `[texrep]` every 600 VBlanks counts textured primitives looked up, in a source, *in the pack* (the pack has their key), *ready* (decoded) and *drawn replaced* (a draw path used it). `PS1_FRAME_TIMES=1` logs `[frametime] v=<vblank> ms=<game-thread wall time since the last VBlank> pack=<ms of it on pack work>`.

Measured (2026-12-08, 16:9, 3x, a generated 4x pack of all 737 keys dumped in the Wine Cellar and the first fight, `tools/texture_pack.py procedural`, in an ignored folder):

- **Room entry** (loading the Wine Cellar save, speed 1, `PS1_FRAME_TIMES=1`): decoding on the game thread (`PS1_TEXTURE_PACK_SYNC=1`, the old way) made the entry VBlank 116 ms, 75 ms of it decoding, and 155 ms of pack work over the run. Async: worst VBlank 41 ms (the game's own 30 fps rhythm plus host noise; the same in both runs outside the entry), 0.5 ms of pack work on the game thread over the whole run.
- **Coverage:** of the textured primitives whose key the pack holds, 99.9% were drawn replaced (the rest: the frames before their decode finished); every primitive with a ready replacement was drawn with it by some path (polygons and sprites, N x shadow and wide buffer): Wine Cellar 616797 of 616797, first fight 1008336 of 1008336. Primitives in a source but not in the pack (13%) are keys the dump runs never saw.

Cost (Wine Cellar, battle mode, 3x, `PS1_PRESENT_TIMING=1`): the shadow pass took 6.2 ms per VBlank with pack None and 7.1 ms with the test pack replacing most of the room (about 8% more per polygon). Lookups run on every textured primitive only while dumping or with a pack chosen.

## Disc dumper

`python -I tools/dump_textures.py <disc image> [--files ZONE009.ZND,.TIM] [--out DIR] [--verify N]` reads the disc with `tools/extract_disc.py`'s reader (any format the runtime reads) and finds every TIM in the chosen files (default: every `.TIM` and `.ZND`), by strict TIM validation. It writes `<key>.png`, `<key>.tim` (the disc's bytes) and `index.tsv` to `game_assets/texture_disc_dump/`.

- **TIM:** 4/8/15-bit, one PNG per palette of its CLUT (`<tex>_<clut>`), or a grey index picture (`<tex>`) without one.
- **ZND** (a zone's textures): its TIM section holds length-prefixed 15-bit TIMs, one per VRAM upload, i.e. 4-bit texture pages and CLUT rows. Which CLUT a polygon uses is in the room's MPD, so a page is written as a grey 4-bit index picture named by its runtime `<tex>` key. ZONE009.ZND's five Wine Cellar pages give exactly the keys the runtime dumped there; such a PNG, painted and scaled, works in a pack as an any-CLUT replacement.
- **Round trip:** every TIM must re-encode byte-identically, and every PNG must decode back to the texels it was made from. Whole US disc: 784 TIMs in 261 files, 492 distinct pictures, 0 failures.
- **Rooms (MPD):** a ZND's header lists its rooms' MPD files (`ZndHeader`: offset and length of a table of `{LBA, size}`). An MPD (`MpdHeader`) starts with its room section, which starts with 24 section lengths; the first section is the geometry: `groups u32`, a 64-byte header per group, then per group `triangles u32, quads u32` and the polygons, 32 bytes (quads 40): vertex 1 (3 x s16), vertices 2 and 3 (3 x s8 offsets each), four colour/UV words with the GP0 command (0x34-0x3F, textured) at +15, U/V bytes at +19/+23, +24/+25, +28/+29 (+35/+39 for a quad), the CLUT word at +26 and the texture page at +30. All 421 MPDs on the US disc that have geometry parse to exactly its length (91 have none). For each (page, CLUT) pair the dumper decodes the ZND page through the CLUT row the ZND uploads there: exact `<tex>_<clut>` pictures, the runtime's keys. All 13 room keys the runtime dumped in the Wine Cellar (2026-12-08) are among ZONE009's.
- **Models:** each model's texture is one LoadImage (rood-reverse BATTLE.PRG `30DB0.c`), so its key is computable:
  - **WEP** (weapons, `OBJ/*.WEP`, and the blade and shield inside each `MAP/*.ZUD`): after the model (`"H01"`, 8 bytes, `size u32`, size bytes): `size u32, 1, w/2, h/2, colours (48 or 96)`, the palette part all materials share (16 or 32 colours), 7 material palettes (32 or 64), then 8-bit texels uploaded as (w/2) x 32 words.
  - **SHP** (characters, `OBJ/*.SHP` and each ZUD's model): `"H01"`, 8 bytes, 0xE8 bytes of texture-map overlays, `size u32` and the model, then 4 bytes and a length-prefixed animation block, then `size u32` (4: the texture is another model's), `flags, w/2, h/2, n`, n x 4 bytes of CLUTs and the texels, uploaded as (w/2) x h words, 8-bit if flags bit 0, else 4-bit.
  - Pictures are named `<tex>` (any CLUT): the game builds the CLUT row at run time (a weapon's material), and an 8-bit key's CLUT hash covers 256 words of which the file holds 48-96. Drawn through the file's first palette.
  - **Same keys as the runtime:** Ashley's texture (f9cb26653aea4d39) is `OBJ/00.SHP`; the weapon in the Wine Cellar run (95860e76b39dec9f) is `OBJ/10.WEP` (and 11 ZUDs).
- **Round trip:** every model's texture section (header, palettes, texels) re-encodes byte-identically, and every picture decodes back to its texels.
- **Names:** `index.tsv`'s `what` column says what each file is (zone, room, weapon or character file); `tools/texture_pack.py index` joins it with runtime dumps. rood-reverse keeps no weapon or character names (its asset YAML holds only identifiers), so names are files except where a runtime match settles one (00.SHP is Ashley).
