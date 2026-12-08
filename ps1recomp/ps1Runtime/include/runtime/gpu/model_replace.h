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
  int image = -1;            // into Model::images; -1: untextured
  float color[4] = {1, 1, 1, 1}; // base colour factor
  // Skinned: per vertex up to 4 (game bone, weight); empty: rigid.
  std::vector<std::array<uint8_t, 4>> bones;
  std::vector<std::array<float, 4>> weights;
};
struct Model {
  std::vector<Mesh> meshes;
  std::vector<texrep::RgbaImage> images;
  size_t triangles = 0;
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}; // bounds (game space)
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

/// The GTE state a vertex was projected with.
namespace gtecap {
/// On while the pack has models (Controller sets it).
extern bool g_on;
struct Snap {
  uint64_t id = 0; // unique per state change (never reused)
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
/// A recent projection (the last few VBlanks) that produced `word`.
bool lookup(uint32_t word, Hit &out);
/// The latest recent projection of the input vector `v`.
bool lookupVector(const int16_t v[3], Hit &out);
void tick();
void clear();
} // namespace gtecap

} // namespace ps1::gpu::modelrep
