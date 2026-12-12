# Making a texture pack

A texture pack replaces the game's textures with your own pictures at a higher resolution. The game's own VRAM never changes, so a pack can't break the game: it only changes what the window shows at an internal resolution of 2x or more, and in widescreen. How it works inside: [notes/texture-replacement.md](notes/texture-replacement.md).

**Never share or commit the game's textures.** Dumps are pictures of Square Enix's art taken from your own disc. They stay on your machine (`game_assets/` and `texture_packs/` are ignored by git). A pack you publish should hold only your own paintings, never the dumped pictures or traces of them.

## 1. Find out what to replace

Every texture has a **key**, a name made from the texture's contents: `<tex>_<clut>` (16 + 8 hex digits). The same texture has the same key in every run, room and VRAM position.

- **Runtime dump:** run the game with `PS1_TEXTURE_DUMP=1` (or the debug menu's Actions page, "Dump textures") and play through what you want to cover. Each texture the game draws is written once to `game_assets/texture_dump/<key>.png`, as the game shows it (colours and transparency included). The folder fills up over many runs.
- **Disc dump:** `python -I tools/dump_textures.py "ISO/<your disc>.cue"` writes every texture it can read from the disc to `game_assets/texture_disc_dump/`, with an `index.tsv` saying where each came from:
  - **rooms:** each zone's texture pages, through each colour table its rooms' polygons use (exact `<tex>_<clut>` keys, the same the runtime dumps);
  - **characters, weapons, shields:** the textures in `OBJ/*.SHP`, `OBJ/*.WEP` and each enemy bundle `MAP/*.ZUD`, as `<tex>.png` (see "any CLUT" below), drawn with the file's first palette;
  - plain TIM images (`BG/*.TIM` and others).
- **Index:** `python -I tools/texture_pack.py index game_assets/texture_dump game_assets/texture_disc_dump` writes `game_assets/texture_dump/textures.tsv`: one row per key, with its size and what it is (zone and room, character or weapon file) wherever the disc dump knows it. Keys seen only at run time (menus, effects, text) say so.

## 2. Paint

- **Size:** a whole multiple of the original, 1x to 8x, the same in both directions. A 128x128 texture can be 256x256, 512x512 or 1024x1024, never 300x300 or 256x512. Use the same factor across a set of textures that sit side by side, or the seams will show.
- **Layout:** keep the layout of the original. A texture is a sheet: the game draws small parts of it on different polygons. Your picture is cut up the same way, so each part must stay where it was. A part is never sampled outside its own rectangle, so bleeding from neighbours is not a problem.
- **Transparency** (the alpha channel):
  - below 64: a hole (nothing is drawn);
  - 64 to 191: semi-transparent (blended where the game blends that polygon);
  - 192 and up: solid.

  Keep the holes where the original has them: the game's geometry expects them (a fence, a cut-out leaf). Edges stay hard at your resolution, so paint clean cut-outs.
- **Colour:** the game still tints the result by the polygon's lighting, exactly as it tints the original. Paint at the original's brightness.
- **Any CLUT:** `<tex>.png` (no `_<clut>`) replaces the texture under every palette. Use it for characters and weapons (their palette is built at run time: a weapon's material, a character's poison flash) and for textures with animated palettes (each palette state is its own exact key). An exact `<tex>_<clut>.png` wins over a `<tex>.png`.

## 3. Put it together

A pack is a folder of `<key>.png` files; subfolders are fine (sort by zone, by character...). Put it in `texture_packs/<name>/` next to the game (or in `assets/texture_packs/`), then turn it on in **Settings > Video > Texture packs...**. That screen lists every pack found with an On/Off switch; L2/R2 move the highlighted pack up or down the list, and a pack higher in the list wins where two packs replace the same texture (the whole texture, exact or any-CLUT file alike; a pack lower down still supplies the textures the higher ones lack). Changes are live: the next draw uses them, with decoding on worker threads as before.

Check it before you share it:

```
python -I tools/texture_pack.py validate texture_packs/<name> --dump game_assets/texture_dump --dump game_assets/texture_disc_dump
```

This lists errors (a name that is not a key, a size that is not a whole multiple, a key no dump has seen) and warnings (a picture with no solid pixel, holes moved, semi-transparent pixels where the original has none). Fix the errors; look at each warning.

## 4. What to expect

- Packs show at **internal resolution 2x and up** (Settings > Video), and in **widescreen** (polygons and sprites). At 1x and 4:3 the window shows the original.
- **Loading:** pictures are decoded on worker threads. The game asks for a room's pictures while the room loads; if one is not ready when it is first drawn, the original shows for a frame or two instead of the game waiting. Very large pictures (8x of a 256x256 page is 2048x2048) take longest.
- **Memory:** every decoded picture stays in memory until you change packs (RGBA: a 1024x1024 picture is 4 MB).
- **Not replaced:** effects that draw the screen back into itself (the map fade, the glow, the menu crossfade): they sample pictures the game drew, not textures it loaded.

## 5. Weapon models (glTF)

A pack can also replace a weapon or a character's 3D model (rooms: see below). Design: [notes/model-replacement.md](notes/model-replacement.md).

1. **Dump the weapons:** `python -I tools/dump_models.py "<your disc image>"` writes every weapon (the `OBJ/*.WEP` files and the blades and shields inside each `MAP/*.ZUD`) to `game_assets/model_dump/` as `<key>.gltf` + `.bin` + `<key>.png`, with `index.tsv` saying which file each came from. `<key>` is the weapon texture's key, the same name the texture dump uses. The same tool also dumps the characters (SHP) and, to `rooms/`, every MPD room (`room_<key>.gltf` plus the room's `<tex>_<clut>.png` pictures); a room is replaced at runtime by `models/room_<key>.gltf` (below).
2. **Model:** open the dump in Blender (or any glTF editor) and model your weapon over it. 1 game unit is 1 cm; the hand holds the weapon at the origin and the blade runs along +X. The dump is skinned to joints `bone0`, `bone1`, ... (the game's bones): the game poses each bone separately (the first sword's blade is turned about 15 degrees from its grip), so weight your blade to the blade's joint and your grip to the grip's. An unskinned mesh follows the first bone with geometry (the grip). Any poly count; your own textures (PNG), any size.
3. **Export** glTF 2.0 (`.gltf` with its `.bin` and PNGs beside it, or `.glb`) as `models/<key>.gltf` inside your pack folder. Files under a `models/` folder are never taken as texture replacements, so the model's textures can have any names.

In game the model is drawn where the game draws the weapon, with the game's colour for it (a bit darker where the surface turns away from the eye), in the same display-only passes as textures: internal resolution 2x and up, and widescreen. 1x VRAM keeps the original. The test pack's `models/95860e76b39dec9f.gltf` (made by `tools/make_test_model.py`) replaces the first sword with a lathed broadsword.

### Rooms

`python -I tools/dump_models.py "<your disc image>" --kinds room` writes each room (MPD) to `game_assets/model_dump/rooms/room_<key>.gltf` (game units as above, metres in glTF: 1 unit = 1 cm, +Y up; vertex colours are the game's baked light, `COLOR_0`). Put your room in your pack as `models/room_<key>.gltf` (copy the dumped file as it is: the dump already has this name). While that room is loaded the game's own room polygons are left out of the display-only passes (internal resolution 2x and up, widescreen) and your room is drawn instead, behind everything else the game draws; collision and logic still use the original. Any triangle count in principle, but every triangle is drawn every frame in software. A room's materials with glTF `doubleSided` false (the default) draw front faces only, counter-clockwise from outside, as the game's own NCLIP test does for its room polygons; the dump sets the flag from each polygon's double-sided bit, so your pack can keep it, or set `doubleSided: true` to draw both faces. Semi-transparent polygons (glows, light shafts, water) are separate materials with `extras.ps1_blend` 0 to 3, the GPU mode (0 B/2+F/2, 1 B+F, 2 B-F, 3 B+F/4), applied over what is already drawn in the same equations; only texels with alpha below 255 are blended (the dumped pictures give the STP texels alpha 128), the others stay opaque as on the console. No `ps1_blend` means opaque (older dumps and packs draw as before). In a hand-made room, glTF `alphaMode: BLEND` (without `ps1_blend`) is an ordinary alpha blend: texel alpha times the material's base colour alpha. Blended pixels do not write depth. A semi-transparent-only group (a billboard glow) is replaced only if all its materials in the pack blend. **Animated surfaces** (water, flowing light, flames): the game animates them by rewriting the UV bytes of their polygons in RAM, which your still textures and UVs cannot follow. The runtime notices polygons whose UVs keep changing (a second or less after the room loads) and leaves them to the original game: it draws them, with its own scroll (and your texture-pack replacement of their texture), and the triangles of your room at the same corners (three corners of such a polygon, in game units) are not drawn. Keep the dumped corners of those polygons in your room (the dump does), or delete them; a surface you remodel with other corners shows, still, below the game's own. `PS1_ROOM_NOANIM=1` turns this off (a comparison). Other known limits (hidden geometry): `notes/model-replacement.md`. The test pack `test-room` (`PS1_TEXTURE_PACK=test-room`, made by `tools/make_test_room.py`) replaces the Wine Cellar's first room.

## Environment variables (testing)

| Variable | What it does |
|---|---|
| `PS1_TEXTURE_PACK=<name or folder>` | choose a pack (`none` for none) |
| `PS1_TEXTURE_PACKS_DIR=<folder>` | another folder to look for packs in (first) |
| `PS1_TEXTURE_DUMP=1`, `PS1_TEXTURE_DUMP_DIR=<folder>` | dump textures as they are drawn |
| `PS1_TEXTURE_PACK_SYNC=1` | decode on the game thread at first use (comparisons only: it hitches) |
| `PS1_FRAME_TIMES=1` | log each VBlank's game-thread time and the part spent on pack work |
| `PS1_MODEL_LOG=1` | log each model instance drawn (its bones' transforms) and failed WEP searches |
