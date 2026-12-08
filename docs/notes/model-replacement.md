# Model dump and replacement

ROADMAP "Texture and model replacement, with dumpers", model increment 1: weapons, the simplest rigid case. Pack author guide: [../texture-packs.md](../texture-packs.md) section 5. Code: `runtime/gpu/model_replace.h` / `src/gpu/model_replace.cpp` (glTF loading, WEP parsing, the GTE capture), `GPU::modelPoly` / `drawModel` / `rasterModel` in `src/gpu/gpu.cpp`, the pack index in `src/gpu/texture_replace.cpp` (`models/`), `tools/dump_models.py` (disc dumper), `tools/make_test_model.py` (the committed test model). Tests: `ps1Test/runtime/test_model_replace.cpp`. glTF is read with cgltf (MIT, `ps1recomp/third_party/cgltf/`).

Dumps stay out of the repo (`game_assets/model_dump/`, ignored). The only model in the repo is the procedurally lathed sword in `assets/texture_packs/test-checker/models/`; its buffer is embedded in the `.gltf` (a data URI), because `.bin` is a disc-image extension the repo never takes.

## Key

A weapon is named by its texture's key, the `<tex>` name the texture dump uses (`texture-replacement.md`): the hash of the texels it uploads, which is computed from the WEP file by the dumper and from the upload by the runtime. `tools/dump_models.py` found no two weapons on the US disc that share a texture key but differ in mesh (418 weapons, 106 keys: the same blade is in many ZUDs). The pack file is `models/<key>.gltf` (or `.glb`).

## WEP format

Measured on the disc; every WEP's face list parses to exactly the texture section's start (rood-reverse's `WepModelOffsets` confirms the section offsets).

- `"H01\0"`, bones `u8`, groups `u8`, triangles `u16`, quads `u16`, faces with another mode `u16`, then from 0x10 a 0x30-byte pad and four section offsets (from 0x10): texture, groups, vertices, faces. Bones (16 bytes: length `s32`, parent `s8`, group `s8`, ...) start at 0x50. Every weapon on the disc has 3 bones: a root (length 0), the grip, the blade (the grip's child).
- A group is `{bone s16, end vertex u16}`; a vertex `{x, y, z, 0}` (`s16`) in its bone's space. A bone's origin is its parent's plus (-parent length, 0, 0): with that, the guard meets the grip (the dump's wireframe).
- A face is `{kind (0x24 triangle, 0x2C quad), size (16, 20), flags, 0}`, vertex indices times 4 (`u16`), then UV byte pairs, one per vertex. Quads are in the GPU's order (0,1,2 and 1,3,2). Flags bit 0: drawn from both sides. The game's faces are clockwise seen from outside in its axes (78% of single-sided faces face away from their group's centre when read counter-clockwise), so the glTF reverses them.
- **In RAM** (found at run time): the game keeps the file from offset 0x10 (the magic and counts are gone) and turns the section offsets into KSEG0 pointers; the texture section is no longer there after its upload. The Wine Cellar sword's block is at 0x11E9D0 in both the Wine Cellar and the first fight.

## Dump (`tools/dump_models.py`)

`python -I tools/dump_models.py <disc image> [--files 10.WEP] [--out DIR] [--verify]` writes `<key>.gltf`, `.bin`, `<key>.png` (the texture through the first material palette, as `dump_textures.py` draws it) and `index.tsv` (file, offset, key, vertex and triangle counts, what it is).

- **Space:** glTF metres, +Y up: glTF (x, y, z) = 0.01 x game (X, -Y, -Z) (a half turn about X keeps the handedness). The hand holds the weapon at the origin; the blade runs along +X.
- **Skin:** a joint per bone (`bone0`, `bone1`, ... at its origin, the WEP's hierarchy), each vertex on its bone's joint with weight 1, inverse bind matrices undoing the origins (the bind pose is the model space). Unshared vertices with the face normal; a material for one-sided and one for two-sided faces; nearest sampling.
- **Check:** every weapon's glTF is read back and compared with the source: triangle count, every corner's position, the bounds. Whole US disc: 418 weapons, 0 failures.

## Runtime

### Finding the weapon and its transform

1. **GTE capture (`gtecap`):** while the pack has models, every `doRTPS` records its SXY word with its input vector and the GTE state that projected it (rotation, translation, H, OFX/OFY, the widescreen squeeze), in two tables (by word and by input vector). A state is stored once per change and identified by an id; entries older than 3 VBlanks don't match.
2. **The weapon's polygons:** `texLookup` keeps the primitive's texture key. A textured polygon whose key has a model in the pack goes to `modelPoly` (from `shadowTriangle`, so only when a display-only pass runs).
3. **Its WEP in RAM:** the first time, a vertex word of the polygon gives its input vector; RAM is searched for that `{x, y, z, 0}` record, and back from it for a block whose pointers put the record inside its vertex list and whose sections parse. Cached per key (retried a second later if not found).
4. **Its bones:** the vertex's input vector says which bone it is on; that bone's transform is `R (m - origin) + TR` with the vertex's GTE state. Each other bone's state is the one most of its vertices' input vectors were last projected with (at least half of them, the same H and screen offset, the origin within 64 units of the known bone's).
5. **Measured** (Wine Cellar and the first fight, `PS1_MODEL_LOG=1`): the grip and blade bones' translations agree to within 3 units once the origins are applied, so the origins are right; but the blade's matrix is the grip's turned about 15.5 degrees about Z (constant over the frames), with a non-uniform scale shared by both (column norms 0.49 / 0.45 / 0.45 in the fight; the weapon grows from 0.07 to that as battle mode draws it). So the bones are posed separately at run time: the replacement is skinned per bone rather than drawn with one rigid matrix.

### Drawing

- **Where:** at the first of the weapon's polygons in the ordering table (its depth there), once per instance per ordering table (a polygon whose bone's GTE state is already drawn belongs to it). Ashley's hand, drawn later, covers the grip as it does the original's.
- **Which targets:** the N x shadow (squeezed X, as the GTE drew) and the wide buffer (unsqueezed X), the same display-only passes as texture packs. 1x VRAM gets the original weapon, so game logic and readbacks are unchanged; at 1x and 4:3 the window shows the original.
- **Raster:** per vertex `c = R v + t` (a skinned vertex blends its joints' matrices by weight; an unskinned mesh follows the first bone with geometry, the grip), projected as the GTE does (`OFX + H x / z`, the squeeze, the draw offset, half a pixel up-left like Clean geometry). Triangles are drawn from both sides with a z-buffer of the model's own (nearer wins), perspective-correct UV, the glTF base-colour texture (nearest, or bilinear with the Bilinear screen filter; repeat), alpha below 0.5 a hole. Colour: texel x base colour x the game's colour for the polygon (`/128`, as the GPU modulates) x a shade of 0.55-1.0 by how much the surface faces the eye. No near-plane clipping (a triangle with a vertex behind the eye is skipped).
- **The original's polygons:** left out of the wide buffer; in the N x shadow their blocks are made current (filled with their 1x pixel, i.e. what was under them) and their 1x pass re-tags them, so the shadow keeps showing the replacement and the background around it.

### Measured (2026-12-08, 3x, `PS1_MODEL_LOG=1`)

- Wine Cellar, entering battle mode: the WEP found at 0x11E9D0, every weapon polygon left out (0 without a transform).
- First fight: 4:3 150 instances in 2600 VBlanks, 4828 original polygons left out, 0 without a transform; 16:9 166 / 5332 / 63. A polygon none of whose vertices finds its transform (a squeezed word that collides with another vertex's) is left out too when its model is already drawn in that ordering table.
- A bone whose state can't be resolved follows the anchor and takes the state of its first polygon, so its other polygons don't draw the model again.
- The WEP search skips a vertex at (0,0,0) (it matches all over free RAM) and is capped at about 4 M block checks per try.

## Limits and next steps

- Weapons only. Characters (SHP: animated skeletons, 4-bit textures shared between models) and rooms (MPD) are the next increments; the per-bone path here is the start of skinning against the game's own bone matrices.
- Model loading runs on a pack worker; a model is ready a frame or two after its first polygon is drawn (the original shows meanwhile).
- The WEP search scans 2 MB of RAM once per weapon (a few ms); a weapon loaded at another address keeps the cached geometry (same key, same file).
- Lighting is an approximation (the polygon's colour and a view-facing shade), not the game's light matrix.

## Characters (SHP), increment 2

- **Key:** `shpKey` hashes (seed 0x534850) the 16-bit words from the bones to the faces, then each face's vertex fields; `tools/dump_models.py` computes the same from the file. Ashley (OBJ/00.SHP) is `df3a17818aa91039`. The pack file is `models/<key>.gltf`.
- **In RAM:** the file from 0xF8 (`parseShpBlock`), found by a polygon's vertex (`findShp`, rechecked once a second, searches backed off per texture key).
- **Posing:** each bone's GTE state is found by walking the states around the anchor polygon's (a state's first input vectors name its bone; one instance's bones come in group order). A bone with no state follows its parent. The glTF's inverse bind matrices (per `bone<N>` joint) bind the mesh in any pose. A bone with geometry the game does not draw is left out. A paused game (no GTE) redraws the last live frame's instances.
- **Fading characters:** the polygon's semi-transparency mode is applied per pixel.
- **Normals** go through R's cofactor matrix (right under the non-uniform battle-mode scale); this also applies to weapons.
- **Test mannequin (not committed):** `python -I tools/make_test_model.py --mannequin` builds a procedural mannequin (a capsule per bone) for Ashley into the ignored `game_assets/texture_packs/test-mannequin/models/`; its skeleton (bone lengths, which bones carry vertices) is read from the user's own disc dump (made from `ISO/` if missing), so it is never shipped. Use it with `PS1_TEXTURE_PACKS_DIR=game_assets/texture_packs PS1_TEXTURE_PACK=test-mannequin`. The committed `test-checker` pack has only the procedural sword.
- **Known limits:** a walk that stops early leaves some bones hidden for that frame; the paused redraw is keyed on screen words and is not gated on "no GTE this VBlank" (reviewer note, not fixed).

## Rooms (MPD), increment 3: dumper and round trip

`python -I tools/dump_models.py <disc> --kinds room [--files ZONE009.ZND] [--room-sample N]` (rooms are in the default kinds too) writes `game_assets/model_dump/rooms/<key>.gltf` + `.bin`, and every texture the room samples as `<tex>_<clut>.png` (the texture dump's keys, so a pack's texture replacements and a room's glTF refer to the same pictures). Code: `tools/mpd_model.py` (parse, glTF, reload check, a small software renderer used for contact sheets).

- **Key:** `<key>` hashes the room's geometry section (16-bit words, seed 0x4D5044, `dump_textures.hash_words`). The pack file would be `models/room_<key>.gltf`; the runtime half is not written yet.
- **Polygon record** (restated in `tools/mpd_model.py`'s docstring): vertex 1 is 3 x s16 in game units, vertices 2, 3 (and 4 for quads) are 3 x s8 offsets **in units of 8** from vertex 1. The unit was measured: at 8 the Wine Cellar's 3900 polygon corners collapse to 1298 distinct points (2700-3100 at any other unit), and the software render of MAP009 (contact sheet `C:/tmp/mpd_model.png`) is a coherent room with its torch, beams and doorway. Colours are per vertex (`/128` as the GPU modulates), UVs are texel bytes within the 256 x 256 page; the CLUT word is at +26 and the page word at +30.
- **Groups:** 64-byte header, bytes 32..49 a 3 x 3 s16 matrix (4096 = 1.0). Only 6 groups on the whole US disc are not identity (not applied; the headers are in the glTF node's `extras`). That is where moving parts (doors, lifts) probably live, and needs a look before the runtime half.
- **Space and winding:** as the weapons (0.01 x (X, -Y, -Z), GPU quad order, faces reversed). Materials: one per (texture page, CLUT), `alphaMode MASK`, double sided; semi-transparent polygons (command bit 1) are not distinguished yet.
- **Round trip (whole US disc):** 421 rooms parsed (the 91 empty MPDs are skipped), each written to glTF, read back as a loader would and compared corner by corner (integer position, colour, texel UV through the picture's rectangle): 0 failures. `python -I tools/dump_models.py <disc> --verify` runs it with the weapons and characters.

### Runtime plan (not done)

1. **Where the geometry is in RAM:** the room section's geometry is read by the battle overlay's room drawing; find the group pointer table with the same recipe as WEPs (search RAM for a known polygon's `{v1, offsets}` record, e.g. the first polygon of the group with the largest count), and verify with the key (hash the section from RAM; the file's section is copied unmodified, as the WEP's was except pointers).
2. **Matching:** at room load, hash the geometry section; if `models/room_<key>.gltf` exists, remember its replacement. Rooms are static, so no GTE capture or per-bone work is needed: the GTE state of a polygon's vertex (rotation, translation, H, offsets) is the camera, and one state per frame is enough. Take it from the room polygons' own RTPS captures (`gtecap`), as the weapon path does for its anchor bone.
3. **Drawing:** the weapon raster path (`drawModel` / `rasterModel`) already draws skinned meshes with a z-buffer into the N x shadow and the wide buffer. A room is the same with one matrix; the differences are size (tens of thousands of triangles: bin them by tile or cull by the camera first), and the original room polygons must all be left out (their texture keys are the room's, so `texLookup` can tell). The game's per-tile visibility (section 0x11: geometry ids hidden per tile and view) must be applied to the replacement too, or walls the game hides will cover the view; the original's polygons the game submits are the truth, so the practical way is to draw a replacement polygon only when one of the original polygons of its group id was submitted this frame.
4. **Test pack:** a procedural replacement for the Wine Cellar needs no game data if it is generated from the room's footprint measured by the user's own dump (as `make_test_model.py --mannequin` does for Ashley's skeleton) and kept in ignored `game_assets/`; the committed `test-checker` pack would only carry a data-URI box room.
