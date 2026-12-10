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
- The WEP search scans 2 MB of RAM once per weapon (a few ms before 2026-12-09, see "RAM-scan cost" below); a weapon loaded at another address keeps the cached geometry (same key, same file).
- Lighting is an approximation (the polygon's colour and a view-facing shade), not the game's light matrix.

## Characters (SHP), increment 2

- **Key:** `shpKey` hashes (seed 0x534850) the 16-bit words from the bones to the faces, then each face's vertex fields; `tools/dump_models.py` computes the same from the file. Ashley (OBJ/00.SHP) is `df3a17818aa91039`. The pack file is `models/<key>.gltf`.
- **In RAM:** the file from 0xF8 (`parseShpBlock`), found by a polygon's vertex (`findShp`, rechecked once a second, searches backed off per texture key).
- **Posing:** each bone's GTE state is found by walking the states around the anchor polygon's (a state's first input vectors name its bone; one instance's bones come in group order). A bone with no state follows its parent. The glTF's inverse bind matrices (per `bone<N>` joint) bind the mesh in any pose. A bone with geometry the game does not draw is left out. A paused game (no GTE) redraws the last live frame's instances.
- **Fading characters:** the polygon's semi-transparency mode is applied per pixel.
- **Normals** go through R's cofactor matrix (right under the non-uniform battle-mode scale); this also applies to weapons.
- **Test mannequin (not committed):** `python -I tools/make_test_model.py --mannequin` builds a procedural mannequin (a capsule per bone) for Ashley into the ignored `game_assets/texture_packs/test-mannequin/models/`; its skeleton (bone lengths, which bones carry vertices) is read from the user's own disc dump (made from `ISO/` if missing), so it is never shipped. Use it with `PS1_TEXTURE_PACKS_DIR=game_assets/texture_packs PS1_TEXTURE_PACK=test-mannequin`. The committed `test-checker` pack has only the procedural sword.
- **Known limits:** a primitive the game drew before the first room polygon of the frame is painted over by the carried groups (as before for the whole room); a group new this frame paints over what was drawn before its polygon. The log prints the first 40 draws only.

### SHP/WEP in a field scene with several packs (2026-12-09 check)

Report: Wine Cellar with `test-mannequin` and `test-room` on replaced only the room. **Not reproduced.** Measured from the `wine-cellar` fixture (save state and `--no-state`, `--strict-state`), 2x, 3x and 4x, 1x with 16:9, and the packs in four orders (`test-mannequin|test-room`, `test-room|test-mannequin|test-checker`, ...): every run logs `[modelrep] SHP df3a17818aa91039 at RAM 0x122890 (255 vertices, 24 bones)`, `[modelpack] ready df3a17818aa91039.gltf` and about 28 `character ... 21/24 bones posed` lines; with two Circles (battle mode) and `test-checker` on, `95860e76b39dec9f: WEP at RAM ...`. Checked and found sound: the SHP key (unchanged since merge 48: it hashes bones, faces and vertex fields, not texels or UV pairing, so the merge 107/109 parser fixes do not move it, and the pack file name still equals the runtime key), `mergeIndex` (models and rooms of every pack are kept; new test `TextureReplaceTest.ModelsSurviveMergingPacks`), the source-map state load. The weapon key `95860e76b39dec9f` is still what `dump_models.py` writes for that weapon (the weapon key is the texture key, and merge 109's UV/CLUT change did not alter it).

What can still make the SHP silent, by design: at 1x with 4:3 no display-only target draws, so `modelPoly` is never reached (not even the room); a pack folder the game cannot see (`game_assets/texture_packs` was not a pack root: only `PS1_TEXTURE_PACKS_DIR` found `test-mannequin`; it now is, beside `texture_packs/` and `assets/texture_packs/`); a pack list with a separator other than `|`; a weapon is drawn only in battle mode. The `[modelrep] SHP ... at RAM` line now says "(the packs have no models)" when none are indexed. If it recurs, send the run's `[texpack] pack '...': N models` lines and the `SHP` lines.

Regress `shp-wep-field` (Wine Cellar fixture, 3x, `test-mannequin|test-room|test-checker`, two Circles) asserts the SHP match with its counts (255 vertices, 24 bones), the WEP match (3 bones), both packs ready and at least 20 of 24 bones posed. It needs the local mannequin (`python -I tools/make_test_model.py --mannequin`). Contact sheet (not committed): `C:/tmp/model_shp_field.png`: original and replaced Wine Cellar at 1x and 3x; the mannequin sits on Ashley's pose (feet on the floor, no offset); at 1x the game's own picture is unchanged by design.

## Rooms (MPD), increment 3: dumper and round trip

`python -I tools/dump_models.py <disc> --kinds room [--files ZONE009.ZND] [--room-sample N]` (rooms are in the default kinds too) writes `game_assets/model_dump/rooms/<key>.gltf` + `.bin`, and every texture the room samples as `<tex>_<clut>.png` (the texture dump's keys, so a pack's texture replacements and a room's glTF refer to the same pictures). Code: `tools/mpd_model.py` (parse, glTF, reload check, a small software renderer used for contact sheets).

- **Key:** `<key>` hashes (seed 0x4D5032, `dump_textures.hash_words`) the group count, each group's polygon counts and each polygon's corners (vertex 1 and the offsets, bytes 0..11, a quad's fourth offset, bytes 32..34): `mpd_model.stable_words`. Not the whole section: the game rewrites the CLUT and texture page words of every polygon in RAM after loading (1300 of the Wine Cellar's), scrolls the UVs of some polygons (water, flame) and writes the group headers' matrices, so a whole-section hash differs between the disc and memory (measured with RAM dumps of the Wine Cellar). The corners match: the key from the RAM section equals the dumper's. The pack file is `models/room_<key>.gltf`.
- **Polygon record** (restated in `tools/mpd_model.py`'s docstring): vertex 1 is 3 x s16 in game units, vertices 2, 3 (and 4 for quads) are 3 x s8 offsets **in units of 8** from vertex 1. The unit was measured: at 8 the Wine Cellar's 3900 polygon corners collapse to 1298 distinct points (2700-3100 at any other unit), and the software render of MAP009 (contact sheet `C:/tmp/mpd_model.png`) is a coherent room with its torch, beams and doorway. Colours are per vertex (`/128` as the GPU modulates), UVs are texel bytes within the 256 x 256 page; the CLUT word is at +26 and the page word at +30.
- **Groups:** 64-byte header, bytes 32..49 a 3 x 3 s16 matrix (4096 = 1.0). Only 6 groups on the whole US disc are not identity (not applied; the headers are in the glTF node's `extras`). That is where moving parts (doors, lifts) probably live, and needs a look before the runtime half.
- **Space and winding:** as the weapons (0.01 x (X, -Y, -Z), GPU quad order, faces reversed). Materials: one per (texture page, CLUT), `alphaMode MASK`, double sided; semi-transparent polygons (command bit 1) are not distinguished yet.
- **Round trip (whole US disc):** 421 rooms parsed (the 91 empty MPDs are skipped), each written to glTF, read back as a loader would and compared corner by corner (integer position, colour, texel UV through the picture's rectangle): 0 failures. `python -I tools/dump_models.py <disc> --verify` runs it with the weapons and characters.

### Runtime (increment 2, done)

- **Where it is in RAM:** the section as loaded, unmodified apart from the fields above (the Wine Cellar's, 53796 bytes, at 0x174DB0 in the first room). `findRoom` scans RAM for a section that parses (4-byte aligned; every polygon with the GPU command byte at +15) and whose key the pack has; the bound section is re-hashed once a second (the game loads another room in its place) and searched for again, once a second, while none is bound; a bound room none of whose polygons is seen for two seconds is dropped (another copy may be the one in use). A polygon is the room's if at least two of its corners were projected with one GTE state and are all room vertices (not (0,0,0)); after the first in a frame the state must equal the camera's. Rooms keys come from the pack's index (`Controller::roomKeys`; `models/room_<16 hex>.gltf`).
- **Matching a polygon:** the GTE capture (`gtecap`, as the weapons) gives each projected vertex's input vector; a polygon whose projected corners are all vertices of the bound room (and at least one was) is the room's. Game space is the glTF's (the loader converts), so a vertex's input vector is also its model-space position.
- **Drawing:** the groups submitted in the previous VBlank (`RoomBind::curSeen`, carried) are drawn at the first room polygon of this one, so what the game draws later (characters) is not painted over by a late group; a group first seen this frame draws when its polygon shows up (one frame of latency). Meshes with no group go with the first group drawn each VBlank (a load warning names them). `roomZDrop` (reset, load state, unbind, room change) clears the carried set. `ModelInst::group` limits `rasterModel` to one group's meshes; the room's 1/z buffer is made by the first draw of a VBlank and kept by the rest, so the later depth tests are unchanged.
- **Test pack:** `assets/texture_packs/test-room/` (`python -I tools/make_test_room.py`; `PS1_TEXTURE_PACK=test-room`): a procedural room for the Wine Cellar's Entrance to Darkness (key `8811e30267632754`, MAP009.MPD): yellow and cyan floor tiles, a low magenta wall, six grey pillars, 500 triangles, one checkerboard texture with the key printed on it. Its only game-derived facts are the key and the footprint (the floor box, X -256..1024, Z -128..2432, Y 0). Regress checkpoints `room-pack-off` and `room-pack-on` (3x, from the wine-cellar fixture) count test-room-coloured pixels in the 3x shots. Tests: `ModelRepRoom.*`, `ModelReplaceTest.DrawsTheReplacementRoomInsteadOfItsPolygons`.
- **Left (not done):**
  - **Depth:** the room is drawn behind everything the game draws later, so a prop standing behind a wall of the replacement is drawn in front of it. Sorting the replacement's triangles into the ordering table (or a z-buffer shared with the game's own geometry) fixes it.
  - **Near plane:** triangles with a vertex behind the eye are skipped, not clipped (as for weapons), while the originals under them are still left out: holes near the camera in rooms with large triangles.
  - **Moving parts:** the six groups with a non-identity matrix (doors, lifts) are drawn at rest; they need their group matrix at run time (the game writes it into the header in RAM).
  - **Semi-transparency** (command bit 1) and animated UVs of the original are not applied to the replacement.
  - **Speed:** a 500-triangle room costs little; a room of tens of thousands of triangles needs tile binning or culling by the camera first (every triangle is projected and rastered each frame).
  - **Camera state:** the first room polygon's GTE state is taken for the whole frame; rooms drawn with more than one camera state (none seen) would need one per group.

### Rooms: depth ordering and near-plane clip (increment 4)

The replacement room keeps a 1/z buffer per display-only target (`GPU::roomZ_`, `modelrep::depth::Buffer`) over the draw area. Triangles the game draws later in the same VBlank get per-vertex 1/z from the GTE captures (`GPU::primDepth`: found by screen word, believed only if the capturing state reprojects the vector within 2 px, never a hit of the room's own camera state) and `rasterShadow` skips samples where the room is nearer (`depth::hidden`, 0.4% bias so flat shadows show). 1x VRAM is untouched. Replacement triangles are clipped to camera z >= 8 (`clip::nearPlane`) instead of dropped. `PS1_ROOM_LEGACY=1` restores the old drawing for A/B pictures. Replacement weapons and characters (`rasterModel`, not rooms) are tested against the same buffer, only when their GTE state has the room camera's H/OFX/OFY (a menu's model has its own), and only for a room drawn earlier in the same VBlank (test: `RoomHidesAFartherReplacementWeapon`).

Depth for replaced characters and weapons (increment 5, 2026-12-09): `rasterModel` (no `shared`) reads the room buffer, per sample, `depth::hidden` as for game primitives (tests `RoomHidesAFartherReplacementWeapon`, with and without a VBlank between room and weapon). A buffer is live only in the VBlank it was made and for the room still bound (`Buffer::key`, `GPU::roomZIsLive`); a room change, unbind, `reset()` or `loadState` voids it and the room's drawn mark (`roomZDrop`), so no old room's depth is used in the first frame after. Tests: a state loaded after the room, and a room polygon after a VBlank split (the room is drawn again with a fresh buffer and the weapon after it is tested). The runtime SHP/WEP parser (`parseWepBlock`/`shpKey`) reads vertices and keys only, never UV pairs (UVs come from the glTF), so the one-place-ahead UV pairing of `first_boot_stills.cpp` / `tools/dump_models.py` does not apply to it.

Left: a frame whose lists split across a VBlank: the room is drawn again at V+1 by its next polygon (a fresh buffer), so characters already drawn in V+1 before that polygon are painted over and are not tested (liveness is per VBlank; a display-flip / ordering-table boundary would fix it); primitives the game draws before the room's first polygon are still painted over by the room (they would need per-pixel depth of earlier primitives; the room is drawn at its far end so it is rare); sprites/rects get no depth test; the buffer is cleared in full each frame (about 20 MB at 8x). The weapon/character camera gate compares H/OFX/OFY only: its GTE state has its own rotation and translation, so R/TR cannot be compared with the room camera's.

### Rooms: visibility per group (increment 6, 2026-12-09)

The game hides room geometry per tile and view (MPD section 0x11), so it submits only some groups' polygons each frame. The replacement now follows that:

- **Dumper:** `tools/mpd_model.py gltf_of` writes a node `group<N>` per non-empty group (N = the MPD group index), each with its own mesh (a primitive per page and CLUT; materials shared). Group headers and polygon counts are in the root `extras.vagrant_story`. The reload check goes group by group (whole US disc: 421 rooms, 0 failures). `tools/make_test_room.py` writes the same naming (floor = group 31, props 23, walls and a ceiling = group 20, which the game hides from the Wine Cellar entrance view).
- **Packs without group names** (a mesh whose node is not `group<N>`) load as before: the whole room at its first polygon.
- **Loader:** `Mesh::group` from the node name; `Model::hasGroups`.
- **Mapping:** `parseRoom(.., withGroups=true)` fills `Room::groupOf`; `findRoom` parses candidates without it, checks the key, and re-parses only the match with it (the RAM scan stays cheap). Keys: the sorted corner triple of every triangle (a quad: all four triples) and every edge (sorted pair). `roomPoly` looks up the corners the GTE capture found: three give the triple, and if that misses the three edges (accepted only if an edge is in exactly one group, or in a group already known); two give the edge (the same rule). A polygon that matches no group returns false, so the original draws.
- **Drawing:** the groups submitted in the previous VBlank (`RoomBind::curSeen`, carried) are drawn at the first room polygon of this one, so what the game draws later (characters) is not painted over by a late group; a group first seen this frame draws when its polygon shows up (one frame of latency). Meshes with no group go with the first group drawn each VBlank (a load warning names them). `roomZDrop` (reset, load state, unbind, room change) clears the carried set. `ModelInst::group` limits `rasterModel` to one group's meshes; the room's 1/z buffer is made by the first draw of a VBlank and kept by the rest, so the later depth tests are unchanged.
- **Tests:** `ModelRepRoom.MapsAPolygonToItsGroup`, `ModelRepLoad.ReadsAGroupFromANodeName`, `RoomGroupsSeenLastFrameDrawFirst`, `ModelReplaceTest.DrawsOnlyTheRoomGroupsTheGameSubmitted` (a group whose polygon was not submitted is not drawn).
- **Measured (Wine Cellar entrance, the full dump as a pack, 3x):** whole room drawn: the near walls and ceiling fill the view; per group: the floor, props and far walls show as the original does (about 17 of 50 groups drawn per frame).
- **Known limits:** a primitive the game drew before the first room polygon of the frame is painted over by the carried groups (as before for the whole room); a group new this frame paints over what was drawn before its polygon. The log prints the first 40 draws only.

## RAM-scan cost (2026-12-09)

`PS1_PROFILE=1` has a `modelscan` stage (game thread; it is inside `gpu`, not extra): the time in `findRoom`/`findShp`/`findWep` and the rechecks (`parseRoom` of the bound room, `parseShpBlock` of a bound character), ms per VBlank. Scenes (3x, test-mannequin|test-room|test-checker, `PS1_PROFILE_SECS=1`; frames over the whole run; the p95 is the median of the one-second windows' p95s; max is the worst single VBlank). Another worker was running game copies, so the maxima carry some noise (each scene's before/after were run back to back).

| Scene (checkpoint) | Frames | Before avg / p95 / max | After avg / p95 / max |
| --- | --- | --- | --- |
| Wine Cellar field + fight (`shp-wep-field`) | ~950 | 0.100 / 0.27 / 1.07 | 0.040 / 0.10 / 0.54 |
| First fight (`rumble-fight`, short) | ~175 | 0.259 / 0.75 / 2.97 | 0.070 / 0.28 / 0.36 |
| Zone change (`warp-snowfly`) | ~3150 | 0.012 / 0.01 / 3.21 | 0.004 / 0.09 / 0.38 |
| Packs off (all three) | 7000-27000 | 0.000 / 0.00 / 0.00 | (unchanged: nothing scans) |

Before: the average was within budget (0.3 ms) but single frames reached 1-3 ms. A per-function timer showed two causes:

- **`findShp` / `findWep`**: the time was `std::search` for the 8-byte vertex record over the 2 MB RAM (0.4-3 ms per attempt; a texture key's attempt, one per VBlank, backed off 1-30 s per key, and every room texture key tries once). Now `findRecord` compares the aligned words (SSE2, 16 bytes a step, then a scalar tail): the same aligned positions in the same order, so the same block is found. An attempt costs about 0.1 ms plus the block checks.
- **`findRoom`**: one pass over 2 MB took 0.8-1.7 ms, once a second while no room is bound (e.g. any zone the pack has no room for). Now `findRoomSlice` does 256 KB a VBlank (eight VBlanks a pass, the first match in address order, as before); the next pass starts a second after the end of the last. A room appears at most 7 VBlanks later than before.

Tests: `ModelRepScan.WepFoundAtEveryWordOffsetAndNearTheEnd` (the block at each lane offset of the vector loads and at the end of RAM, with an unaligned decoy), `ModelRepScan.RoomSlicesFindTheFirstMatchLikeOnePass` (slices of 4 bytes to 4 KB find the first of two copies; More / NotFound bookkeeping). Not done: skipping scans by RAM write epochs (the interpreter has none; the code epoch is only bumped by CD DMA and state loads), nor caching found addresses (the existing per-key caches already do).
