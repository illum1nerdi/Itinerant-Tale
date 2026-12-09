// ps1Runtime -- the First Boot menu's stills; see runtime/ui/first_boot_stills.h.
//
// File layouts (our own reading of the formats, cross-checked against the
// public format notes on Data Crystal and morris/vstools; facts only):
//  SHP  "H01" header; counts at 4..11; section pointers (+0xF8) at 0xF4
//       (magic), 0x130 (vertices), 0x134 (faces); 0x10-byte bones from 0x138
//       (s32 length, s8 parent), then 4-byte groups (s16 bone, u16 end
//       vertex); 8-byte vertices (s16 x, y, z) in their bone's frame; faces
//       of two kinds (type at byte 0: 0x24/0x2C, or at byte 11 with vertex
//       colours: 0x34/0x3C), each carrying its size (a triangle's UV pairs
//       sit one place ahead of its vertices); after the magic section
//       an 8-bit texture: u32 size, u8 version, u8 w/2, u8 h/2, u8 _, a
//       15-bit palette, then w*h indices.
//  SEQ  u16 slots, u8 bones; u32 slot offset (+8) at 0xC; 10+4*bones byte
//       animation headers from 0x10 (s8 base animation at +2, u16 rotation
//       pointers at +10); a bone's first pose is three big-endian s16 at its
//       pointer (+ slot offset + slots), 0x1000 a turn.
//  ZUD  8 id bytes, then {offset, size} pairs: the SHP at 0x08, the
//       battle SEQ at 0x28.
//  MPD  {offset, size} x 6; the room section's 0x60-byte header of lengths;
//       geometry: u32 groups, 0x40-byte group headers (byte 1 bit 3: the
//       relative coordinates are 1x, else 8x), then per group u32 triangles,
//       u32 quads and 0x20 / 0x28-byte polygons: an absolute s16 vertex,
//       s8 offsets, per-vertex colours, the GP0 command byte (0x0F), UVs,
//       CLUT (0x1A) and texture page (0x1E) as the GPU takes them.
//  ZND  {offset, size} x 3 (MPDs, enemies, textures); textures: u32 size,
//       12 bytes, u32 count, then {u32 size, TIM} with the TIM's VRAM rect.
//  TITLE.PRG  the title picture (run-length coded 15-bit, 544x576 at
//       0xE2D4) and the save screen's backdrop (256-entry CLUT and 192x240
//       8-bit texels at 0x68A68); offsets of the USA disc, checked by size.

#include "runtime/ui/first_boot_stills.h"

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/vram_dump.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <numeric>

namespace ps1::ui {

namespace {

using Bytes = std::vector<uint8_t>;

// Bounds-checked little-endian reads; `ok` drops to false on any overrun.
struct Reader {
  const uint8_t *p = nullptr;
  size_t n = 0;
  bool ok = true;
  Reader(const uint8_t *data, size_t size) : p(data), n(size) {}
  bool has(size_t at, size_t len) {
    if (at > n || len > n - at)
      ok = false;
    return ok;
  }
  uint8_t u8(size_t at) { return has(at, 1) ? p[at] : 0; }
  int8_t s8(size_t at) { return static_cast<int8_t>(u8(at)); }
  uint16_t u16(size_t at) { return has(at, 2) ? static_cast<uint16_t>(p[at] | p[at + 1] << 8) : 0; }
  int16_t s16(size_t at) { return static_cast<int16_t>(u16(at)); }
  int16_t s16be(size_t at) {
    return has(at, 2) ? static_cast<int16_t>(p[at] << 8 | p[at + 1]) : 0;
  }
  uint32_t u32(size_t at) {
    return has(at, 4) ? static_cast<uint32_t>(p[at] | p[at + 1] << 8 | p[at + 2] << 16 |
                                              static_cast<uint32_t>(p[at + 3]) << 24)
                      : 0;
  }
  int32_t s32(size_t at) { return static_cast<int32_t>(u32(at)); }
};

struct V3 {
  double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 norm(V3 a) {
  const double l = std::sqrt(dot(a, a));
  return l > 1e-9 ? a * (1.0 / l) : V3{};
}

struct M3 {
  double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  V3 operator*(V3 v) const {
    return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
  }
  M3 operator*(const M3 &o) const {
    M3 r;
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j)
        r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
    return r;
  }
};
M3 rotX(double a) {
  M3 r;
  r.m[1][1] = std::cos(a), r.m[1][2] = -std::sin(a), r.m[2][1] = std::sin(a), r.m[2][2] = std::cos(a);
  return r;
}
M3 rotY(double a) {
  M3 r;
  r.m[0][0] = std::cos(a), r.m[0][2] = std::sin(a), r.m[2][0] = -std::sin(a), r.m[2][2] = std::cos(a);
  return r;
}
M3 rotZ(double a) {
  M3 r;
  r.m[0][0] = std::cos(a), r.m[0][1] = -std::sin(a), r.m[1][0] = std::sin(a), r.m[1][1] = std::cos(a);
  return r;
}

// --- Models (SHP + SEQ) ----------------------------------------------------

struct Face {
  int n = 3;
  int v[4] = {};
  uint8_t u[4] = {}, t[4] = {}; // texel coordinates (t: v)
  uint8_t rgb[4][3] = {};       // vertex colours, 0x80 = neutral
  bool both = false;            // drawn from both sides (flag bit 0)
  uint8_t tex = 0;              // 0: the model's texture, 1: the weapon's
};

// A triangle's UV pairs are stored one place ahead of its vertices: vertex
// k takes pair k + 1 (mod 3). The game's own GP0 for Ashley (Status screen),
// his weapon and the same-bone faces of every SHP/ZUD model agree; quads
// keep file order.
void pairTriangleUvs(Face &f) {
  if (f.n != 3)
    return;
  const uint8_t u0 = f.u[0], t0 = f.t[0];
  f.u[0] = f.u[1], f.t[0] = f.t[1];
  f.u[1] = f.u[2], f.t[1] = f.t[2];
  f.u[2] = u0, f.t[2] = t0;
}

struct Model {
  std::vector<int> boneLen, boneParent;
  std::vector<int> vertBone;
  std::vector<V3> verts;
  std::vector<Face> faces;
  int texW = 0, texH = 0;
  std::vector<uint16_t> palette; // up to 256 entries
  Bytes texels;                  // texW * texH
  // A held weapon (attachWeapon): its own 8-bit texture and palette.
  int tex2W = 0, tex2H = 0;
  std::vector<uint16_t> palette2;
  Bytes texels2;
};

std::optional<Model> parseShp(const uint8_t *data, size_t size) {
  Reader r(data, size);
  if (size < 0x138 || std::memcmp(data, "H01", 3) != 0)
    return std::nullopt;
  Model m;
  const int nb = r.u8(4), ng = r.u8(5);
  if (nb == 0 || ng == 0)
    return std::nullopt;
  const size_t faceCount = size_t{r.u16(6)} + r.u16(8) + r.u16(10);
  const size_t magic = r.u32(0xF4) + 0xF8, vertsAt = r.u32(0x130) + 0xF8,
               facesAt = r.u32(0x134) + 0xF8;
  size_t o = 0x138;
  for (int i = 0; i < nb; ++i, o += 16) {
    m.boneLen.push_back(r.s32(o));
    m.boneParent.push_back(r.s8(o + 4));
  }
  std::vector<std::pair<int, int>> groups; // bone, end vertex
  for (int i = 0; i < ng; ++i, o += 4)
    groups.emplace_back(r.s16(o), r.u16(o + 2));
  if (!r.ok || groups.empty())
    return std::nullopt;
  const int nv = groups.back().second;
  size_t g = 0;
  for (int i = 0; i < nv; ++i) {
    while (g < groups.size() && i >= groups[g].second)
      ++g;
    const size_t at = vertsAt + 8 * static_cast<size_t>(i);
    m.verts.push_back({double(r.s16(at)), double(r.s16(at + 2)), double(r.s16(at + 4))});
    const int bone = g < groups.size() ? groups[g].first : 0;
    m.vertBone.push_back(bone >= 0 && bone < nb ? bone : 0);
  }
  o = facesAt;
  for (size_t i = 0; i < faceCount && r.ok; ++i) {
    Face f;
    const uint8_t t0 = r.u8(o);
    size_t len = 0;
    if (t0 == 0x24 || t0 == 0x2C) {
      f.n = t0 == 0x24 ? 3 : 4;
      len = r.u8(o + 1);
      f.both = r.u8(o + 2) & 1;
      for (int k = 0; k < f.n; ++k) {
        f.v[k] = r.u16(o + 4 + 2 * k) / 4;
        f.u[k] = r.u8(o + 4 + 2 * f.n + 2 * k);
        f.t[k] = r.u8(o + 5 + 2 * f.n + 2 * k);
        f.rgb[k][0] = f.rgb[k][1] = f.rgb[k][2] = 0x80;
      }
    } else if (r.u8(o + 11) == 0x34) {
      f.n = 3;
      len = r.u8(o + 15);
      for (int k = 0; k < 3; ++k) {
        f.v[k] = r.u16(o + 2 * k) / 4;
        for (int c = 0; c < 3; ++c)
          f.rgb[k][c] = r.u8(o + 8 + 4 * k + c);
      }
      f.u[0] = r.u8(o + 6), f.t[0] = r.u8(o + 7);
      f.u[1] = r.u8(o + 20), f.t[1] = r.u8(o + 21);
      f.u[2] = r.u8(o + 22), f.t[2] = r.u8(o + 23);
    } else if (r.u8(o + 11) == 0x3C) {
      f.n = 4;
      len = r.u8(o + 15);
      for (int k = 0; k < 4; ++k) {
        f.v[k] = r.u16(o + 2 * k) / 4;
        for (int c = 0; c < 3; ++c)
          f.rgb[k][c] = r.u8(o + 8 + 4 * k + c);
        f.u[k] = r.u8(o + 24 + 2 * k);
        f.t[k] = r.u8(o + 25 + 2 * k);
      }
    } else {
      return std::nullopt;
    }
    if (len < 16)
      return std::nullopt;
    pairTriangleUvs(f);
    bool inRange = true;
    for (int k = 0; k < f.n; ++k)
      inRange = inRange && f.v[k] < nv;
    if (inRange)
      m.faces.push_back(f);
    o += len;
  }
  // The texture, after the magic section.
  size_t t = magic + 8 + r.u32(magic + 4);
  // u32 (not the section's length: the texels follow the palettes by count),
  // flags, w/2, h/2, n; n * 4 bytes of palettes, then w * h texel bytes.
  m.texW = r.u8(t + 5) * 2;
  m.texH = r.u8(t + 6) * 2;
  const size_t nClut = size_t{r.u8(t + 7)} * 2; // palette words
  const size_t pixels = static_cast<size_t>(m.texW) * m.texH;
  const size_t texelsAt = t + 8 + 2 * nClut;
  if (!r.ok || pixels == 0 || !(r.u8(t + 4) & 1) || !r.has(texelsAt, pixels))
    return std::nullopt; // only 8-bit textures (a model sharing another's has none)
  for (size_t i = 0; i < std::min<size_t>(nClut, 256); ++i)
    m.palette.push_back(r.u16(t + 8 + 2 * i));
  m.texels.assign(data + texelsAt, data + texelsAt + pixels);
  if (!r.ok || m.faces.empty())
    return std::nullopt;
  return m;
}

// A WEP (a weapon): "H01", bones u8, groups u8, face counts at 6/8/10; at
// 0x40 the offsets (from 0x10) of the texture, the groups, the vertices and
// the faces; 0x10-byte bones from 0x50 (s32 length, s8 parent); faces as the
// SHP's first kind. The texture: u32, flags, w/2, h/2, a size code (48:
// 16 shared colours + 32 per material palette; 96: 32 + 64), the shared
// colours, seven material palettes and the 8-bit texels. The CLUT the game
// builds is the shared colours then one material's palette (`material`).
std::optional<Model> parseWep(const uint8_t *data, size_t size, int material) {
  Reader r(data, size);
  if (size < 0x60 || std::memcmp(data, "H01", 3) != 0)
    return std::nullopt;
  Model m;
  const int nb = r.u8(4), ng = r.u8(5);
  if (nb == 0 || ng == 0)
    return std::nullopt;
  const size_t faceCount = size_t{r.u16(6)} + r.u16(8) + r.u16(10);
  const size_t texAt = 0x10 + size_t{r.u32(0x40)}, groupsAt = 0x10 + size_t{r.u32(0x44)},
               vertsAt = 0x10 + size_t{r.u32(0x48)}, facesAt = 0x10 + size_t{r.u32(0x4C)};
  for (int i = 0; i < nb; ++i) {
    m.boneLen.push_back(r.s32(0x50 + 16 * i));
    m.boneParent.push_back(r.s8(0x50 + 16 * i + 4));
  }
  std::vector<std::pair<int, int>> groups;
  for (int i = 0; i < ng; ++i)
    groups.emplace_back(r.s16(groupsAt + 4 * i), r.u16(groupsAt + 4 * i + 2));
  if (!r.ok)
    return std::nullopt;
  const int nv = groups.back().second;
  size_t g = 0;
  for (int i = 0; i < nv; ++i) {
    while (g < groups.size() && i >= groups[g].second)
      ++g;
    const size_t at = vertsAt + 8 * static_cast<size_t>(i);
    m.verts.push_back({double(r.s16(at)), double(r.s16(at + 2)), double(r.s16(at + 4))});
    const int bone = g < groups.size() ? groups[g].first : 0;
    m.vertBone.push_back(bone >= 0 && bone < nb ? bone : 0);
  }
  size_t o = facesAt;
  for (size_t i = 0; i < faceCount && r.ok; ++i) {
    Face f;
    const uint8_t t0 = r.u8(o);
    if (t0 != 0x24 && t0 != 0x2C)
      return std::nullopt;
    f.n = t0 == 0x24 ? 3 : 4;
    const size_t len = r.u8(o + 1);
    f.both = r.u8(o + 2) & 1;
    bool inRange = true;
    for (int k = 0; k < f.n; ++k) {
      f.v[k] = r.u16(o + 4 + 2 * k) / 4;
      f.u[k] = r.u8(o + 4 + 2 * f.n + 2 * k);
      f.t[k] = r.u8(o + 5 + 2 * f.n + 2 * k);
      f.rgb[k][0] = f.rgb[k][1] = f.rgb[k][2] = 0x80;
      inRange = inRange && f.v[k] < nv;
    }
    if (len < 16)
      return std::nullopt;
    pairTriangleUvs(f);
    if (inRange)
      m.faces.push_back(f);
    o += len;
  }
  m.texW = r.u8(texAt + 5) * 2;
  m.texH = r.u8(texAt + 6) * 2;
  const int code = r.u8(texAt + 7);
  const size_t common = code == 48 ? 16 : 32, per = code == 48 ? 32 : 64;
  if (!r.ok || (code != 48 && code != 96) || m.texW == 0 || m.texH != 32 || !(r.u8(texAt + 4) & 1))
    return std::nullopt;
  size_t q = texAt + 8;
  for (size_t i = 0; i < common; ++i)
    m.palette.push_back(r.u16(q + 2 * i));
  q += 2 * common;
  const size_t mat = static_cast<size_t>(std::clamp(material, 0, 6));
  for (size_t i = 0; i < per; ++i)
    m.palette.push_back(r.u16(q + 2 * (per * mat + i)));
  q += 2 * per * 7;
  const size_t pixels = static_cast<size_t>(m.texW) * m.texH;
  if (!r.has(q, pixels) || m.faces.empty())
    return std::nullopt;
  m.texels.assign(data + q, data + q + pixels);
  return m;
}

// The first pose of animation `anim`: per bone, the rotation in radians.
std::optional<std::vector<V3>> parseSeqPose(const uint8_t *data, size_t size, int bones,
                                            int anim) {
  Reader r(data, size);
  const int slots = r.u16(0), nb = r.u8(2);
  if (nb != bones || !r.ok)
    return std::nullopt;
  const size_t headers = static_cast<size_t>(r.u32(0xC)) + 8 + slots;
  const size_t stride = 10 + 4 * static_cast<size_t>(nb);
  if (headers < 16 + static_cast<size_t>(slots))
    return std::nullopt;
  const int anims = static_cast<int>((headers - slots - 16) / stride);
  if (anim >= anims)
    return std::nullopt;
  std::vector<V3> pose;
  for (int b = 0; b < nb; ++b) {
    int a = anim;
    for (int depth = 0; depth < 8; ++depth) { // follow the base animation
      const int base = r.s8(16 + a * stride + 2);
      if (base < 0 || base >= anims)
        break;
      a = base;
    }
    const size_t at = headers + r.u16(16 + a * stride + 10 + 2 * b);
    constexpr double kUnit = 2.0 * 3.14159265358979323846 / 4096.0; // 0x1000 a turn
    pose.push_back({r.s16be(at) * kUnit, r.s16be(at + 2) * kUnit, r.s16be(at + 4) * kUnit});
  }
  if (!r.ok)
    return std::nullopt;
  return pose;
}

// A bone's world frame: its rotation and where it starts.
struct Frames {
  std::vector<M3> rot;
  std::vector<V3> pos;
};

Frames boneFrames(const Model &m, const std::vector<V3> &pose) {
  const int nb = static_cast<int>(m.boneLen.size());
  Frames f;
  f.rot.resize(nb);
  f.pos.resize(nb);
  std::vector<int> done(nb, 0);
  std::function<void(int, int)> build = [&](int i, int depth) {
    if (done[i] || depth > nb)
      return;
    const M3 own = i < static_cast<int>(pose.size())
                       ? rotZ(pose[i].z) * rotY(pose[i].y) * rotX(pose[i].x)
                       : M3{};
    const int p = m.boneParent[i];
    if (p >= 0 && p < nb && p != i) {
      build(p, depth + 1);
      f.rot[i] = f.rot[p] * own;
      f.pos[i] = f.pos[p] + f.rot[p] * V3{-double(m.boneLen[p]), 0, 0};
    } else {
      f.rot[i] = own;
    }
    done[i] = 1;
  };
  for (int i = 0; i < nb; ++i)
    build(i, 0);
  return f;
}

// Model-space vertices in the pose (PS1 axes: y down).
std::vector<V3> posed(const Model &m, const Frames &f) {
  std::vector<V3> out;
  for (size_t v = 0; v < m.verts.size(); ++v) {
    const int b = m.vertBone[v];
    out.push_back(f.pos[b] + f.rot[b] * m.verts[v]);
  }
  return out;
}

// Puts `wep` in the model's hand: its root sits on the body's weapon bone
// (22, whose pose in the animation turns the blade). Its faces join the body's,
// drawn with the second texture.
constexpr int kWeaponBone = 22;
// The material palette of the weapon Ashley starts with: the game's CLUT
// for OBJ/10.WEP on the Status screen is the shared colours + palette 1.
constexpr int kAshleyWeaponMaterial = 1;
void attachWeapon(Model &body, const Frames &bodyFrames, const Model &wep, std::vector<V3> &pts) {
  if (kWeaponBone >= static_cast<int>(bodyFrames.rot.size()))
    return;
  const Frames wf = boneFrames(wep, {}); // the weapon's own bones keep their rest pose
  const M3 &hr = bodyFrames.rot[kWeaponBone];
  const V3 &hp = bodyFrames.pos[kWeaponBone];
  const int base = static_cast<int>(pts.size());
  for (const V3 &v : posed(wep, wf))
    pts.push_back(hp + hr * v);
  for (Face f : wep.faces) {
    for (int k = 0; k < f.n; ++k)
      f.v[k] += base;
    f.tex = 1;
    body.faces.push_back(f);
  }
  body.tex2W = wep.texW, body.tex2H = wep.texH;
  body.palette2 = wep.palette;
  body.texels2 = wep.texels;
}

// --- Drawing through the GPU -------------------------------------------------

// The still is drawn at (0, 256) in a private VRAM; textures go elsewhere.
constexpr int kFbX = 0, kFbY = 256;

struct Gp0 {
  gpu::GPU &g;
  void w(uint32_t v) { g.writeGP0(v); }
  void upload(int x, int y, int wd, int ht, const uint16_t *px) {
    if (wd <= 0 || ht <= 0) // a size of 0 is a whole-VRAM transfer to the GPU
      return;
    w(0xA0000000u);
    w(static_cast<uint32_t>(y) << 16 | static_cast<uint32_t>(x));
    w(static_cast<uint32_t>(ht) << 16 | static_cast<uint32_t>(wd));
    const size_t n = static_cast<size_t>(wd) * ht;
    for (size_t i = 0; i < n; i += 2)
      w(px[i] | (i + 1 < n ? static_cast<uint32_t>(px[i + 1]) << 16 : 0u));
  }
  void setup(bool dither) {
    w(0xE3000000u | kFbY << 10 | kFbX);
    w(0xE4000000u | (kFbY + kStillH - 1) << 10 | (kFbX + kStillW - 1));
    w(0xE5000000u | kFbY << 11 | kFbX);
    w(0xE6000000u);
    w(0xE1000000u | (dither ? 1u << 9 : 0u) | 1u << 10);
  }
  void fill(uint32_t bgr) {
    w(0x02000000u | bgr);
    w(static_cast<uint32_t>(kFbY) << 16 | kFbX);
    w(static_cast<uint32_t>(kStillH) << 16 | kStillW);
  }
};

uint32_t xy(int x, int y) {
  return static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16 | static_cast<uint16_t>(x);
}
uint32_t bgr(int r, int g, int b) {
  auto c = [](int v) { return static_cast<uint32_t>(std::clamp(v, 0, 255)); };
  return c(r) | c(g) << 8 | c(b) << 16;
}

// A finished frame from `g` as RGB, kStillW x kStillH.
Bytes readFrame(const gpu::GPU &g, bool trueColor) {
  std::vector<uint8_t> full;
  uint32_t w = 0, h = 0;
  if (trueColor) {
    if (!g.composeTrueColorDisplay(full))
      return {};
    gpu::displaySize(g.liveDisplayState(), w, h);
  } else {
    gpu::composeDisplay(g, g.getVRAM(), full, w, h);
  }
  Bytes out(static_cast<size_t>(kStillW) * kStillH * 3);
  if (w < static_cast<uint32_t>(kStillW) || h < static_cast<uint32_t>(kStillH) ||
      full.size() < static_cast<size_t>(w) * h * 3)
    return {};
  for (int y = 0; y < kStillH; ++y)
    std::memcpy(out.data() + static_cast<size_t>(y) * kStillW * 3,
                full.data() + static_cast<size_t>(y) * w * 3, kStillW * 3);
  return out;
}

// Draws `scene` into a fresh GPU, once per look.
Still renderLooks(const std::string &name, const std::function<void(Gp0 &)> &scene) {
  Still s;
  s.name = name;
  s.w = kStillW;
  s.h = kStillH;
  for (int look = 0; look < static_cast<int>(StillLook::Count); ++look) {
    gpu::GPU g;
    g.writeGP1(0x05000000u | kFbY << 10 | kFbX); // the display shows the still
    g.setDither(gpu::DitherMode::Auto);
    Gp0 gp{g};
    scene(gp);
    s.rgb[look] = readFrame(g, false);
  }
  return s;
}

// The save screen's backdrop (TITLE.PRG), drawn as the game's own 8-bit
// sprite, centred on the cross.
struct Backdrop {
  std::vector<uint16_t> clut;   // 256
  std::vector<uint16_t> texels; // 96 x 240 words (192 x 240 8-bit)
};
constexpr int kBackdropTexX = 768, kBackdropTexY = 256, kBackdropClutY = 508;
constexpr int kModelTexX = 640, kModelTexY = 0, kModelClutY = 504;
constexpr int kWeaponTexX = 704, kWeaponClutY = 505; // beside the model's texture

void drawBackdrop(Gp0 &gp, const Backdrop *bd, bool dither) {
  gp.setup(dither);
  gp.fill(0);
  if (!bd)
    return;
  gp.upload(kBackdropTexX, kBackdropTexY, 96, 240, bd->texels.data());
  gp.upload(0, kBackdropClutY, 256, 1, bd->clut.data());
  // 8-bit page at (768, 256); a 160x120 window about the cross's centre.
  gp.w(0xE1000000u | (kBackdropTexX / 64) | 1u << 4 | 1u << 7 | (dither ? 1u << 9 : 0u) |
       1u << 10);
  const int u0 = (192 - kStillW) / 2, v0 = 104 - kStillH / 2;
  gp.w(0x65808080u);
  gp.w(xy(0, 0));
  gp.w(static_cast<uint32_t>(kBackdropClutY << 6 | 0) << 16 | v0 << 8 | u0);
  gp.w(static_cast<uint32_t>(kStillH) << 16 | kStillW);
}

struct Camera {
  double yaw = 0, pitch = 0;
  double fill = 0.9; // the share of the still the subject spans
  // 1: the whole subject fits; less: only the top share of its height does
  // (a bust shot; the rest runs off the bottom).
  double focus = 1.0;
};

// Projects `pts` (PS1 axes) for `view`, fitted into the still: screen x, y
// and depth per point.
struct Projected {
  std::vector<double> sx, sy, z;
};
Projected project(const std::vector<V3> &pts, const Camera &view, double distanceScale) {
  const M3 r = rotX(-view.pitch) * rotY(view.yaw);
  std::vector<V3> q;
  V3 lo{1e18, 1e18, 1e18}, hi{-1e18, -1e18, -1e18};
  for (const V3 &p : pts) {
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  const V3 centre = (lo + hi) * 0.5;
  const double extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1.0});
  const double dist = extent * distanceScale;
  Projected out;
  double minX = 1e18, maxX = -1e18, minY = 1e18, maxY = -1e18;
  for (const V3 &p : pts) {
    const V3 v = r * (p - centre);
    const double z = v.z + dist;
    const double px = v.x / z, py = v.y / z;
    out.sx.push_back(px);
    out.sy.push_back(py);
    out.z.push_back(z);
    minX = std::min(minX, px), maxX = std::max(maxX, px);
    minY = std::min(minY, py), maxY = std::max(maxY, py);
  }
  if (view.focus < 1.0) { // fit the top band only
    const double band = minY + view.focus * (maxY - minY);
    maxY = band;
    minX = 1e18, maxX = -1e18;
    for (size_t i = 0; i < out.sx.size(); ++i)
      if (out.sy[i] <= band) {
        minX = std::min(minX, out.sx[i]);
        maxX = std::max(maxX, out.sx[i]);
      }
  }
  const double s = std::min(kStillW * view.fill / std::max(maxX - minX, 1e-9),
                            kStillH * view.fill / std::max(maxY - minY, 1e-9));
  const double ox = kStillW / 2.0 - s * (minX + maxX) / 2.0;
  const double oy = kStillH / 2.0 - s * (minY + maxY) / 2.0;
  for (size_t i = 0; i < pts.size(); ++i) {
    out.sx[i] = out.sx[i] * s + ox;
    out.sy[i] = out.sy[i] * s + oy;
  }
  return out;
}

// One posed model, lit per vertex, sorted back to front and drawn as the
// game's own primitives: Gouraud-shaded, texture-modulated polygons.
void drawModel(Gp0 &gp, const Model &m, const std::vector<V3> &pts, const Camera &view,
               bool dither) {
  std::vector<uint16_t> tex(m.texels.size() / 2);
  for (size_t i = 0; i < tex.size(); ++i)
    tex[i] = static_cast<uint16_t>(m.texels[2 * i] | m.texels[2 * i + 1] << 8);
  gp.upload(kModelTexX, kModelTexY, m.texW / 2, m.texH, tex.data());
  std::vector<uint16_t> clut(m.palette);
  clut.resize(256, 0);
  gp.upload(0, kModelClutY, 256, 1, clut.data());
  if (!m.texels2.empty()) {
    std::vector<uint16_t> tex2(m.texels2.size() / 2);
    for (size_t i = 0; i < tex2.size(); ++i)
      tex2[i] = static_cast<uint16_t>(m.texels2[2 * i] | m.texels2[2 * i + 1] << 8);
    gp.upload(kWeaponTexX, 0, m.tex2W / 2, m.tex2H, tex2.data());
    std::vector<uint16_t> clut2(m.palette2);
    clut2.resize(256, 0);
    gp.upload(0, kWeaponClutY, 256, 1, clut2.data());
  }
  gp.setup(dither);

  const Projected pr = project(pts, view, 4.0);
  // Normals, from the faces' winding; vertex normals average them.
  const M3 r = rotX(-view.pitch) * rotY(view.yaw);
  std::vector<V3> vn(pts.size());
  std::vector<V3> fnormal;
  int towards = 0;
  for (const Face &f : m.faces) {
    const V3 a = r * pts[f.v[0]], b = r * pts[f.v[1]], c = r * pts[f.v[2]];
    const V3 n = norm(cross(b - a, c - a));
    fnormal.push_back(n);
    towards += n.z < 0 ? 1 : -1;
  }
  const double flip = towards >= 0 ? 1.0 : -1.0; // the faces' outward side
  for (size_t i = 0; i < m.faces.size(); ++i)
    for (int k = 0; k < m.faces[i].n; ++k)
      vn[m.faces[i].v[k]] = vn[m.faces[i].v[k]] + fnormal[i] * flip;
  const V3 light = norm({-0.55, -0.75, -0.45}); // up, left, towards the viewer

  std::vector<std::pair<double, size_t>> order;
  for (size_t i = 0; i < m.faces.size(); ++i) {
    double z = 0;
    for (int k = 0; k < m.faces[i].n; ++k)
      z += pr.z[m.faces[i].v[k]];
    order.emplace_back(-z / m.faces[i].n, i);
  }
  std::sort(order.begin(), order.end());
  const uint32_t clutWords[2] = {static_cast<uint32_t>(kModelClutY << 6) << 16,
                                 static_cast<uint32_t>(kWeaponClutY << 6) << 16};
  const uint32_t tpages[2] = {
      static_cast<uint32_t>((kModelTexX / 64) | (kModelTexY / 256) << 4 | 1u << 7) << 16,
      static_cast<uint32_t>((kWeaponTexX / 64) | 1u << 7) << 16};
  for (const auto &[negZ, i] : order) {
    const Face &f = m.faces[i];
    // Back faces: the game culls them (single-sided polygons).
    const double ax = pr.sx[f.v[1]] - pr.sx[f.v[0]], ay = pr.sy[f.v[1]] - pr.sy[f.v[0]];
    const double bx = pr.sx[f.v[2]] - pr.sx[f.v[0]], by = pr.sy[f.v[2]] - pr.sy[f.v[0]];
    if (!f.both && (ax * by - ay * bx) * flip > 0)
      continue;
    uint32_t words[12];
    int nw = 0;
    for (int k = 0; k < f.n; ++k) {
      const int v = f.v[k];
      // n points out of the surface; light points from the light.
      const double lit = 0.6 + 0.75 * std::max(0.0, -dot(norm(vn[v]), light));
      const double l = std::min(lit, 1.4);
      words[nw++] = bgr(static_cast<int>(f.rgb[k][0] * l), static_cast<int>(f.rgb[k][1] * l),
                        static_cast<int>(f.rgb[k][2] * l));
      words[nw++] = xy(static_cast<int>(std::lround(pr.sx[v])),
                       static_cast<int>(std::lround(pr.sy[v])));
      const uint32_t uv = static_cast<uint32_t>(f.t[k]) << 8 | f.u[k];
      words[nw++] = uv | (k == 0 ? clutWords[f.tex] : k == 1 ? tpages[f.tex] : 0u);
    }
    words[0] |= static_cast<uint32_t>(f.n == 3 ? 0x34 : 0x3C) << 24;
    for (int k = 0; k < nw; ++k)
      gp.w(words[k]);
  }
}

// --- Rooms (ZND + MPD) -------------------------------------------------------

struct RoomPoly {
  int n = 3;
  uint8_t cmd = 0x34;
  V3 p[4];
  uint8_t rgb[4][3] = {};
  uint8_t u[4] = {}, t[4] = {};
  uint16_t clut = 0, tpage = 0;
};

std::optional<std::vector<RoomPoly>> parseMpd(const Bytes &d) {
  Reader r(d.data(), d.size());
  const size_t room = r.u32(0);
  const size_t geomLen = r.u32(room);
  size_t o = room + 0x60;
  const size_t end = o + geomLen;
  const uint32_t groups = r.u32(o);
  o += 4;
  if (!r.ok || groups == 0 || groups > 4096 || end > d.size())
    return std::nullopt;
  std::vector<int> scale;
  for (uint32_t g = 0; g < groups; ++g)
    scale.push_back((r.u8(o + 0x40 * g + 1) & 0x08) ? 1 : 8);
  o += 0x40 * static_cast<size_t>(groups);
  std::vector<RoomPoly> polys;
  for (uint32_t g = 0; g < groups && r.ok; ++g) {
    const uint32_t tris = r.u32(o), quads = r.u32(o + 4);
    o += 8;
    if (tris + quads > 100000)
      return std::nullopt;
    for (uint32_t i = 0; i < tris + quads && r.ok; ++i) {
      RoomPoly p;
      p.n = i < tris ? 3 : 4;
      const V3 p1{double(r.s16(o)), double(r.s16(o + 2)), double(r.s16(o + 4))};
      auto rel = [&](size_t at) {
        return p1 + V3{double(r.s8(at)), double(r.s8(at + 1)), double(r.s8(at + 2))} * scale[g];
      };
      p.p[0] = p1, p.p[1] = rel(o + 6), p.p[2] = rel(o + 9);
      const size_t colAt[4] = {0x0C, 0x10, 0x14, 0x24};
      for (int k = 0; k < p.n; ++k)
        for (int c = 0; c < 3; ++c)
          p.rgb[k][c] = r.u8(o + colAt[k] + c);
      p.cmd = r.u8(o + 0x0F);
      p.u[0] = r.u8(o + 0x18), p.t[0] = r.u8(o + 0x19);
      p.u[1] = r.u8(o + 0x1C), p.t[1] = r.u8(o + 0x1D);
      p.u[2] = r.u8(o + 0x13), p.t[2] = r.u8(o + 0x17);
      p.clut = r.u16(o + 0x1A);
      p.tpage = r.u16(o + 0x1E);
      if (p.n == 4) {
        p.p[3] = rel(o + 0x20);
        p.u[3] = r.u8(o + 0x23), p.t[3] = r.u8(o + 0x27);
      }
      o += p.n == 3 ? 0x20 : 0x28;
      // Only the textured, shaded polygons this table is known to hold.
      const uint8_t base = p.cmd & ~0x02;
      if ((p.n == 3 && base == 0x34) || (p.n == 4 && base == 0x3C))
        polys.push_back(p);
    }
  }
  if (!r.ok || polys.empty())
    return std::nullopt;
  return polys;
}

// The zone's textures and CLUTs: VRAM rectangles, uploaded where the game
// puts them.
bool uploadZoneTextures(Gp0 &gp, const Bytes &znd) {
  Reader r(znd.data(), znd.size());
  size_t o = r.u32(0x10);
  const uint32_t count = r.u32(o + 16);
  o += 20;
  if (!r.ok || count == 0 || count > 256)
    return false;
  for (uint32_t i = 0; i < count && r.ok; ++i) {
    const uint32_t len = r.u32(o);
    const size_t tim = o + 4;
    const int x = r.u16(tim + 12), y = r.u16(tim + 14), w = r.u16(tim + 16), h = r.u16(tim + 18);
    const size_t px = static_cast<size_t>(w) * h;
    if (w == 0 || h == 0 || !r.has(tim + 20, px * 2) || x + w > 1024 || y + h > 512)
      return false;
    // Never over the still itself.
    if (!(x < kFbX + kStillW && y < kFbY + kStillH && x + w > kFbX && y + h > kFbY)) {
      std::vector<uint16_t> words(px);
      std::memcpy(words.data(), znd.data() + tim + 20, px * 2);
      gp.upload(x, y, w, h, words.data());
    }
    o += 4 + len;
  }
  return r.ok;
}

void drawRoom(Gp0 &gp, const std::vector<RoomPoly> &polys, const Camera &view, bool dither) {
  gp.setup(dither);
  gp.fill(0);
  std::vector<V3> pts;
  for (const RoomPoly &p : polys)
    for (int k = 0; k < p.n; ++k)
      pts.push_back(p.p[k]);
  const Projected pr = project(pts, view, 1.6);
  std::vector<std::pair<double, size_t>> order;
  std::vector<size_t> first;
  size_t at = 0;
  for (size_t i = 0; i < polys.size(); ++i) {
    first.push_back(at);
    double z = 0;
    bool behind = false;
    for (int k = 0; k < polys[i].n; ++k) {
      z += pr.z[at + k];
      behind = behind || pr.z[at + k] <= 1.0;
    }
    at += polys[i].n;
    if (!behind)
      order.emplace_back(-z / polys[i].n, i);
  }
  std::sort(order.begin(), order.end());
  for (const auto &[negZ, i] : order) {
    const RoomPoly &p = polys[i];
    const size_t b = first[i];
    // The game culls back faces (the walls nearest the camera).
    const double ax = pr.sx[b + 1] - pr.sx[b], ay = pr.sy[b + 1] - pr.sy[b];
    const double bx = pr.sx[b + 2] - pr.sx[b], by = pr.sy[b + 2] - pr.sy[b];
    if (ax * by - ay * bx < 0)
      continue;
    bool huge = false;
    for (int k = 0; k < p.n; ++k)
      huge = huge || std::abs(pr.sx[b + k]) > 1000 || std::abs(pr.sy[b + k]) > 500;
    if (huge)
      continue;
    for (int k = 0; k < p.n; ++k) {
      uint32_t col = bgr(p.rgb[k][0], p.rgb[k][1], p.rgb[k][2]);
      if (k == 0)
        col |= static_cast<uint32_t>(p.cmd) << 24;
      gp.w(col);
      gp.w(xy(static_cast<int>(std::lround(pr.sx[b + k])),
              static_cast<int>(std::lround(pr.sy[b + k]))));
      const uint32_t uv = static_cast<uint32_t>(p.t[k]) << 8 | p.u[k];
      gp.w(uv | (k == 0   ? static_cast<uint32_t>(p.clut) << 16
                 : k == 1 ? static_cast<uint32_t>(p.tpage) << 16
                          : 0u));
    }
  }
}

// --- TITLE.PRG -----------------------------------------------------------------

constexpr size_t kTitlePrgSize = 554568; // the USA disc's
constexpr size_t kTitleBgAt = 0xE2D4, kTitleBgWords = 222932 / 4;
constexpr size_t kSaveBgAt = 0x68A68;

std::optional<Backdrop> saveScreenBackdrop(const Bytes &prg) {
  if (prg.size() != kTitlePrgSize)
    return std::nullopt;
  Backdrop b;
  Reader r(prg.data(), prg.size());
  for (int i = 0; i < 256; ++i)
    b.clut.push_back(r.u16(kSaveBgAt + 2 * i));
  for (int i = 0; i < 96 * 240; ++i)
    b.texels.push_back(r.u16(kSaveBgAt + 512 + 2 * i));
  if (!r.ok)
    return std::nullopt;
  return b;
}

std::optional<Still> titleStill(const Bytes &prg) {
  if (prg.size() != kTitlePrgSize)
    return std::nullopt;
  Reader r(prg.data(), prg.size());
  constexpr int W = 544, H = 576;
  std::vector<uint16_t> px;
  px.reserve(static_cast<size_t>(W) * H);
  const size_t full = static_cast<size_t>(W) * H;
  for (size_t i = 0; i < kTitleBgWords && r.ok && px.size() < full;) {
    const uint32_t run = r.u32(kTitleBgAt + 4 * i++);
    for (uint32_t z = 0; z < (run & 0xFFFF) && px.size() < full; ++z)
      px.insert(px.end(), {0, 0});
    for (uint32_t k = 0; k < (run >> 16) && r.ok && px.size() < full; ++k) {
      const uint32_t w = r.u32(kTitleBgAt + 4 * i++);
      px.push_back(static_cast<uint16_t>(w));
      px.push_back(static_cast<uint16_t>(w >> 16));
    }
  }
  if (!r.ok || px.size() < static_cast<size_t>(W) * 448)
    return std::nullopt;
  // The screen is the 512x448 (interlaced) picture at x 32; shown here at a
  // quarter, each pixel the mean of a 4x4 block (uniform: never stretched).
  constexpr int kQ = 4, outW = 512 / kQ, outH = 448 / kQ;
  Still s;
  s.name = "Title screen";
  s.w = kStillW;
  s.h = kStillH;
  Bytes rgb(static_cast<size_t>(kStillW) * kStillH * 3, 0);
  const int ox = (kStillW - outW) / 2, oy = (kStillH - outH) / 2;
  for (int y = 0; y < outH; ++y)
    for (int x = 0; x < outW; ++x) {
      int acc[3] = {};
      for (int dy = 0; dy < kQ; ++dy)
        for (int dx = 0; dx < kQ; ++dx) {
          const uint16_t p = px[static_cast<size_t>(y * kQ + dy) * W + 32 + x * kQ + dx];
          acc[0] += (p & 31) << 3, acc[1] += ((p >> 5) & 31) << 3, acc[2] += ((p >> 10) & 31) << 3;
        }
      uint8_t *o = rgb.data() + (static_cast<size_t>(oy + y) * kStillW + ox + x) * 3;
      for (int c = 0; c < 3; ++c)
        o[c] = static_cast<uint8_t>(acc[c] / (kQ * kQ));
    }
  s.rgb[0] = std::move(rgb); // a picture: every look is the same
  return s;
}

} // namespace

std::vector<Still> renderFirstBootStills(const DiscFileReader &read, std::string &log,
                                         const std::string &roomOverride) {
  std::vector<Still> out;
  auto note = [&](const std::string &s) { log += s + "\n"; };
  const auto prg = read("TITLE/TITLE.PRG");
  std::optional<Backdrop> backdrop;
  if (prg)
    backdrop = saveScreenBackdrop(*prg);
  if (!backdrop)
    note("no save screen backdrop (TITLE/TITLE.PRG): models on black");

  auto modelStill = [&](const std::string &name, const uint8_t *shp, size_t shpSize,
                        const uint8_t *seq, size_t seqSize, const Camera &view,
                        const Bytes *weapon = nullptr) {
    auto m = parseShp(shp, shpSize);
    if (!m) {
      note(name + ": the model doesn't parse");
      return;
    }
    const auto pose = parseSeqPose(seq, seqSize, static_cast<int>(m->boneLen.size()), 0);
    if (!pose) {
      note(name + ": the animation doesn't parse");
      return;
    }
    const Frames frames = boneFrames(*m, *pose);
    std::vector<V3> pts = posed(*m, frames);
    if (weapon) {
      if (const auto w = parseWep(weapon->data(), weapon->size(), kAshleyWeaponMaterial))
        attachWeapon(*m, frames, *w, pts);
      else
        note(name + ": the weapon doesn't parse");
    }
    out.push_back(renderLooks(name, [&](Gp0 &gp) {
      const bool dither = true; // the game's E1 asks for it; the setting decides
      drawBackdrop(gp, backdrop ? &*backdrop : nullptr, dither);
      drawModel(gp, *m, pts, view, dither);
    }));
  };

  // Ashley: OBJ/00.SHP (the model the field draws: its texture is the one
  // the game uploads for him) in the first pose of OBJ/00_COM.SEQ (the
  // standing idle), the Short Sword (OBJ/10.WEP, the one he starts with)
  // in his right hand; framed from the waist up so the face reads.
  if (const auto shp = read("OBJ/00.SHP"), seq = read("OBJ/00_COM.SEQ"); shp && seq) {
    const auto wep = read("OBJ/10.WEP");
    modelStill("Ashley", shp->data(), shp->size(), seq->data(), seq->size(),
               {0.55, 0.08, 0.95, 0.76}, wep ? &*wep : nullptr);
  }
  else
    note("Ashley: OBJ/00.SHP or OBJ/00_COM.SEQ missing");

  // The Dragon: its ZUD (the zone's enemy file) holds the SHP and the SEQ.
  if (const auto zud = read("MAP/Z017U00.ZUD"); zud && zud->size() > 0x30) {
    Reader r(zud->data(), zud->size());
    const size_t shpAt = r.u32(0x08), shpLen = r.u32(0x0C), seqAt = r.u32(0x28),
                 seqLen = r.u32(0x2C);
    if (r.ok && r.has(shpAt, shpLen) && r.has(seqAt, seqLen) && seqLen > 0)
      modelStill("Dragon", zud->data() + shpAt, shpLen, zud->data() + seqAt, seqLen,
                 {0.8, 0.18, 0.92});
    else
      note("Dragon: MAP/Z017U00.ZUD has no model");
  } else {
    note("Dragon: MAP/Z017U00.ZUD missing");
  }

  if (prg) {
    if (auto t = titleStill(*prg))
      out.push_back(std::move(*t));
    else
      note("title screen: TITLE/TITLE.PRG isn't the expected one");
  }

  // A torch-lit Wine Cellar room: its baked vertex lighting is Gouraud
  // shading everywhere, so the dither shows over the whole picture.
  std::string zone = "ZONE009", map = "MAP021"; // Room of Rotten Grapes
  if (const size_t c = roomOverride.find(':'); c != std::string::npos) {
    zone = roomOverride.substr(0, c);
    map = roomOverride.substr(c + 1);
  }
  const auto znd = read("MAP/" + zone + ".ZND"), mpd = read("MAP/" + map + ".MPD");
  const auto polys = mpd ? parseMpd(*mpd) : std::nullopt;
  if (znd && polys) {
    out.push_back(renderLooks("Wine Cellar", [&](Gp0 &gp) {
      if (!uploadZoneTextures(gp, *znd))
        note("room: the zone's textures don't parse");
      drawRoom(gp, *polys, {0.785, 0.7, 1.6}, true);
    }));
  } else {
    note(fmt::format("room: MAP/{}.ZND or MAP/{}.MPD missing or unreadable", zone, map));
  }

  // A look that failed to read back keeps only the Original one.
  for (Still &s : out)
    if (s.rgb[0].size() != static_cast<size_t>(s.w) * s.h * 3)
      s.rgb[0].assign(static_cast<size_t>(s.w) * s.h * 3, 0);
  return out;
}

// --- Cache ---------------------------------------------------------------------

namespace {
constexpr char kCacheMagic[8] = {'I', 'T', 'S', 'T', 'I', 'L', 'L', '2'};
}

bool saveStills(const std::filesystem::path &file, uint64_t key, const std::vector<Still> &stills) {
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  const std::filesystem::path tmp = file.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f)
      return false;
    auto put32 = [&](uint32_t v) { f.write(reinterpret_cast<const char *>(&v), 4); };
    f.write(kCacheMagic, 8);
    f.write(reinterpret_cast<const char *>(&key), 8);
    put32(static_cast<uint32_t>(stills.size()));
    for (const Still &s : stills) {
      put32(static_cast<uint32_t>(s.name.size()));
      f.write(s.name.data(), static_cast<std::streamsize>(s.name.size()));
      put32(static_cast<uint32_t>(s.w));
      put32(static_cast<uint32_t>(s.h));
      for (const auto &look : s.rgb) {
        put32(static_cast<uint32_t>(look.size()));
        f.write(reinterpret_cast<const char *>(look.data()), static_cast<std::streamsize>(look.size()));
      }
    }
    f.close();
    if (!f) {
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  std::filesystem::rename(tmp, file, ec);
  return !ec;
}

bool loadStills(const std::filesystem::path &file, uint64_t key, std::vector<Still> &stills) {
  std::ifstream f(file, std::ios::binary);
  if (!f)
    return false;
  char magic[8];
  uint64_t k = 0;
  f.read(magic, 8);
  f.read(reinterpret_cast<char *>(&k), 8);
  if (!f || std::memcmp(magic, kCacheMagic, 8) != 0 || k != key)
    return false;
  auto get32 = [&]() {
    uint32_t v = 0;
    f.read(reinterpret_cast<char *>(&v), 4);
    return v;
  };
  const uint32_t n = get32();
  if (!f || n > 16)
    return false;
  std::vector<Still> out(n);
  for (Still &s : out) {
    const uint32_t len = get32();
    if (!f || len > 256)
      return false;
    s.name.resize(len);
    f.read(s.name.data(), len);
    s.w = static_cast<int>(get32());
    s.h = static_cast<int>(get32());
    if (s.w != kStillW || s.h != kStillH)
      return false;
    for (auto &look : s.rgb) {
      const uint32_t sz = get32();
      if (!f || (sz != 0 && sz != static_cast<uint32_t>(s.w * s.h * 3)))
        return false;
      look.resize(sz);
      f.read(reinterpret_cast<char *>(look.data()), sz);
    }
    if (!f || s.rgb[0].empty())
      return false;
  }
  stills = std::move(out);
  return true;
}

// --- Drawing on the menu ---------------------------------------------------------

void drawStill(Canvas &c, int x, int y, int w, int h, const Still &s, StillLook look) {
  if (w <= 4 || h <= 4)
    return;
  drawWindow(c, x, y, w, h);
  const auto &rgb = s.look(look);
  const int iw = std::min(w - 4, s.w), ih = std::min(h - 4, s.h);
  const int sx = (s.w - iw) / 2, sy = (s.h - ih) / 2;
  const int dx = x + 2 + (w - 4 - iw) / 2, dy = y + 2 + (h - 4 - ih) / 2;
  for (int yy = 0; yy < ih; ++yy)
    for (int xx = 0; xx < iw; ++xx) {
      const uint8_t *p = rgb.data() + (static_cast<size_t>(sy + yy) * s.w + sx + xx) * 3;
      c.put(dx + xx, dy + yy, {p[0], p[1], p[2]});
    }
}

} // namespace ps1::ui
