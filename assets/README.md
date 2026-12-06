# assets/

Everything in this folder ships with the project, so all of it must be **our own work**. Nothing from Vagrant Story goes here: not ripped, converted, upscaled, traced or "cleaned up" game art, audio or fonts.

## Allowed

- **Original assets** made from scratch for this project.
- **AI-generated assets** in the *style* of Vagrant Story, as long as no Vagrant Story material was used as input. That means no img2img, ControlNet, reference images, style-transfer sources or traced screenshots. A text prompt describing the style ("weathered stone, late-medieval heraldry, muted ochre palette") is fine.

## Matching the game's look (user requirement, 2026-12-06)

Any icon or UI art shown in game must look like it belongs to Vagrant Story. That means:
- **Native size:** the same resolution and pixel density as the game UI element it sits next to or replaces, i.e. the same cell size on the same 320×224 pixel grid. Never draw at high resolution and scale down.
- **Same conventions:** the same colour depth (4-bit CLUT where the game uses it), outlines, shading, baseline and spacing.
- **No anti-aliasing** the original doesn't have.

Hand-author pixel art at that size. Matching the style and size is required; copying or tracing the game's art is still forbidden (see above).

## Game-derived UI assets

For UI that should use the game's real art (fonts, menu frames, textures), don't commit anything. Build those assets **at runtime from the user's own disc** into `game_assets/` (ignored, never shipped). The user supplies the disc and the app derives the assets on their machine.

## Provenance log

Every file here must have an entry in [MANIFEST.toml](MANIFEST.toml). The pre-commit hook rejects files without one.

```toml
[[asset]]
path = "ui/frame_border.png"     # relative to assets/
origin = "original"              # "original" or "ai-generated"
author = "Your Name"             # required for origin = "original"
license = "GPL-3.0-or-later"     # or CC-BY-4.0, CC0-1.0, ...
created = 2026-12-05
description = "Menu window border, 9-slice"

[[asset]]
path = "ui/title_bg.png"
origin = "ai-generated"
tool = "model / service name and version"
prompt = "the prompt used"
no_game_input = true             # attest: no Vagrant Story material used as input
license = "GPL-3.0-or-later"
created = 2026-12-05
description = "Launcher background"
```
