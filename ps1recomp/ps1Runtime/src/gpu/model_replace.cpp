// ps1Runtime -- model replacement: glTF loading, WEP parsing, GTE capture.
// See runtime/gpu/model_replace.h and docs/notes/model-replacement.md.

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#include <runtime/gpu/model_replace.h>
#include <runtime/profile.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

namespace ps1::gpu::modelrep {

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> readAll(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
int16_t rd16s(const uint8_t *p) { return static_cast<int16_t>(p[0] | p[1] << 8); }
uint16_t rd16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

// The image a material samples: decoded once per glTF image.
int imageOf(const cgltf_data *data, const cgltf_material *m, const fs::path &dir,
            std::map<const cgltf_image *, int> &done, Model &out, std::string &warn) {
  if (!m || !m->has_pbr_metallic_roughness)
    return -1;
  const cgltf_texture *t = m->pbr_metallic_roughness.base_color_texture.texture;
  if (!t || !t->image)
    return -1;
  const cgltf_image *im = t->image;
  if (auto it = done.find(im); it != done.end())
    return it->second;
  std::vector<uint8_t> bytes;
  if (im->buffer_view && im->buffer_view->buffer->data) {
    const auto *p = static_cast<const uint8_t *>(im->buffer_view->buffer->data) + im->buffer_view->offset;
    bytes.assign(p, p + im->buffer_view->size);
  } else if (im->uri && std::strncmp(im->uri, "data:", 5) != 0) {
    std::string uri = im->uri;
    cgltf_decode_uri(uri.data());
    uri.resize(std::strlen(uri.c_str()));
    bytes = readAll(dir / fs::u8path(uri));
  }
  texrep::RgbaImage img;
  std::string err;
  if (bytes.empty() || !texrep::decodePng(bytes, img, err)) {
    warn = "texture " + std::string(im->uri ? im->uri : "(embedded)") + ": " +
           (bytes.empty() ? std::string("not found") : err);
    done[im] = -1;
    return -1;
  }
  out.images.push_back(std::move(img));
  done[im] = static_cast<int>(out.images.size()) - 1;
  (void)data;
  return done[im];
}

} // namespace

bool loadModel(const std::string &path, Model &out, std::string &err) {
  out = {};
  cgltf_options opt{};
  cgltf_data *data = nullptr;
  if (cgltf_parse_file(&opt, path.c_str(), &data) != cgltf_result_success) {
    err = "not a glTF file";
    return false;
  }
  struct Free {
    cgltf_data *d;
    ~Free() { cgltf_free(d); }
  } guard{data};
  if (cgltf_load_buffers(&opt, data, path.c_str()) != cgltf_result_success) {
    err = "its buffers could not be read";
    return false;
  }
  if (cgltf_validate(data) != cgltf_result_success) {
    err = "invalid glTF";
    return false;
  }
  const fs::path dir = fs::u8path(path).parent_path();
  std::map<const cgltf_image *, int> images;
  std::string warn;
  bool first = true;
  for (size_t ni = 0; ni < data->nodes_count; ++ni) {
    const cgltf_node &node = data->nodes[ni];
    if (!node.mesh)
      continue;
    float m[16];
    cgltf_node_transform_world(&node, m);
    // A skinned mesh is in its bind pose (the model space): the node's own
    // transform does not apply (glTF 2.0). Its joints name the game's bones.
    std::vector<uint8_t> jointBone;
    if (node.skin) {
      std::fill_n(m, 16, 0.0f);
      m[0] = m[5] = m[10] = m[15] = 1.0f;
      for (size_t j = 0; j < node.skin->joints_count; ++j) {
        const cgltf_node *jn = node.skin->joints[j];
        int bone = static_cast<int>(j);
        if (jn && jn->name && std::strncmp(jn->name, "bone", 4) == 0)
          bone = std::atoi(jn->name + 4);
        bone = std::clamp(bone, 0, 255);
        jointBone.push_back(static_cast<uint8_t>(bone));
        // Its inverse bind matrix (glTF: column-major, metres, +Y up) in
        // game space: S L S and 100 S t, S = diag(1, -1, -1).
        float ib[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        if (node.skin->inverse_bind_matrices)
          cgltf_accessor_read_float(node.skin->inverse_bind_matrices, j, ib, 16);
        if (out.ibm.size() <= static_cast<size_t>(bone)) {
          out.ibm.resize(bone + 1);
          out.hasIbm.resize(bone + 1, 0);
        }
        static const float S[3] = {1, -1, -1};
        std::array<float, 12> &g = out.ibm[bone];
        for (int r = 0; r < 3; ++r) {
          for (int c = 0; c < 3; ++c)
            g[r * 3 + c] = S[r] * ib[c * 4 + r] * S[c];
          g[9 + r] = S[r] * ib[12 + r] * kUnitsPerMetre;
        }
        out.hasIbm[bone] = 1;
      }
    }
    int nodeGroup = -1; // a room's node "group<N>": the original's group
    if (node.name && std::strncmp(node.name, "group", 5) == 0 && node.name[5] >= '0' &&
        node.name[5] <= '9')
      nodeGroup = std::atoi(node.name + 5);
    for (size_t pi = 0; pi < node.mesh->primitives_count; ++pi) {
      const cgltf_primitive &prim = node.mesh->primitives[pi];
      if (prim.type != cgltf_primitive_type_triangles)
        continue;
      const cgltf_accessor *apos = nullptr, *anrm = nullptr, *auv = nullptr, *ajnt = nullptr,
                           *awgt = nullptr, *acol = nullptr;
      for (size_t a = 0; a < prim.attributes_count; ++a) {
        const cgltf_attribute &at = prim.attributes[a];
        if (at.type == cgltf_attribute_type_position)
          apos = at.data;
        else if (at.type == cgltf_attribute_type_normal)
          anrm = at.data;
        else if (at.type == cgltf_attribute_type_texcoord && at.index == 0)
          auv = at.data;
        else if (at.type == cgltf_attribute_type_color && at.index == 0)
          acol = at.data;
        else if (at.type == cgltf_attribute_type_joints && at.index == 0)
          ajnt = at.data;
        else if (at.type == cgltf_attribute_type_weights && at.index == 0)
          awgt = at.data;
      }
      if (!apos)
        continue;
      Mesh mesh;
      mesh.group = nodeGroup;
      if (nodeGroup >= 0)
        out.hasGroups = true;
      const size_t n = apos->count;
      mesh.pos.resize(n * 3);
      mesh.nrm.assign(n * 3, 0.0f);
      mesh.uv.assign(n * 2, 0.0f);
      if (acol && acol->count >= n)
        mesh.col.assign(n * 3, 1.0f);
      for (size_t i = 0; i < n; ++i) {
        float p[3] = {};
        cgltf_accessor_read_float(apos, i, p, 3);
        const float x = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
        const float y = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
        const float z = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
        float *g = &mesh.pos[i * 3];
        g[0] = x * kUnitsPerMetre;
        g[1] = -y * kUnitsPerMetre;
        g[2] = -z * kUnitsPerMetre;
        for (int k = 0; k < 3; ++k) {
          out.lo[k] = first ? g[k] : std::min(out.lo[k], g[k]);
          out.hi[k] = first ? g[k] : std::max(out.hi[k], g[k]);
        }
        first = false;
        if (anrm && i < anrm->count) {
          float q[3] = {};
          cgltf_accessor_read_float(anrm, i, q, 3);
          float a = m[0] * q[0] + m[4] * q[1] + m[8] * q[2];
          float b = m[1] * q[0] + m[5] * q[1] + m[9] * q[2];
          float c = m[2] * q[0] + m[6] * q[1] + m[10] * q[2];
          const float l = std::sqrt(a * a + b * b + c * c);
          if (l > 0) {
            mesh.nrm[i * 3] = a / l;
            mesh.nrm[i * 3 + 1] = -b / l;
            mesh.nrm[i * 3 + 2] = -c / l;
          }
        }
        if (auv && i < auv->count)
          cgltf_accessor_read_float(auv, i, &mesh.uv[i * 2], 2);
        if (!mesh.col.empty()) {
          float q[4] = {1, 1, 1, 1};
          cgltf_accessor_read_float(acol, i, q, 4);
          std::copy_n(q, 3, &mesh.col[i * 3]);
        }
        if (!jointBone.empty() && ajnt && awgt && i < ajnt->count && i < awgt->count) {
          cgltf_uint j[4] = {};
          float w[4] = {};
          cgltf_accessor_read_uint(ajnt, i, j, 4);
          cgltf_accessor_read_float(awgt, i, w, 4);
          std::array<uint8_t, 4> b{};
          std::array<float, 4> ws{};
          float sum = 0;
          for (int k = 0; k < 4; ++k) {
            b[k] = j[k] < jointBone.size() ? jointBone[j[k]] : 0;
            ws[k] = j[k] < jointBone.size() ? std::max(w[k], 0.0f) : 0.0f;
            sum += ws[k];
          }
          if (sum > 0)
            for (float &x : ws)
              x /= sum;
          mesh.bones.push_back(b);
          mesh.weights.push_back(ws);
        }
      }
      if (mesh.bones.size() != n) { // all or none
        mesh.bones.clear();
        mesh.weights.clear();
      }
      if (prim.indices) {
        mesh.idx.resize(prim.indices->count);
        for (size_t i = 0; i < prim.indices->count; ++i)
          mesh.idx[i] = static_cast<uint32_t>(cgltf_accessor_read_index(prim.indices, i));
      } else {
        mesh.idx.resize(n);
        for (size_t i = 0; i < n; ++i)
          mesh.idx[i] = static_cast<uint32_t>(i);
      }
      mesh.idx.resize(mesh.idx.size() / 3 * 3);
      if (std::any_of(mesh.idx.begin(), mesh.idx.end(), [&](uint32_t v) { return v >= n; })) {
        err = "an index is out of range";
        return false;
      }
      mesh.doubleSided = prim.material && prim.material->double_sided;
      if (prim.material) {
        // extras {"ps1_blend": 0..3}: a semi-transparent polygon's GPU mode;
        // else glTF BLEND is an alpha blend; anything else is opaque.
        const cgltf_extras &ex = prim.material->extras;
        const bool haveData = ex.data != nullptr;
        if (haveData || (ex.end_offset > ex.start_offset && data->json)) {
          const std::string js = haveData ? std::string(ex.data)
                                          : std::string(data->json + ex.start_offset,
                                                        ex.end_offset - ex.start_offset);
          const size_t k = js.find("\"ps1_blend\"");
          size_t q = k == std::string::npos ? k : js.find(':', k);
          if (q != std::string::npos) {
            ++q;
            while (q < js.size() && (js[q] == ' ' || js[q] == '\t' || js[q] == '\n' || js[q] == '\r'))
              ++q;
            // one digit 0..3, then a delimiter (not 12, 3.5 ...)
            if (q + 1 < js.size() && js[q] >= '0' && js[q] <= '3' &&
                (js[q + 1] == ',' || js[q + 1] == '}' || js[q + 1] == ' ' || js[q + 1] == '\t' ||
                 js[q + 1] == '\n' || js[q + 1] == '\r'))
              mesh.blend = js[q] - '0';
          }
        }
        if (mesh.blend < 0 && prim.material->alpha_mode == cgltf_alpha_mode_blend)
          mesh.blend = 4;
      }
      // A node transform that mirrors turns the winding over (glTF 2.0): keep
      // the faces' front the one the file means.
      const float det = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) +
                        m[8] * (m[1] * m[6] - m[5] * m[2]);
      if (det < 0)
        for (size_t i = 0; i + 2 < mesh.idx.size(); i += 3)
          std::swap(mesh.idx[i + 1], mesh.idx[i + 2]);
      if (prim.material && prim.material->has_pbr_metallic_roughness)
        std::copy_n(prim.material->pbr_metallic_roughness.base_color_factor, 4, mesh.color);
      mesh.image = imageOf(data, prim.material, dir, images, out, warn);
      out.triangles += mesh.idx.size() / 3;
      out.meshes.push_back(std::move(mesh));
    }
  }
  if (out.meshes.empty()) {
    err = "no triangle meshes";
    return false;
  }
  if (out.hasGroups) {
    size_t loose = 0;
    for (const Mesh &me : out.meshes)
      loose += me.group < 0;
    if (loose)
      warn += (warn.empty() ? "" : "; ") + std::to_string(loose) +
              " mesh(es) have no group<N> node (drawn with the first group of each frame)";
  }
  if (!warn.empty())
    err = warn; // usable, with a warning
  return true;
}

bool parseWepBlock(const uint8_t *b, size_t len, Wep &out, int64_t ramAddr) {
  out = {};
  if (len < 0x40)
    return false;
  // In RAM the game has turned the offsets into pointers (KSEG0).
  auto field = [&](int k) -> size_t {
    const uint32_t f = rd32(b + k);
    if (ramAddr >= 0 && (f & 0xFF000000u) == 0x80000000u) {
      const int64_t o = static_cast<int64_t>(f & 0x1FFFFF) - ramAddr;
      return o >= 0 ? static_cast<size_t>(o) : ~size_t(0);
    }
    return f;
  };
  const size_t to = field(0x30), go = field(0x34), vo = field(0x38), po = field(0x3C);
  if (to == ~size_t(0) || go == ~size_t(0) || vo == ~size_t(0) || po == ~size_t(0) ||
      go < 0x40 + 16 || (go - 0x40) % 16 || vo <= go || (vo - go) % 4 || po <= vo ||
      (po - vo) % 8 || to < po || po > len)
    return false;
  const int nb = static_cast<int>((go - 0x40) / 16), ng = static_cast<int>((vo - go) / 4);
  if (nb > 64 || ng > 64)
    return false;
  std::vector<std::pair<int32_t, int>> bones(nb); // length, parent
  for (int i = 0; i < nb; ++i) {
    bones[i].first = static_cast<int32_t>(rd32(b + 0x40 + 16 * i));
    bones[i].second = static_cast<int8_t>(b[0x44 + 16 * i]);
  }
  size_t start = 0;
  for (int g = 0; g < ng; ++g) {
    const int bone = rd16s(b + go + 4 * g);
    const size_t end = rd16(b + go + 4 * g + 2);
    if (bone < 0 || bone >= nb || end < start || vo + 8 * end > po)
      return false;
    for (size_t i = start; i < end; ++i) {
      const uint8_t *v = b + vo + 8 * i;
      out.verts.push_back({rd16s(v), rd16s(v + 2), rd16s(v + 4), static_cast<int16_t>(bone)});
    }
    start = end;
  }
  if (vo + 8 * start != po || start == 0)
    return false;
  out.origin.resize(nb);
  for (int k = 0; k < nb; ++k) {
    // A bone's origin: its parent's plus (-parent length, 0, 0).
    int32_t x = 0;
    int c = k;
    for (int guard = 0; guard < 64; ++guard) {
      const int p = bones[c].second;
      if (p < 0 || p >= nb)
        break;
      x -= bones[p].first;
      c = p;
    }
    out.origin[k] = {x, 0, 0};
  }
  return true;
}

bool parseWep(const uint8_t *d, size_t len, Wep &out) {
  out = {};
  if (len < 0x50 || std::memcmp(d, "H01\0", 4) != 0)
    return false;
  if (!parseWepBlock(d + 0x10, len - 0x10, out))
    return false;
  if (out.origin.size() != d[4]) // the header's bone count
    return false;
  return true;
}

namespace {
// The block (a WEP or SHP block, same shape) whose vertex list holds the
// record {v, 0}: `ok(blk)` checks and parses a candidate.

// The next 4-aligned offset a >= from with a + 16 <= size where the 8 bytes
// at ram + a are `rec` (the same set of positions, in order, as searching
// every byte offset and keeping the aligned ones); size if none. Vertex
// lists are word-aligned, so the callers skip the others anyway.
size_t findRecord(const uint8_t *ram, size_t size, size_t from, const uint8_t rec[8]) {
  if (size < 16)
    return size;
  const size_t last = size - 16; // the original's std::search(p, ram + size - 8) range
  uint32_t w0, w1;
  std::memcpy(&w0, rec, 4);
  std::memcpy(&w1, rec + 4, 4);
  size_t a = (from + 3) & ~size_t(3);
#if defined(__SSE2__)
  const __m128i v0 = _mm_set1_epi32(static_cast<int>(w0));
  for (; a + 32 <= size; a += 16) {
    // (words a, a+4, a+8, a+12 against w0; each hit checks its next word)
    const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i *>(ram + a));
    unsigned m = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(x, v0))));
    while (m) {
      const unsigned k = static_cast<unsigned>(__builtin_ctz(m));
      m &= m - 1;
      const size_t c = a + 4 * k;
      uint32_t n;
      std::memcpy(&n, ram + c + 4, 4);
      if (n == w1)
        return c;
    }
  }
#endif
  for (; a <= last; a += 4) {
    uint32_t x, n;
    std::memcpy(&x, ram + a, 4);
    if (x != w0)
      continue;
    std::memcpy(&n, ram + a + 4, 4);
    if (n == w1)
      return a;
  }
  return size;
}

template <class Ok>
bool findBlock(const uint8_t *ram, size_t ramSize, const int16_t v[3], size_t window, Ok ok) {
  if (!ram || ramSize < 0x100)
    return false;
  if (v[0] == 0 && v[1] == 0 && v[2] == 0)
    return false;
  size_t budget = size_t(1) << 22;
  uint8_t rec[8] = {static_cast<uint8_t>(v[0]), static_cast<uint8_t>(v[0] >> 8),
                    static_cast<uint8_t>(v[1]), static_cast<uint8_t>(v[1] >> 8),
                    static_cast<uint8_t>(v[2]), static_cast<uint8_t>(v[2] >> 8), 0, 0};
  for (size_t a = findRecord(ram, ramSize, 0, rec); a < ramSize; a = findRecord(ram, ramSize, a + 4, rec)) {
    for (size_t blk = a; blk + window > a && blk >= 4; blk -= 4) {
      if (blk + 0x40 > ramSize)
        continue;
      if (budget-- == 0)
        return false;
      const uint32_t vf = rd32(ram + blk + 0x38), pf = rd32(ram + blk + 0x3C);
      const size_t va = (vf & 0xFF000000u) == 0x80000000u ? (vf & 0x1FFFFF) : blk + vf;
      const size_t pa = (pf & 0xFF000000u) == 0x80000000u ? (pf & 0x1FFFFF) : blk + pf;
      if (va > a || pa <= a || (a - va) % 8)
        continue;
      if (ok(blk))
        return true;
    }
  }
  return false;
}
} // namespace

bool shpKey(const uint8_t *bones, size_t facesOff, size_t endOff, uint64_t &key) {
  if (facesOff % 2 || endOff < facesOff)
    return false;
  std::vector<uint16_t> w(facesOff / 2);
  for (size_t i = 0; i < w.size(); ++i)
    w[i] = rd16(bones + 2 * i);
  // The faces: textured {kind 0x24/0x2C, size 16/20, flags, 0, vertex*4
  // u16 x 3|4, UVs}; vertex-coloured triangles (24 bytes, 0x34 at 11,
  // 0x18 at 15) and quads (32 bytes, 0x3C at 11, 0x20 at 15), vertex
  // fields first.
  size_t p = facesOff;
  while (p < endOff) {
    const uint8_t *f = bones + p;
    if (p + 16 > endOff)
      return false;
    int n = 0, at = 0, size = 0;
    if (f[0] == 0x24 && f[1] == 16)
      n = 3, at = 4, size = 16;
    else if (f[0] == 0x2C && f[1] == 20)
      n = 4, at = 4, size = 20;
    else if (f[11] == 0x34 && f[15] == 0x18)
      n = 3, at = 0, size = 24;
    else if (f[11] == 0x3C && f[15] == 0x20)
      n = 4, at = 0, size = 32;
    else
      return false;
    if (p + size > endOff)
      return false;
    for (int k = 0; k < n; ++k)
      w.push_back(rd16(f + at + 2 * k));
    p += size;
  }
  key = texrep::hashWords(w.data(), w.size(), 0x534850);
  return true;
}

bool parseShpBlock(const uint8_t *b, size_t len, Shp &out, int64_t ramAddr) {
  const prof::Scope profScope(prof::ModelScan);
  out = {};
  if (!parseWepBlock(b, len, out.geo, ramAddr))
    return false;
  auto field = [&](int k) -> int64_t {
    const uint32_t f = rd32(b + k);
    if (ramAddr >= 0 && (f & 0xFF000000u) == 0x80000000u)
      return static_cast<int64_t>(f & 0x1FFFFF) - ramAddr;
    return f;
  };
  const int64_t ao = field(0x30), po = field(0x3C);
  if (po < 0x40 || ao < po || static_cast<size_t>(ao) > len || ao - po > 0x40000)
    return false;
  if (!shpKey(b + 0x40, static_cast<size_t>(po - 0x40), static_cast<size_t>(ao - 0x40), out.key))
    return false;
  const size_t nb = out.geo.origin.size();
  out.boneHasVerts.assign(nb, 0);
  for (const auto &v : out.geo.verts)
    out.boneHasVerts[v[3]] = 1;
  out.parent.resize(nb);
  for (size_t i = 0; i < nb; ++i) {
    const int p = static_cast<int8_t>(b[0x44 + 16 * i]);
    out.parent[i] = static_cast<int8_t>(p >= 0 && static_cast<size_t>(p) < nb ? p : -1);
  }
  return true;
}

uint64_t Room::cornerKey(uint64_t a, uint64_t b, uint64_t c) {
  if (a > b)
    std::swap(a, b);
  if (b > c)
    std::swap(b, c);
  if (a > b)
    std::swap(a, b);
  auto mix = [](uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
  };
  return mix(mix(mix(3, a), b), c);
}
uint64_t Room::edgeKey(uint64_t a, uint64_t b) {
  if (a > b)
    std::swap(a, b);
  auto mix = [](uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
  };
  return mix(mix(2, a), b);
}
void Room::groupsFor(const uint64_t *c, int n, std::vector<uint16_t> &out) const {
  out.clear();
  auto it = groupOf.find(n >= 3 ? cornerKey(c[0], c[1], c[2]) : edgeKey(c[0], c[1]));
  if (it != groupOf.end())
    out = it->second;
}

bool parseRoom(const uint8_t *g, size_t len, Room &out, bool withGroups) {
  const prof::Scope profScope(prof::ModelScan);
  out = {};
  if (len < 4 + 64 + 8)
    return false;
  const uint32_t ng = rd32(g);
  if (ng == 0 || ng > 4096 || 4 + 64 * static_cast<size_t>(ng) + 8 > len)
    return false;
  size_t p = 4 + 64 * static_cast<size_t>(ng);
  out.groups = ng;
  if (withGroups)
    out.glow.assign(ng, 0);
  auto addGroup = [&](uint64_t key, uint32_t gi) {
    auto &v = out.groupOf[key];
    if (v.empty() || v.back() != gi)
      v.push_back(static_cast<uint16_t>(gi));
  };
  for (uint32_t gi = 0; gi < ng; ++gi) {
    if (p + 8 > len)
      return false;
    const uint32_t nt = rd32(g + p), nq = rd32(g + p + 4);
    if (nt > 65536 || nq > 65536)
      return false;
    p += 8;
    uint32_t opaque = 0;
    for (uint32_t k = 0; k < nt + nq; ++k) {
      const bool quad = k >= nt;
      const size_t n = quad ? 40 : 32;
      if (p + n > len || (g[p + 15] & 0xF4) != 0x34)
        return false;
      int16_t v1[3] = {rd16s(g + p), rd16s(g + p + 2), rd16s(g + p + 4)};
      uint64_t cs[4] = {packVec(v1)};
      int nc = 1;
      out.verts.insert(cs[0]);
      for (const int o : {6, 9, 32}) {
        if (o == 32 && !quad)
          break;
        int16_t v[3];
        for (int a = 0; a < 3; ++a)
          v[a] = static_cast<int16_t>(v1[a] + 8 * static_cast<int8_t>(g[p + o + a]));
        cs[nc++] = packVec(v);
        out.verts.insert(cs[nc - 1]);
      }
      if (withGroups)
        for (int a = 0; a < nc; ++a)
          for (int b = a + 1; b < nc; ++b) {
            addGroup(Room::edgeKey(cs[a], cs[b]), gi);
            for (int c = b + 1; c < nc; ++c)
              addGroup(Room::cornerKey(cs[a], cs[b], cs[c]), gi);
          }
      p += n;
      ++out.polys;
      opaque += !(g[p - n + 15] & 2);
    }
    if (withGroups)
      out.glow[gi] = nt + nq && !opaque;
  }
  if (!out.polys)
    return false; // (a section with no polygons: nothing to replace)
  out.size = p;
  // The key: the group count, then per group its polygon counts and each
  // polygon's corners (vertex 1 and the offsets, bytes 0..11, a quad's
  // fourth offset, bytes 32..34): the game rewrites the rest in RAM
  // (tools/mpd_model.py stable_words).
  std::vector<uint8_t> kb(g, g + 4);
  size_t q = 4 + 64 * static_cast<size_t>(ng);
  for (uint32_t gi = 0; gi < ng; ++gi) {
    const uint32_t nt = rd32(g + q), nq = rd32(g + q + 4);
    kb.insert(kb.end(), g + q, g + q + 8);
    q += 8;
    for (uint32_t k = 0; k < nt + nq; ++k) {
      const bool quad = k >= nt;
      kb.insert(kb.end(), g + q, g + q + 12);
      if (quad)
        kb.insert(kb.end(), g + q + 32, g + q + 35);
      q += quad ? 40 : 32;
    }
  }
  if (kb.size() & 1)
    kb.push_back(0);
  std::vector<uint16_t> w(kb.size() / 2);
  for (size_t i = 0; i < w.size(); ++i)
    w[i] = rd16(kb.data() + 2 * i);
  out.key = texrep::hashWords(w.data(), w.size(), 0x4D5032);
  return out.polys > 0; // (a section with no polygons: nothing to replace)
}

namespace {
// The animated fields of the polygon at `p`: UV bytes, CLUT word, texture page word.
uint64_t polyFingerprint(const uint8_t *p, bool quad) {
  uint64_t h = 0xCBF29CE484222325ull;
  auto mix = [&](uint8_t b) { h = (h ^ b) * 0x100000001B3ull; };
  for (const int o : {19, 23, 24, 25, 26, 27, 28, 29, 30, 31})
    mix(p[o]);
  if (quad) {
    mix(p[35]);
    mix(p[39]);
  }
  return h;
}
void polyCorners(const uint8_t *p, bool quad, uint64_t cs[4], int &n) {
  const int16_t v1[3] = {rd16s(p), rd16s(p + 2), rd16s(p + 4)};
  cs[0] = packVec(v1);
  n = 1;
  for (const int o : {6, 9, 32}) {
    if (o == 32 && !quad)
      break;
    int16_t v[3];
    for (int a = 0; a < 3; ++a)
      v[a] = static_cast<int16_t>(v1[a] + 8 * static_cast<int8_t>(p[o + a]));
    cs[n++] = packVec(v);
  }
}
} // namespace

bool RoomAnim::init(const uint8_t *g, size_t len, const Room &room) {
  *this = RoomAnim();
  key = room.key;
  addr = room.addr;
  if (len < 4)
    return false;
  const uint32_t ng = rd32(g);
  size_t p = 4 + 64 * static_cast<size_t>(ng);
  for (uint32_t gi = 0; gi < ng; ++gi) {
    if (p + 8 > len)
      return false;
    const uint32_t nt = rd32(g + p), nq = rd32(g + p + 4);
    p += 8;
    for (uint32_t k = 0; k < nt + nq; ++k) {
      const bool q = k >= nt;
      const size_t n = q ? 40 : 32;
      if (p + n > len)
        return false;
      off.push_back(static_cast<uint32_t>(p));
      quad.push_back(q);
      last.push_back(polyFingerprint(g + p, q));
      p += n;
    }
  }
  changes.assign(off.size(), 0);
  return true;
}

bool RoomAnim::sample(const uint8_t *g, bool count) {
  bool marked = false;
  for (size_t i = 0; i < off.size(); ++i) {
    const uint64_t f = polyFingerprint(g + off[i], quad[i]);
    if (f == last[i])
      continue;
    last[i] = f;
    if (!count || changes[i] >= kChanges)
      continue;
    if (++changes[i] < kChanges)
      continue;
    uint64_t cs[4];
    int n;
    polyCorners(g + off[i], quad[i], cs, n);
    for (int a = 0; a < n; ++a)
      for (int b = a + 1; b < n; ++b) {
        edges.insert(Room::edgeKey(cs[a], cs[b]));
        for (int c = b + 1; c < n; ++c)
          corners.insert(Room::cornerKey(cs[a], cs[b], cs[c]));
      }
    ++animated;
    marked = true;
  }
  if (marked)
    ++version;
  return marked;
}

TriMask roomAnimMask(const Model &m, const RoomAnim &a) {
  TriMask out(m.meshes.size());
  if (a.corners.empty())
    return out;
  for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
    const Mesh &me = m.meshes[mi];
    out[mi].assign(me.idx.size() / 3, 0);
    auto pk = [&](uint32_t i) {
      const int16_t v[3] = {static_cast<int16_t>(std::lround(me.pos[i * 3])),
                            static_cast<int16_t>(std::lround(me.pos[i * 3 + 1])),
                            static_cast<int16_t>(std::lround(me.pos[i * 3 + 2]))};
      return packVec(v);
    };
    for (size_t t = 0; t + 2 < me.idx.size(); t += 3)
      out[mi][t / 3] =
          a.corners.count(Room::cornerKey(pk(me.idx[t]), pk(me.idx[t + 1]), pk(me.idx[t + 2]))) ? 1 : 0;
  }
  return out;
}

ScanResult findRoomSlice(const uint8_t *ram, size_t ramSize, const std::unordered_set<uint64_t> &wanted,
                         Room &out, RoomScan &scan, size_t slice) {
  const prof::Scope profScope(prof::ModelScan);
  size_t p = scan.cursor & ~size_t(3);
  const size_t stop = slice >= ramSize - std::min(ramSize, p) ? ramSize : p + slice;
  for (; p + 4 + 64 + 8 <= ramSize && p < stop; p += 4) {
    const uint32_t ng = rd32(ram + p);
    if (ng == 0 || ng > 4096)
      continue;
    const size_t q = p + 4 + 64 * static_cast<size_t>(ng);
    if (q + 8 + 32 > ramSize)
      continue;
    const uint32_t nt = rd32(ram + q), nq = rd32(ram + q + 4);
    if (nt > 65536 || nq > 65536 || (nt + nq && (ram[q + 8 + 15] & 0xF4) != 0x34))
      continue;
    if (nt + nq == 0 && ng == 1)
      continue; // (zeroed RAM)
    Room r;
    if (!parseRoom(ram + p, ramSize - p, r) || !wanted.count(r.key))
      continue;
    if (!parseRoom(ram + p, ramSize - p, r, true)) // (the group map only for the match)
      continue;
    r.addr = static_cast<uint32_t>(p);
    out = std::move(r);
    scan.cursor = 0;
    return ScanResult::Found;
  }
  if (p + 4 + 64 + 8 <= ramSize) {
    scan.cursor = p;
    return ScanResult::More;
  }
  scan.cursor = 0;
  return ScanResult::NotFound;
}

bool findRoom(const uint8_t *ram, size_t ramSize, const std::unordered_set<uint64_t> &wanted,
              Room &out) {
  RoomScan scan;
  return findRoomSlice(ram, ramSize, wanted, out, scan, ramSize) == ScanResult::Found;
}

bool parseShp(const uint8_t *d, size_t len, Shp &out) {
  if (len < 0x138 || std::memcmp(d, "H01\0", 4) != 0)
    return false;
  if (!parseShpBlock(d + 0xF8, len - 0xF8, out))
    return false;
  return out.geo.origin.size() == d[4];
}

bool findShp(const uint8_t *ram, size_t ramSize, const int16_t v[3], Shp &out) {
  const prof::Scope profScope(prof::ModelScan);
  return findBlock(ram, ramSize, v, 0x10000, [&](size_t blk) {
    if (!parseShpBlock(ram + blk, ramSize - blk, out, static_cast<int64_t>(blk)))
      return false;
    out.geo.addr = static_cast<uint32_t>(blk);
    return true;
  });
}

bool findWep(const uint8_t *ram, size_t ramSize, const int16_t v[3], Wep &out) {
  const prof::Scope profScope(prof::ModelScan);
  if (!ram || ramSize < 0x100)
    return false;
  // A record of zeros (a vertex at the origin) matches all over free RAM:
  // the caller tries another vertex.
  if (v[0] == 0 && v[1] == 0 && v[2] == 0)
    return false;
  // Bounded work per search (one VBlank's worth at most); a miss is retried.
  size_t budget = size_t(1) << 22;
  // The vertex record {x, y, z, 0}; then the block holding it: its offsets
  // put it in the vertex list, at a whole record.
  uint8_t rec[8] = {static_cast<uint8_t>(v[0]), static_cast<uint8_t>(v[0] >> 8),
                    static_cast<uint8_t>(v[1]), static_cast<uint8_t>(v[1] >> 8),
                    static_cast<uint8_t>(v[2]), static_cast<uint8_t>(v[2] >> 8), 0, 0};
  // (Vertex lists are word-aligned.)
  for (size_t a = findRecord(ram, ramSize, 0, rec); a < ramSize; a = findRecord(ram, ramSize, a + 4, rec)) {
    for (size_t blk = a; blk + 0x8000 > a && blk >= 4; blk -= 4) {
      if (blk + 0x40 > ramSize)
        continue;
      if (budget-- == 0)
        return false;
      // (The list's pointer: KSEG0 in RAM; an offset in a file.)
      const uint32_t vf = rd32(ram + blk + 0x38), pf = rd32(ram + blk + 0x3C);
      const size_t va = (vf & 0xFF000000u) == 0x80000000u ? (vf & 0x1FFFFF) : blk + vf;
      const size_t pa = (pf & 0xFF000000u) == 0x80000000u ? (pf & 0x1FFFFF) : blk + pf;
      if (va > a || pa <= a || (a - va) % 8)
        continue;
      if (parseWepBlock(ram + blk, ramSize - blk, out, static_cast<int64_t>(blk))) {
        out.addr = static_cast<uint32_t>(blk);
        return true;
      }
    }
  }
  return false;
}

namespace gtecap {

bool g_on = false;

namespace {
constexpr size_t kSnaps = 2048; // ring
constexpr size_t kSlots = 1 << 17; // (a room projects thousands of corners a picture; 1 << 14 lost a tenth of them)
struct Entry {
  uint32_t word = 0;   // the SXY word (by-word table) or 0 (by-vector table)
  uint32_t vblank = 0; // 0: empty
  uint32_t snap = 0;   // ring index
  uint64_t id = 0;     // the snapshot's id then
  int16_t v[3] = {};
};
Snap g_snaps[kSnaps];
size_t g_snapHead = 0;
uint64_t g_nextId = 1;
Entry g_tab[kSlots];  // by SXY word
Entry g_vtab[kSlots]; // by input vector
uint32_t g_vblank = 1;

// (A murmur finaliser: screen words and vectors are lattices, which a
// single multiply spreads badly.)
size_t mix32(uint32_t h) {
  h ^= h >> 16;
  h *= 0x85EBCA6Bu;
  h ^= h >> 13;
  h *= 0xC2B2AE35u;
  h ^= h >> 16;
  return h & (kSlots - 1);
}
size_t slotOf(uint32_t w) { return mix32(w); }
size_t slotOfV(const int16_t *v) {
  const uint32_t h = static_cast<uint16_t>(v[0]) * 73856093u ^ static_cast<uint16_t>(v[1]) * 19349663u ^
                     static_cast<uint16_t>(v[2]) * 83492791u;
  return mix32(h);
}
bool fresh(const Entry &e, uint32_t maxAge) {
  return e.vblank != 0 && g_vblank - e.vblank <= maxAge && g_snaps[e.snap].id == e.id;
}
} // namespace

void record(uint32_t sxyWord, const uint32_t *c, int16_t vx, int16_t vy, int16_t vz, int32_t sqNum,
            int32_t sqDen) {
  Snap s;
  s.r[0] = static_cast<int16_t>(c[0]);
  s.r[1] = static_cast<int16_t>(c[0] >> 16);
  s.r[2] = static_cast<int16_t>(c[1]);
  s.r[3] = static_cast<int16_t>(c[1] >> 16);
  s.r[4] = static_cast<int16_t>(c[2]);
  s.r[5] = static_cast<int16_t>(c[2] >> 16);
  s.r[6] = static_cast<int16_t>(c[3]);
  s.r[7] = static_cast<int16_t>(c[3] >> 16);
  s.r[8] = static_cast<int16_t>(c[4]);
  s.tr[0] = static_cast<int32_t>(c[5]);
  s.tr[1] = static_cast<int32_t>(c[6]);
  s.tr[2] = static_cast<int32_t>(c[7]);
  s.ofx = static_cast<int32_t>(c[24]);
  s.ofy = static_cast<int32_t>(c[25]);
  s.h = static_cast<uint16_t>(c[26]);
  s.sqNum = sqNum;
  s.sqDen = sqDen;
  Snap &last = g_snaps[g_snapHead];
  if (last.id == 0 || std::memcmp(last.r, s.r, sizeof s.r) != 0 ||
      std::memcmp(last.tr, s.tr, sizeof s.tr) != 0 || last.ofx != s.ofx || last.ofy != s.ofy ||
      last.h != s.h || last.sqNum != s.sqNum || last.sqDen != s.sqDen) {
    g_snapHead = (g_snapHead + 1) % kSnaps;
    s.id = g_nextId++;
    s.vblank = g_vblank;
    g_snaps[g_snapHead] = s;
  }
  if (Snap &cur = g_snaps[g_snapHead]; cur.nvec < 4) {
    cur.vec[cur.nvec][0] = vx;
    cur.vec[cur.nvec][1] = vy;
    cur.vec[cur.nvec][2] = vz;
    ++cur.nvec;
  }
  Entry e;
  e.word = sxyWord;
  e.vblank = g_vblank;
  e.snap = static_cast<uint32_t>(g_snapHead);
  e.id = g_snaps[g_snapHead].id;
  e.v[0] = vx;
  e.v[1] = vy;
  e.v[2] = vz;
  g_tab[slotOf(sxyWord)] = e;
  g_vtab[slotOfV(e.v)] = e;
}

bool lookup(uint32_t word, Hit &out, uint32_t maxAge) {
  const Entry &e = g_tab[slotOf(word)];
  if (e.word != word || !fresh(e, maxAge))
    return false;
  out.snap = g_snaps[e.snap];
  std::copy_n(e.v, 3, out.v);
  return true;
}

bool lookupVector(const int16_t v[3], Hit &out, uint32_t maxAge) {
  const Entry &e = g_vtab[slotOfV(v)];
  if (e.v[0] != v[0] || e.v[1] != v[1] || e.v[2] != v[2] || !fresh(e, maxAge))
    return false;
  out.snap = g_snaps[e.snap];
  std::copy_n(e.v, 3, out.v);
  return true;
}

bool snapById(uint64_t id, Snap &out) {
  const Snap &head = g_snaps[g_snapHead];
  if (id == 0 || id > head.id || head.id - id >= kSnaps)
    return false;
  const Snap &s = g_snaps[(g_snapHead + kSnaps - static_cast<size_t>(head.id - id)) % kSnaps];
  if (s.id != id || g_vblank - s.vblank > 3)
    return false;
  out = s;
  return true;
}

void tick() { ++g_vblank; }

void clear() {
  for (Entry &e : g_tab)
    e = {};
  for (Entry &e : g_vtab)
    e = {};
  for (Snap &s : g_snaps)
    s = {};
  g_snapHead = 0;
}

} // namespace gtecap

namespace clip {
int nearPlane(const Vert in[3], double nearZ, Vert out[4]) {
  int n = 0;
  for (int i = 0; i < 3; ++i) {
    const Vert &p = in[i], &q = in[(i + 1) % 3];
    const bool pin = p.c[2] >= nearZ, qin = q.c[2] >= nearZ;
    if (pin)
      out[n++] = p;
    if (pin != qin) {
      const double t = (nearZ - p.c[2]) / (q.c[2] - p.c[2]);
      Vert &o = out[n++];
      for (int k = 0; k < 3; ++k)
        o.c[k] = p.c[k] + (q.c[k] - p.c[k]) * t;
      o.c[2] = nearZ;
      for (int k = 0; k < kAttrs; ++k)
        o.a[k] = p.a[k] + (q.a[k] - p.a[k]) * t;
    }
  }
  return n >= 3 ? n : 0;
}
} // namespace clip

namespace depth {
bool project(const gtecap::Snap &s, const int16_t v[3], double &sx, double &sy, double &z) {
  double c[3];
  for (int r = 0; r < 3; ++r)
    c[r] = (s.r[r * 3] * double(v[0]) + s.r[r * 3 + 1] * double(v[1]) + s.r[r * 3 + 2] * double(v[2])) /
               4096.0 +
           s.tr[r];
  if (c[2] < 1.0 || s.h == 0)
    return false;
  const double sq = s.sqDen ? static_cast<double>(s.sqNum) / s.sqDen : 1.0;
  const double ofx = s.ofx / 65536.0, ofy = s.ofy / 65536.0;
  sx = ofx + (s.h * c[0] / c[2]) * sq;
  sy = ofy + s.h * c[1] / c[2];
  z = c[2];
  return true;
}

bool matches(const gtecap::Snap &s, const int16_t v[3], int px, int py, double tol, double &z) {
  double sx, sy;
  if (!project(s, v, sx, sy, z))
    return false;
  return std::abs(sx - px) <= tol && std::abs(sy - py) <= tol;
}

Plane planeOf(const double x[3], const double y[3], const double iz[3]) {
  Plane p;
  const double det = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
  if (std::abs(det) < 1e-12)
    return p;
  p.a = ((iz[1] - iz[0]) * (y[2] - y[0]) - (iz[2] - iz[0]) * (y[1] - y[0])) / det;
  p.b = ((iz[2] - iz[0]) * (x[1] - x[0]) - (iz[1] - iz[0]) * (x[2] - x[0])) / det;
  p.c = iz[0] - p.a * x[0] - p.b * y[0];
  p.ok = true;
  return p;
}
} // namespace depth

} // namespace ps1::gpu::modelrep
