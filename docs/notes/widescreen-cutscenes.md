# Widened cutscenes: survey (2026-12-09)

What breaks when the "4:3 cutscenes" setting is Off and the picture is widened (`PS1_ASPECT=16:9 PS1_CUTSCENES_43=0`), compared with the same scenes at 4:3. A survey only: no code changed. Methods and results below; the game's own art is not committed (the run dirs are local).

## Method

- Four runs through `tools/regress.py` with a throwaway config (the `cutscene-16x9-off` and `past-the-dragon` checkpoints with `shots` set to 20 and 40 and `PS1_ASPECT` set to `16:9` / `4:3`; not kept as checkpoints, they take 10 minutes and the dragon fight's length varies run to run):
  - Opening cinematic (the state of `cutscene-16x9`, scene byte 1): wide and 4:3, shot every 20 VBlanks.
  - Prologue from the `opening` fixture through the fight and every scene after it, up to the Wine Cellar load: wide and 4:3, shot every 40 VBlanks. Cutscene spans in the wide run come from the `[display] cutscene started/ended` log lines (detection keeps running when Off): shots 93327-125379 and 195537 to the end.
- The two dragon runs do not line up by VBlank (the fight lasts 5k to 90k VBlanks). The **exact** 4:3 reference is therefore the wide run's own `disp_*` shot, which is the squeezed VRAM picture of the same frame and is what 4:3 shows. The independent 4:3 run confirms it (same scenes, nearest-neighbour matched).
- A conservative detector (black axis-aligned blocks, at least 6 tiles of 8x8, bordered by bright pixels on two sides) flagged 14 of 1572 wide cutscene frames and 1 of 1274 4:3 frames. The detector under-counts: the holes below are in many more frames.

## Table

| Cutscene | Frames checked | Issues in widened picture only | Class | Run dirs |
|---|---|---|---|---|
| Opening cinematic (load, camera sweep, first dialogue) | 65 wide, 67 4:3 (about 15 in the cinematic, 20 VBlanks apart) | none; matches 4:3 in the centre, room continues to both sides | ok | `survey-open-wide`, `survey-open-43` |
| Credits over the prologue rooms (names pages, shots 93327-125379) | about 800 wide | (1) the black names pages are 320 wide: at the sides the previous scene's wide picture shows (a stone pillar, a wall), 4:3 is all black; (2) bits of the 3D scene above the text panel (a yellow patch at the top centre) | D2, (a) candidate | `survey-dragon-wide` shots 99120, 103600 |
| Prologue scenes (Callo, Sydney, Duke Bardorba; dialogue bubbles) | about 700 | speech bubbles, letterbox, fades positioned correctly; backdrop continues to the sides; no culled actors seen. Bubbles near the edge stay in the centred 4:3 area (as designed) | ok / c | same |
| Sky/city pans and the cathedral (shots 199k-206k: dawn sky, blue city, cathedral) | about 120 | black rectangles in the backdrop, in the 4:3 area too and a full-height strip at the left edge; the 4:3 picture of the same frame is complete | D1, (b) | shots 199641, 201360, 201720, 205880-206041 |
| Title logo and the "Produced & Directed" credits (200k-203k) | about 60 | same black rectangles, plus margins showing scene remnants beside the black page | D1 + D2 | shots 200641, 196840 |
| Lea Monde text pages ("Lea Monde is an old town...", "The grand cathedral...", "According to the survivors...") | about 250 | D2: previous scene's pieces at the left and right edges beside the black page; 4:3 is black | D2, (a) candidate | shots 216200, 218121, 225362 |
| Field scenes after the credits (ruins, Ashley and Sydney, dialogue; shots 219k-228k) | about 220 | none seen: outdoor backdrop and actors fill the width | ok | same |
| Transitions (mosaic blocks, tile dissolves; shots 104240, 196203, 113k) | sampled | the same garbage as at 4:3 (the game's own transition); the wide picture just extends it | c | shots 104240, 196203 |
| Dragon fight | not a cutscene (wide in the default setting) | nothing new | ok | covered by merge 97 |

## The two defects

- **D1, black holes in 3D backdrops (class b).** Axis-aligned black rectangles, a few tiles to 100 px across, mostly near the top of the picture, plus a black strip at the left edge. They are in the wide picture only: the `disp_*` (VRAM) shot of the same frame is complete. They stay for 100+ VBlanks, so not a transient. Likely candidates: backdrop or sky primitives that the wide pass classifies differently from the squeezed pass (an untagged vertex, a sprite or tile drawn at the 4:3 position, or a polygon dropped). Needs a GP0 dump of one such frame (`PS1_GP0_EVERY`) and a look at `GPU::classify` / `wideTriangle`. Not fixed: not small, and it is gpu.cpp wide pass code, so a reviewer pass is needed. The opening cinematic's rooms are unaffected.
- **D2, full-screen black pages are 320 wide (class a candidate).** Credits and text pages are black in 4:3 but only the centre 4:3 area is black when widened; the margins show the previous 3D scene. `fullWidth2D` / `wideRect` already extend flat full-screen layers, so these pages are presumably built from pieces that don't match (several tiles, or a textured black patch larger than 4 texels). Not fixed: the cause is unconfirmed and a wrong "extend to full width" rule would stretch or blank other 2D screens. Next step: dump the GP0 packets of a page and widen the matching primitive. A reviewer should check, if gpu.cpp is touched: the `layer` rule in `wideTriangle`, `wideRect`'s full-width branch and `markCleared`, and that fades and the COMMAND crossfade still match their checkpoints (`cutscene-16x9-off`, `map-field-button-16x9`, `battle-sphere-16x9`).

## Verdict

The Settings help text ("other scenes may show unfinished edges, missing actors or an empty backdrop") is still right and stays: with Off, the opening cinematic is clean, but the credits, text pages and the sky/city/cathedral shots show wide-only defects. Contact sheet of the eight worst frames (4:3 VRAM picture beside the widened picture): `C:\tmp\widened_cutscenes.png` (local). Run dirs moved to `C:\tmp\widened_cutscene_runs\` (shots without the VRAM dumps).
