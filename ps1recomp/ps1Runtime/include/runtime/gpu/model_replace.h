#pragma once

// ps1Runtime -- model replacement (docs/notes/model-replacement.md).
//
// A pack's `models/<key>.gltf` replaces the weapon whose texture has the
// key <key> (the texture dump's <tex> name, tools/dump_models.py's file
// name). The game keeps drawing its own weapon into 1x VRAM; the N x shadow
// raster and the widescreen buffers leave its polygons out and draw the glTF
// mesh instead, with the transform the game used this frame:
//
// - gtecap: every vertex the GTE projects (RTPS/RTPT) is remembered by its
//   SXY word, with its input vector and the GTE state that projected it
//   (rotation, translation, H, the screen offset, the widescreen squeeze).
//   A second table keeps the same by input vector.
// - The weapon's WEP block is found in RAM by a vertex of its first polygon
//   drawn, so a vertex's input vector tells which bone it is on. Each bone's
//   GTE state this frame (found by its vertices' input vectors) and origin
//   give that bone's model-to-camera transform: the game poses the bones
//   separately (the Wine Cellar sword's blade bone is turned about 15 degrees
//   from its grip's), so a glTF skinned to joints "bone<N>" follows each
//   bone, and an unskinned mesh follows the first bone with geometry (the
//   grip, which the hand holds).
// - The mesh is drawn into the display-only targets at the first of the
//   weapon's polygons in the ordering table (its depth there), with its own
//   z-buffer, texture and the game's colour for the weapon.

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <runtime/gpu/texture_replace.h>

namespace ps1::gpu::modelrep {

/// A replacement mesh in the game's model space (game units, the game's
/// axes: x along the blade, y down), from a glTF file.
struct Mesh {
  std::vector<float> pos; // xyz per vertex
  std::vector<float> nrm; // xyz per vertex (unit; zero if the file has none)
  std::vector<float> uv;  // uv per vertex (0..1, glTF's: v down the image)
  std::vector<uint32_t> idx; // triangles
  std::vector<float> col;    // rgb per vertex (COLOR_0, 1.0 = the texel as it is); empty: none
  int image = -1;            // into Model::images; -1: untextured
  int group = -1;            // a room: the original's group (node "group<N>"); -1: none
  // glTF material.doubleSided (default false). A room's single-sided meshes
  // draw front faces only, as the game's NCLIP test does (the winding is
  // glTF's: counter-clockwise from outside, in the mesh's world space).
  bool doubleSided = false;
  // Semi-transparency of a room mesh: -1 opaque (and the default: old packs),
  // 0..3 the GPU's modes (B/2+F/2, B+F, B-F, B+F/4) from the material's extras
  // "ps1_blend", applied to texels with the STP bit (alpha 128..254 in the
  // dumped pictures; alpha 255 stays opaque), 4 an ordinary alpha blend
  // (glTF alphaMode BLEND without "ps1_blend": the texel's alpha times the
  // base colour's).
  int blend = -1;
  float color[4] = {1, 1, 1, 1}; // base colour factor
  // Skinned: per vertex up to 4 (game bone, weight); empty: rigid.
  std::vector<std::array<uint8_t, 4>> bones;
  std::vector<std::array<float, 4>> weights;
};
struct Model {
  std::vector<Mesh> meshes;
  std::vector<texrep::RgbaImage> images;
  size_t triangles = 0;
  bool hasGroups = false; // a room: its meshes carry the original's group ids (Mesh::group)
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}; // bounds (game space)
  // Per game bone: the skin's inverse bind matrix in game space (model
  // space -> the bone's own space: 3x3 row-major, then the translation),
  // if a joint names the bone. Characters are posed with it (so a model
  // can be bound in any pose); weapons use the game's bone origins.
  std::vector<std::array<float, 12>> ibm;
  std::vector<uint8_t> hasIbm;
};

/// glTF space (metres, +Y up) to the game's model space: game (X, Y, Z) =
/// 100 * (x, -y, -z). tools/dump_models.py writes the inverse.
constexpr float kUnitsPerMetre = 100.0f;

/// Loads a .gltf (or .glb) with its buffers and PNG textures: every mesh,
/// through its node's world transform (a skinned mesh: as it is, its bind
/// pose being the model space, and each joint named "bone<N>" is the game's
/// bone N; otherwise joint i is bone i). False and `err` if it can't be used
/// (`err` may also hold a warning when it returns true).
bool loadModel(const std::string &path, Model &out, std::string &err);

/// A weapon model (WEP) as the game holds it in RAM: each vertex's
/// bone-space position and bone, and each bone's origin in model space.
struct Wep {
  uint32_t addr = 0; // RAM offset of its block
  std::vector<std::array<int16_t, 4>> verts; // x, y, z, bone
  std::vector<std::array<int32_t, 3>> origin; // per bone
};
/// Parses a WEP file at `d` (`len` bytes); checks every section.
bool parseWep(const uint8_t *d, size_t len, Wep &out);
/// Parses the block the game keeps in RAM: the file from offset 0x10 (its
/// first 16 bytes, "H01" and the counts, are not kept; the texture section
/// after the faces is uploaded and may be gone). Offsets are from `b`;
/// with `ramAddr` (the block's RAM offset) a section field may also be the
/// KSEG0 pointer the game turns it into after loading.
bool parseWepBlock(const uint8_t *b, size_t len, Wep &out, int64_t ramAddr = -1);
/// Finds in `ram` the WEP block whose vertex list holds the bone-space
/// vertex `v` (a weapon polygon's GTE input); false if none does.
bool findWep(const uint8_t *ram, size_t ramSize, const int16_t v[3], Wep &out);

/// A character model (SHP) as the game holds it in RAM: the file from 0xF8
/// (the effect and AKAO sections' offsets, then those of the groups,
/// vertices and faces, made KSEG0 pointers; the bones at 0x40): a WEP
/// block's shape, with the faces running to the AKAO section.
struct Shp {
  Wep geo;          // vertices, bones, origins (geo.addr: the block)
  uint64_t key = 0; // content key (tools/dump_models.py Shp.key)
  std::vector<uint8_t> boneHasVerts; // per bone
  std::vector<int8_t> parent;        // per bone (-1: root)
};
/// The content key: hashWords (seed 0x534850) of the 16-bit words from the
/// bones to the faces, then each face's vertex fields (index * 4).
/// Parses the face records from `faces` to `end` (textured 0x24/0x2C
/// faces, the 24/32-byte vertex-coloured ones); false if they don't parse
/// to `end` exactly.
bool shpKey(const uint8_t *bones, size_t facesOff, size_t endOff, uint64_t &key);
/// Parses an SHP block (`b`, `len` bytes, the file from 0xF8; `ramAddr` as
/// for parseWepBlock); checks the faces parse to the AKAO section.
bool parseShpBlock(const uint8_t *b, size_t len, Shp &out, int64_t ramAddr = -1);
/// Parses an SHP file (a test helper: the file's own offsets).
bool parseShp(const uint8_t *d, size_t len, Shp &out);
/// Finds in `ram` the SHP block whose vertex list holds `v`.
bool findShp(const uint8_t *ram, size_t ramSize, const int16_t v[3], Shp &out);

/// A room (MPD) geometry section as the game holds it in RAM (unmodified:
/// `groups u32`, 64-byte group headers, then per group `triangles u32,
/// quads u32` and 32-byte triangles / 40-byte quads; tools/mpd_model.py has
/// the record layout).
struct Room {
  uint64_t key = 0;  // content key: hashWords (seed 0x4D5032) of the corners (tools/mpd_model.py stable_words)
  uint32_t addr = 0; // RAM offset of the section
  size_t size = 0;   // its length in bytes
  /// Every polygon corner as the GTE's input vector, packed (x | y << 16 |
  /// z << 32, each 16 bits): vertex 1 is 3 x s16, the others are offsets in
  /// units of 8 from it.
  std::unordered_set<uint64_t> verts;
  uint32_t polys = 0;
  uint32_t groups = 0;
  /// Which group(s) a polygon is in, by its corners (`packVec`): a triangle
  /// of three corners (a quad: any three of its four), or an edge (two
  /// corners). Filled by parseRoom(withGroups).
  std::unordered_map<uint64_t, std::vector<uint16_t>> groupOf;
  /// Per group (parseRoom(withGroups)): every polygon is semi-transparent (GPU
  /// command bit 1: glows, light shafts); the replacement blends them (Mesh::blend).
  std::vector<uint8_t> glow;
  static uint64_t cornerKey(uint64_t a, uint64_t b, uint64_t c);
  static uint64_t edgeKey(uint64_t a, uint64_t b);
  /// The groups with a polygon that has all of `n` (2 or 3) corners.
  void groupsFor(const uint64_t *corners, int n, std::vector<uint16_t> &out) const;
};
/// Parses a geometry section at `g` (at most `len` bytes readable); false if
/// it is not one (its polygons must parse, each with the GPU command byte at +15).
bool parseRoom(const uint8_t *g, size_t len, Room &out, bool withGroups = false);
/// A group's live matrix: the game writes the transform it draws the group
/// with into the group's 64-byte header every picture, a libgte MATRIX at
/// +32 (3 x 3 s16, 4.12, row-major; 2 pad bytes; translation 3 x s32 at +52).
/// For a room that does not move it is the camera's GTE state; a door or lift
/// has its own. `g` is the section in RAM; false if the group does not exist
/// or the rotation is all zero (a header the game has not written).
inline bool roomGroupState(const uint8_t *g, uint32_t groups, uint32_t gi, int16_t r[9], int32_t tr[3]) {
  if (gi >= groups)
    return false;
  const uint8_t *h = g + 4 + 64 * static_cast<size_t>(gi);
  bool any = false;
  for (int k = 0; k < 9; ++k) {
    r[k] = static_cast<int16_t>(h[32 + 2 * k] | h[33 + 2 * k] << 8);
    any = any || r[k];
  }
  for (int k = 0; k < 3; ++k)
    tr[k] = static_cast<int32_t>(static_cast<uint32_t>(h[52 + 4 * k]) | static_cast<uint32_t>(h[53 + 4 * k]) << 8 |
                                 static_cast<uint32_t>(h[54 + 4 * k]) << 16 | static_cast<uint32_t>(h[55 + 4 * k]) << 24);
  return any;
}
/// Packs an input vector as Room::verts holds it.
inline uint64_t packVec(const int16_t *v) {
  return static_cast<uint64_t>(static_cast<uint16_t>(v[0])) |
         static_cast<uint64_t>(static_cast<uint16_t>(v[1])) << 16 |
         static_cast<uint64_t>(static_cast<uint16_t>(v[2])) << 32;
}
/// Room polygons the game animates in RAM (water, flowing light): it rewrites
/// their UV bytes (a scroll) every picture, and their CLUT or texture page
/// words if it cycles palettes or pages. The pack's textures and UVs are the
/// disc's, so a replaced polygon of that kind would stand still; such polygons
/// are left to the original instead (GPU::roomPoly refuses them, the pack's
/// triangles at the same corners are not drawn). A polygon is animated once its
/// UV / CLUT / page bytes have changed `kChanges` times between samples
/// (a one-time rewrite after loading changes them once).
struct RoomAnim {
  static constexpr int kChanges = 3;
  uint64_t key = 0; // the room it tracks (a new room: init again)
  uint32_t addr = 0;
  std::vector<uint32_t> off; // each polygon's offset in the section
  std::vector<uint8_t> quad;
  std::vector<uint64_t> last; // the fingerprint at the last sample
  std::vector<uint8_t> changes;
  std::unordered_set<uint64_t> corners; // Room::cornerKey of every triple of an animated polygon
  std::unordered_set<uint64_t> edges;   // Room::edgeKey of every edge of one
  uint32_t animated = 0;                // polygons marked
  uint32_t version = 0;                 // bumped whenever more polygons are marked
  /// Walks the section `g` (`len` bytes) of `room`; false if it does not parse.
  bool init(const uint8_t *g, size_t len, const Room &room);
  /// Compares every polygon's animated fields with the last sample. `count`
  /// false only re-bases (right after loading: the game's own fixups).
  /// Returns true if polygons were newly marked.
  bool sample(const uint8_t *g, bool count);
};
/// Per mesh of `m`, per triangle: 1 if its corners (rounded to game units) are
/// three corners of an animated polygon of `a`; the replacement leaves those out.
using TriMask = std::vector<std::vector<uint8_t>>;
TriMask roomAnimMask(const Model &m, const RoomAnim &a);

/// Scans `ram` (4-byte aligned) for the first geometry section that parses
/// and whose key `wanted` accepts; false if none.
bool findRoom(const uint8_t *ram, size_t ramSize, const std::unordered_set<uint64_t> &wanted,
              Room &out);

/// A findRoom spread over several calls (the RAM scan cost a frame about a
/// millisecond; a slice is an eighth of it). `cursor` is the next byte to try
/// (0: a new pass); `slice` is how many bytes of RAM one call covers.
struct RoomScan {
  size_t cursor = 0;
  uint32_t lastTick = ~0u; // the caller's own bookkeeping (e.g. the VBlank of the last slice)
};
enum class ScanResult { Found, More, NotFound };
/// Scans the next `slice` bytes. Found: `out` is set and `scan` reset. More:
/// call again. NotFound: the pass reached the end of RAM (`scan` reset). The
/// first match in address order is the one findRoom finds.
ScanResult findRoomSlice(const uint8_t *ram, size_t ramSize, const std::unordered_set<uint64_t> &wanted,
                         Room &out, RoomScan &scan, size_t slice);

/// The GTE state a vertex was projected with.
namespace gtecap {
/// On while the pack has models (Controller sets it).
extern bool g_on;
struct Snap {
  uint64_t id = 0; // unique per state change (never reused)
  uint32_t vblank = 0; // when it was made
  // The first input vectors projected with it (a character's bone: its
  // vertices tell which bone it is).
  int16_t vec[4][3] = {};
  uint8_t nvec = 0;
  int16_t r[9] = {}; // rotation, 4.12
  int32_t tr[3] = {};
  int32_t ofx = 0, ofy = 0; // 16.16
  uint16_t h = 0;
  int32_t sqNum = 1, sqDen = 1; // the widescreen squeeze of X about OFX
};
/// doRTPS: the SXY word it pushed, the GTE control registers and the input
/// vector.
void record(uint32_t sxyWord, const uint32_t *cop2c, int16_t vx, int16_t vy, int16_t vz,
            int32_t sqNum, int32_t sqDen);
struct Hit {
  Snap snap;
  int16_t v[3] = {};
};
/// How old (VBlanks) a projection may be for a room polygon: the game builds
/// a picture's lists first and draws them 2 to 5 VBlanks later (its rate is
/// 12 to 20 pictures a second), so a polygon drawn at the end of a slow
/// picture has corners projected 5 VBlanks before.
constexpr uint32_t kRoomAge = 6;
/// A recent projection (the last few VBlanks, `maxAge`) that produced `word`.
bool lookup(uint32_t word, Hit &out, uint32_t maxAge = 3);
/// The latest recent projection of the input vector `v`.
bool lookupVector(const int16_t v[3], Hit &out, uint32_t maxAge = 3);
/// The state with this id, if it is still in the ring and recent.
bool snapById(uint64_t id, Snap &out);
void tick();
void clear();
} // namespace gtecap

/// Clipping a replacement triangle to the camera's near plane.
namespace clip {
constexpr int kAttrs = 6; // u, v, shade, r, g, b: what is interpolated
struct Vert {
  double c[3];       // camera space (GTE units; c[2] is the depth)
  double a[kAttrs];  // attributes, linear in camera space
};
/// Cuts triangle `in` to the half-space c[2] >= nearZ (Sutherland-Hodgman,
/// the winding kept): returns 0 (nothing in front), 3 or 4 corners in `out`.
/// A corner made on the plane has its attributes interpolated in camera
/// space (which the rasteriser's 1/z weighting turns into the perspective-
/// correct values).
int nearPlane(const Vert in[3], double nearZ, Vert out[4]);
} // namespace clip

/// Ordering a replacement room against the game's own primitives: the room
/// is drawn once, with a depth buffer of 1/z (0: nothing there) that the
/// primitives drawn after it are tested against.
namespace depth {
/// Where the input vector `v` lands, projected with `s` (GTE units: R v /
/// 4096 + TR; X squeezed as the GTE drew it, without the draw offset), and
/// its camera depth. False if it is not in front of the camera.
bool project(const gtecap::Snap &s, const int16_t v[3], double &sx, double &sy, double &z);
/// True if `s` projects `v` within `tol` pixels of the GTE's integer screen
/// words (px, py); `z` is its depth.
bool matches(const gtecap::Snap &s, const int16_t v[3], int px, int py, double tol, double &z);
/// 1/z over a screen triangle is linear: iz(x, y) = a x + b y + c.
struct Plane {
  double a = 0, b = 0, c = 0;
  bool ok = false;
  double at(double x, double y) const { return a * x + b * y + c; }
};
Plane planeOf(const double x[3], const double y[3], const double iz[3]);
/// A game primitive (1/z `iz`) is behind a room sample (1/z `room`, 0: no
/// room there) when the room is nearer by more than a hair (the replacement's
/// surface is not the original's: a flat shadow on the floor must show).
inline bool hidden(float room, double iz) { return room > 0 && room > iz * 1.004; }
/// The room's 1/z over a rectangle of a target's samples.
struct Buffer {
  const void *target = nullptr; // the pixel array it was drawn into
  int x0 = 0, y0 = 0, w = 0, h = 0;
  uint32_t vblank = ~0u; // when it was made
  uint64_t key = 0;      // the room it was made for
  std::vector<float> z;
  void reset(const void *tgt, int rx0, int ry0, int rw, int rh, uint32_t vb) {
    target = tgt;
    x0 = rx0;
    y0 = ry0;
    w = rw;
    h = rh;
    vblank = vb;
    z.assign(static_cast<size_t>(rw) * static_cast<size_t>(rh), 0.0f);
  }
  bool has(int x, int y) const { return x >= x0 && y >= y0 && x < x0 + w && y < y0 + h; }
  float &at(int x, int y) { return z[static_cast<size_t>(y - y0) * w + (x - x0)]; }
  float at(int x, int y) const { return z[static_cast<size_t>(y - y0) * w + (x - x0)]; }
};
} // namespace depth

} // namespace ps1::gpu::modelrep
