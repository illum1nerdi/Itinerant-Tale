#pragma once
// Widescreen (docs/notes/hardware-renderer.md, increments 6 and 7).
//
// The aspect ratio is a startup setting (settings.toml [display]
// aspect_ratio, PS1_ASPECT). At 4:3 (the default) nothing here runs and the
// picture is the console's own.
//
// In widescreen, the GTE squeezes its projected screen X about OFX by
// 320 / wideWidth(), so the game's own 320-wide picture holds a wider slice of
// the world. Every projected vertex is remembered (gtetag) with its original,
// unsqueezed X. The GPU draws each frame twice: into 1x VRAM exactly as the
// game asks (squeezed: VRAM stays the authoritative 4:3 picture), and into a
// wide display-only buffer where a primitive whose vertices all came from the
// GTE ("3D") uses the unsqueezed X, and every other primitive ("2D": HUD,
// text, menus) keeps its 4:3 position, centred. The presenters show that wide
// picture at the same pixel shape; frames without any 3D (the title, movies,
// 2D-only screens) are pillarboxed. Never a stretch.
//
// Increment 6's diagnostic (PS1_TAG_OVERLAY=1, debug only) tints the
// displayed 1x picture by what drew each pixel: green 3D, magenta 2D.

#include <cstdint>
#include <string_view>

namespace ps1::gpu {

enum class AspectRatio : int { R4_3 = 0, R16_9, R16_10, R21_9, Count };

/// "4:3", "16:9", "16:10", "21:9".
const char *aspectName(AspectRatio a);
/// Those names (also "16x9" etc. and "wide" for 16:9).
bool parseAspect(std::string_view name, AspectRatio &out);
/// The logical width of the wide picture for a 320-wide one: 320, 428, 384,
/// 568 (even, so the 4:3 part sits at a whole-pixel margin).
int aspectWideWidth(AspectRatio a);

/// The process-wide setting, applied at startup (before the game thread
/// draws): `wideWidth()` is 320 at 4:3.
void setWidescreen(AspectRatio a);
AspectRatio widescreen();
int wideWidth();
inline bool widescreenOn() { return wideWidth() > 320; }

// GTE output tagging: which screen coordinates the GTE projected recently,
// so the GPU can tell 3D primitives from 2D ones. Game thread only (the GTE
// and the GPU's command processing run there); tick() may run on any thread.
namespace gtetag {
/// On when widescreen or the overlay need it (set at startup).
extern bool g_on;
inline bool on() { return g_on; }
void setOn(bool on);
/// The X squeeze about OFX, as num/den (1/1: none).
extern int32_t g_squeezeNum, g_squeezeDen;
/// OFX (whole pixels) of the last squeezed projection: what a screen-space
/// pass of the game (the battle sphere's segments) is squeezed about.
extern int32_t g_lastOfx;
void setSqueeze(int32_t num, int32_t den);
/// Sub-pixel data of a projected vertex (the Geometry setting's Clean mode,
/// GPU::setPreciseGeometry): the 16 fraction bits the GTE drops from its
/// screen X (after the squeeze), its unsqueezed X and Y, and the depth SZ3
/// it divided by (> 0). The whole parts are the SXY word's (and origX).
struct Precise {
  uint16_t fx = 0, fox = 0, fy = 0, z = 0;
};
/// A projected vertex: the SXY word the GTE produced (after the squeeze and
/// the saturation) and its original screen X (before the squeeze); `p`
/// its sub-pixel data, or null when it has none (a saturated coordinate or
/// a divide overflow).
void record(uint32_t sxyWord, int32_t origX, const Precise *p = nullptr);
/// Whether a GP0 vertex word is a recent GTE output; `origX` gets its
/// unsqueezed X, and `squeezed` (if given) whether the squeeze was on when
/// it was projected (off while a full-screen menu shows 4:3).
bool lookup(uint32_t word, int32_t &origX, bool *squeezed = nullptr);
/// lookup(), with the vertex's sub-pixel data: false when the word is not a
/// recent GTE output or was projected without it.
bool lookupPrecise(uint32_t word, int32_t &origX, Precise &p);
/// lookupPrecise(), keeping an ambiguous word's two points: a far and a
/// near one projected to the same whole pixel in one VBlank. Returns how
/// many candidates `out` got: 1 (the word's data), 2 (the caller picks one,
/// e.g. by the depth of the polygon's other vertices) or 0 (none: not a
/// recent output, projected without data, or three or more points), and
/// `origX` each one's unsqueezed X.
int lookupCandidates(uint32_t word, int32_t origX[2], Precise out[2]);
/// Diagnostics (PS1_PGXP_MISS): a word's entry, 'P' with sub-pixel data,
/// '2' two candidates, 'A' ambiguous otherwise, 'N' without (saturated,
/// divide overflow), '-' none.
char state(uint32_t word);
/// Ages the table (once a VBlank): words older than a few frames stop
/// matching.
void tick();
/// Forget everything (tests).
void clear();
} // namespace gtetag

} // namespace ps1::gpu
