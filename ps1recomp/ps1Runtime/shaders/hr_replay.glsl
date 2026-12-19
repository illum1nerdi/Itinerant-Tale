// GPU replay of the high-res pass (include/runtime/gpu/hr_gpu.h): the
// functions the OpenGL replayer (embedded as a string) and the Vulkan one
// (#include) share. Each back end adds its own version line, interface
// declarations and main().
//
// The rules are the CPU shadow pass's (GPU::rasterShadow in gpu.cpp), so the
// picture matches it: integer texture fetch through the CLUT and the E2
// texture window, the 4x4 dither, modulation by /128, cut to 15 bits. The
// target is RGBA8 holding each 5-bit channel as c << 3 (the CPU's 8-bit
// scale), so opaque samples are exact and one semi-transparent layer is too;
// stacked layers may differ by one step, as the GPU keeps the in-between
// value instead of cutting it to 15 bits.

const int kHrDither[16] = int[16](-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2);

uint hrWord(highp usampler2D vram, int x, int y) {
  return texelFetch(vram, ivec2(x & 1023, y & 511), 0).r;
}

// sampleTexel: (u, v) in the texture page `tpage`, through `clut`, after the
// texture window (win: mask x | mask y << 8 | offset x << 16 | offset y << 24).
uint hrFetch(highp usampler2D vram, int u, int v, uint tpage, uint clut, uint win) {
  int wmx = int(win & 0xFFu), wmy = int((win >> 8) & 0xFFu);
  int wox = int((win >> 16) & 0xFFu), woy = int(win >> 24);
  u = (u & ~wmx) | wox;
  v = (v & ~wmy) | woy;
  int tpX = int(tpage & 0xFu) * 64, tpY = int((tpage >> 4) & 1u) * 256;
  uint depth = (tpage >> 7) & 3u;
  int clutX = int(clut & 0x3Fu) * 16, clutY = int((clut >> 6) & 0x1FFu);
  if (depth == 0u) {
    uint w = hrWord(vram, tpX + (u >> 2), tpY + v);
    uint i = (w >> uint((u & 3) * 4)) & 0xFu;
    return hrWord(vram, clutX + int(i), clutY);
  }
  if (depth == 1u) {
    uint w = hrWord(vram, tpX + (u >> 1), tpY + v);
    uint i = (w >> uint((u & 1) * 8)) & 0xFFu;
    return hrWord(vram, clutX + int(i), clutY);
  }
  return hrWord(vram, tpX + u, tpY + v);
}

// shade(): the dither (if on), the clamp, the cut to 15 bits.
uint hrPack(ivec3 c, ivec2 d, bool dither, uint stp) {
  if (dither)
    c += ivec3(kHrDither[(d.y & 3) * 4 + (d.x & 3)]);
  c = clamp(c, ivec3(0), ivec3(255));
  return uint(c.r >> 3) | (uint(c.g >> 3) << 5) | (uint(c.b >> 3) << 10) | stp;
}

ivec3 hrChannels8(uint w) {
  return ivec3(int(w & 31u), int((w >> 5) & 31u), int((w >> 10) & 31u)) << 3;
}

// Texture filtering (the CPU's filtSample): four taps through the CLUT at
// texel centres, averaged over the opaque ones; the nearest texel decides
// coverage and bit 15. (ui, fu), (vi, fv): texel and 16-bit fraction.
bool hrFilter(highp usampler2D vram, int ui, int fu, int vi, int fv, uint tpage, uint clut,
              uint win, ivec4 box, out ivec3 c, out uint stp) {
  int wmx = int(win & 0xFFu), wmy = int((win >> 8) & 0xFFu);
  int fuLo = box.x, fuMax = box.y, fvLo = box.z, fvMax = box.w;
  int fuHi = max(fuLo, fuMax - 1), fvHi = max(fvLo, fvMax - 1);
  int X = ui * 65536 + fu - 32768, Y = vi * 65536 + fv - 32768;
  int ix = X >> 16, iy = Y >> 16;
  int tx = X & 0xFFFF, ty = Y & 0xFFFF;
  int nx = ix + (tx >= 32768 ? 1 : 0), ny = iy + (ty >= 32768 ? 1 : 0);
  uint nearest = hrFetch(vram, wmx != 0 ? (nx & 0xFF) : clamp(nx, fuLo, fuMax),
                         wmy != 0 ? (ny & 0xFF) : clamp(ny, fvLo, fvMax), tpage, clut, win);
  if (nearest == 0u)
    return false;
  vec3 sum = vec3(0.0);
  float sw = 0.0;
  for (int k = 0; k < 4; ++k) {
    int x = ix + (k & 1), y = iy + (k >> 1);
    x = wmx != 0 ? (x & 0xFF) : clamp(x, fuLo, fuHi);
    y = wmy != 0 ? (y & 0xFF) : clamp(y, fvLo, fvHi);
    uint t = hrFetch(vram, x, y, tpage, clut, win);
    if (t == 0u)
      continue;
    float wx = (k & 1) != 0 ? float(tx) : float(65536 - tx);
    float wy = (k >> 1) != 0 ? float(ty) : float(65536 - ty);
    float wt = wx * wy;
    sum += wt * vec3(hrChannels8(t));
    sw += wt;
  }
  c = sw == 0.0 ? hrChannels8(nearest) : ivec3(floor(sum / sw + 1e-4));
  stp = nearest & 0x8000u;
  return true;
}

// The corners' outward moves (in samples) that put every edge one sample
// further out; false when a corner is so sharp that its move would be
// longer than `cap` (a sliver).
bool hrMiters(vec2 P[3], out vec2 off[3]) {
  bool ok = true;
  for (int k = 0; k < 3; ++k) {
    vec2 v = P[k], prev = P[(k + 2) % 3], next = P[(k + 1) % 3];
    vec2 e1 = v - prev, e2 = next - v;
    off[k] = vec2(0.0);
    if (dot(e1, e1) == 0.0 || dot(e2, e2) == 0.0) {
      ok = false;
      continue;
    }
    vec2 n1 = normalize(vec2(e1.y, -e1.x)), n2 = normalize(vec2(e2.y, -e2.x));
    if (dot(n1, next - v) > 0.0) // outward: away from the third corner
      n1 = -n1;
    if (dot(n2, prev - v) > 0.0)
      n2 = -n2;
    float c = 1.0 + dot(n1, n2);
    if (c < 1.0 / 32.0) { // (the move is (n1 + n2) / c: 1 / cos(half the angle))
      ok = false;
      continue;
    }
    off[k] = (n1 + n2) / c;
  }
  return ok;
}

// Vertex `k` (0..5) of the shape drawn for a replayed triangle (corners in
// 1/16 sample), in samples. The GPU must rasterize a superset of the CPU
// raster's samples: hrShade then keeps exactly the CPU's by its edge rule
// (the two rules disagree on samples lying exactly on an edge). So the
// triangle is drawn with every edge one sample further out (vertices 0-2;
// 3-5 are degenerate), or, when a corner is too sharp for that, as its
// bounding box one sample larger (two triangles).
// A rectangle record (mode bit 10) is drawn exactly: its edges lie between
// samples, so both rasterizers agree on it.
vec2 hrCorner(ivec4 p01, ivec2 p2, uint mode, int k) {
  if ((mode & 1024u) != 0u) {
    int q = k < 3 ? k : k - 2;
    return vec2((q & 1) != 0 ? p01.z : p01.x, (q & 2) != 0 ? p01.w : p01.y) / 16.0 - 0.5;
  }
  vec2 P[3];
  P[0] = vec2(p01.xy) / 16.0;
  P[1] = vec2(p01.zw) / 16.0;
  P[2] = vec2(p2) / 16.0;
  vec2 off[3];
  if (hrMiters(P, off))
    return k < 3 ? P[k] + off[k] : P[0];
  vec2 lo = min(P[0], min(P[1], P[2])) - 1.0, hi = max(P[0], max(P[1], P[2])) + 1.0;
  // Two triangles: (lo, (hi.x, lo.y), (lo.x, hi.y)) and ((hi.x, lo.y), hi, (lo.x, hi.y)).
  int c = k < 3 ? k : k - 2;
  return vec2((c & 1) != 0 ? hi.x : lo.x, (c & 2) != 0 ? hi.y : lo.y);
}

// The CPU raster's edge function of edge p0 -> p1 at q. Integer arithmetic
// wraps (the low 32 bits), which is all hrDivFloor needs.
int hrEdge(ivec2 p0, ivec2 p1, ivec2 q) {
  return (q.x - p0.x) * (p1.y - p0.y) - (q.y - p0.y) * (p1.x - p0.x);
}
float hrEdgeF(vec2 p0, vec2 p1, vec2 q) {
  return (q.x - p0.x) * (p1.y - p0.y) - (q.y - p0.y) * (p1.x - p0.x);
}

// floor(num / area) exactly (num >= 0 inside the triangle, area > 0), from
// num's low 32 bits and a float estimate: the estimate is off by at most one,
// and the remainder, exact in 32 bits, tells which way.
int hrDivFloor(uint numLo, float numF, uint area, float areaF) {
  int q = int(floor(numF / areaF));
  for (int k = 0; k < 2; ++k) {
    int r = int(numLo - uint(q) * area);
    if (r < 0)
      q -= 1;
    else if (uint(r) >= area)
      q += 1;
    else
      break;
  }
  return q;
}

// The value of a vertex attribute (a0, a1, a2, times `scale`) at the sample
// with edge functions w (exact low bits) and wf (float): the CPU raster's
// truncated (w0 a0 + w1 a1 + w2 a2) / area.
int hrAttr(ivec3 w, vec3 wf, ivec3 a, int scale, uint area, float areaF) {
  ivec3 as = a * scale;
  uint lo = uint(w.x) * uint(as.x) + uint(w.y) * uint(as.y) + uint(w.z) * uint(as.z);
  float f = wf.x * float(as.x) + wf.y * float(as.y) + wf.z * float(as.z);
  return hrDivFloor(lo, f, area, areaF);
}

// One replayed sample. frag: gl_FragCoord.xy (sample + 0.5). p01, p2: the
// triangle's corners in 1/16 sample; uv: the corners' texture coordinates
// (hr_gpu.h Vert uv01, uv2); col: their colours; attr: tex, mode, win, box;
// iz: perspective 1/z. pass: hr_gpu.h Pass. False: no sample (outside by
// the CPU's edge rule, a transparent texel, or the other pass's).
// o: rgb in the target's scale; a: the destination factor (blend passes).
// The target's alpha holds bit 15 of the wide buffers' pixels (the passes
// without blending write it; Blend's is its destination factor, right for a
// textured draw without the mask bit, else Pass::Alpha follows).
bool hrTriShade(highp usampler2D vram, vec2 frag, ivec4 p01, ivec2 p2, uvec2 uv, uvec3 col,
                uvec4 attr, vec3 iz, int n, out uint outw) {
  uint tex = attr.x, mode = attr.y, win = attr.z, box = attr.w;
  bool textured = (mode & 1u) != 0u, gouraud = (mode & 2u) != 0u, raw = (mode & 4u) != 0u;
  bool dither = (mode & 16u) != 0u, hrd = (mode & 32u) != 0u;
  bool persp = (mode & 64u) != 0u, filt = (mode & 128u) != 0u, isPrecise = (mode & 512u) != 0u;
  ivec2 s = ivec2(frag);
  ivec2 d = (hrd ? s : s / n) + ivec2(int((mode >> 14) & 3u), int((mode >> 16) & 3u));
  // The edge functions at the sample, in the CPU raster's units (1/S sample).
  int S = isPrecise ? 16 : 1;
  ivec2 a = p01.xy, b = p01.zw, cc = p2;
  if (!isPrecise) {
    a /= 16;
    b /= 16;
    cc /= 16;
  }
  ivec2 q = s * S;
  ivec3 w = ivec3(hrEdge(b, cc, q), hrEdge(cc, a, q), hrEdge(a, b, q));
  vec2 af = vec2(a), bf = vec2(b), cf = vec2(cc), qf = vec2(q);
  vec3 wf = vec3(hrEdgeF(bf, cf, qf), hrEdgeF(cf, af, qf), hrEdgeF(af, bf, qf));
  // Coverage by the CPU's rule (w >= bias: > 0, or 0 on a top or left
  // edge), where it differs from the GPU's on samples exactly on an edge.
  ivec2 e0 = cc - b, e1 = a - cc, e2 = b - a;
  ivec3 bias = ivec3((e0.y > 0 || (e0.y == 0 && e0.x < 0)) ? 0 : 1,
                     (e1.y > 0 || (e1.y == 0 && e1.x < 0)) ? 0 : 1,
                     (e2.y > 0 || (e2.y == 0 && e2.x < 0)) ? 0 : 1);
  for (int k = 0; k < 3; ++k)
    if (abs(wf[k]) < 1.0e9 ? w[k] < bias[k] : wf[k] < 0.0)
      return false;
  uint area = uint(hrEdge(a, b, cc));
  float areaF = hrEdgeF(af, bf, cf);
  ivec3 c0 = ivec3(int(col.x & 255u), int((col.x >> 8) & 255u), int(col.x >> 16));
  ivec3 c;
  outw = 0u;
  if (gouraud) {
    ivec3 c1 = ivec3(int(col.y & 255u), int((col.y >> 8) & 255u), int(col.y >> 16));
    ivec3 c2 = ivec3(int(col.z & 255u), int((col.z >> 8) & 255u), int(col.z >> 16));
    c = ivec3(hrAttr(w, wf, ivec3(c0.r, c1.r, c2.r), 1, area, areaF),
              hrAttr(w, wf, ivec3(c0.g, c1.g, c2.g), 1, area, areaF),
              hrAttr(w, wf, ivec3(c0.b, c1.b, c2.b), 1, area, areaF));
  } else {
    c = c0;
  }
  if (textured) {
    uint tpage = tex & 0xFFFFu, clut = tex >> 16;
    ivec4 bx = ivec4(int(box & 0xFFu), int((box >> 8) & 0xFFu), int((box >> 16) & 0xFFu),
                     int(box >> 24));
    ivec3 us = ivec3(int(uv.x & 255u), int((uv.x >> 16) & 255u), int(uv.y & 255u));
    ivec3 vs = ivec3(int((uv.x >> 8) & 255u), int(uv.x >> 24), int((uv.y >> 8) & 255u));
    int ui, vi, fu = 0, fv = 0;
    if (persp) {
      // (A hair over, so a texel edge at a vertex doesn't round down; kept
      // inside the polygon's UV box.)
      vec3 bw = wf * iz;
      float W = bw.x + bw.y + bw.z;
      float U = clamp(dot(bw, vec3(us)) / W + 1.0 / 1024.0, float(bx.x), float(bx.y) + 0.99998);
      float V = clamp(dot(bw, vec3(vs)) / W + 1.0 / 1024.0, float(bx.z), float(bx.w) + 0.99998);
      ui = int(floor(U));
      vi = int(floor(V));
      fu = int((U - floor(U)) * 65536.0);
      fv = int((V - floor(V)) * 65536.0);
    } else if (filt) {
      int U = clamp(hrAttr(w, wf, us, 256, area, areaF), bx.x * 256, bx.y * 256);
      int V = clamp(hrAttr(w, wf, vs, 256, area, areaF), bx.z * 256, bx.w * 256);
      ui = U >> 8;
      vi = V >> 8;
      fu = (U & 255) << 8;
      fv = (V & 255) << 8;
    } else {
      ui = clamp(hrAttr(w, wf, us, 1, area, areaF), bx.x, bx.y);
      vi = clamp(hrAttr(w, wf, vs, 1, area, areaF), bx.z, bx.w);
    }
    if (filt) {
      ivec3 t;
      uint stp;
      if (!hrFilter(vram, ui, fu, vi, fv, tpage, clut, win, bx, t, stp))
        return false;
      outw = raw ? (uint(t.r >> 3) | (uint(t.g >> 3) << 5) | (uint(t.b >> 3) << 10) | stp)
                 : hrPack(t * c / 128, d, dither, stp);
    } else {
      uint tw = hrFetch(vram, ui, vi, tpage, clut, win);
      if (tw == 0u)
        return false;
      outw = raw ? tw : hrPack(hrChannels8(tw) * c / 128, d, dither, tw & 0x8000u);
    }
  } else if (gouraud) {
    outw = hrPack(clamp(c, ivec3(0), ivec3(255)), d, dither, 0u);
  } else {
    outw = hrPack(c, d, false, 0u); // the flat word, exactly
  }
  return true;
}

// One sample of a rectangle record: a 1x pixel's N x N samples are all alike
// (GPU::wideRect), except from the slot copy, which is copied sample by sample.
bool hrRectShade(highp usampler2D vram, highp sampler2D wide, vec2 frag, ivec4 p01, uvec2 uv,
                 uint colour, uvec4 attr, int n, out uint outw) {
  uint mode = attr.y;
  ivec3 c = ivec3(int(colour & 255u), int((colour >> 8) & 255u), int(colour >> 16));
  ivec2 k = ivec2(frag) - p01.xy / 16, t = ivec2(int(uv.x & 0xFFFFu), int(uv.x >> 16));
  outw = 0u;
  if ((mode & 1u) == 0u) {
    outw = hrPack(c, ivec2(0), false, 0u);
    return true;
  }
  if ((mode & 2048u) != 0u) {
    outw = hrWord(vram, t.x + k.x / n, t.y + k.y / n);
    return true;
  }
  if ((mode & 262144u) != 0u) {
    vec4 px = texelFetch(wide, t + k, 0);
    uvec3 q = uvec3(floor(px.rgb * 255.0 + 0.5)) >> 3u;
    outw = q.r | (q.g << 5) | (q.b << 10) | (px.a >= 0.25 ? 0x8000u : 0u);
  } else {
    outw = hrFetch(vram, (t.x + k.x / n) & 255, (t.y + k.y / n) & 255, attr.x & 0xFFFFu,
                   attr.x >> 16, attr.z);
  }
  if (outw == 0u)
    return false;
  if ((mode & 4u) == 0u)
    outw = hrPack(hrChannels8(outw) * c / 128, ivec2(0), false, outw & 0x8000u);
  return true;
}

bool hrShade(highp usampler2D vram, highp sampler2D wide, vec2 frag, ivec4 p01, ivec2 p2,
             uvec2 uv, uvec3 col, uvec4 attr, vec3 iz, int n, int pass, out vec4 o) {
  uint mode = attr.y, outw;
  bool textured = (mode & 1u) != 0u, blend = (mode & 8u) != 0u;
  int bm = int((mode >> 12) & 3u);
  o = vec4(0.0);
  if ((mode & 1024u) != 0u) {
    if (!hrRectShade(vram, wide, frag, p01, uv, col.x, attr, n, outw))
      return false;
  } else if (!hrTriShade(vram, frag, p01, p2, uv, col, attr, iz, n, outw)) {
    return false;
  }
  bool stp = (outw & 0x8000u) != 0u;
  float bit15 = stp || (mode & 256u) != 0u ? 1.0 : 0.0;
  vec3 F = vec3(hrChannels8(outw));
  if (pass == 4) { // only bit 15 is written
    o = vec4(0.0, 0.0, 0.0, bit15);
    return true;
  }
  if (pass == 2) { // mode 2, textured: the texels without bit 15
    if (stp)
      return false;
    o = vec4(F / 255.0, bit15);
    return true;
  }
  if (pass == 3) { // ... and those with it: B - F
    if (!stp)
      return false;
    o = vec4(F / 255.0, 1.0);
    return true;
  }
  // Blending: result = src + dst * src.a (mode 2: dst * a - src).
  if (pass == 1 && blend && (!textured || stp)) {
    if (bm == 0)
      o = vec4(F * 0.5 / 255.0, 128.0 / 255.0); // B/2 + F/2 (8.0 * k / 2: exact)
    else if (bm == 3)
      o = vec4(floor(F / 4.0) / 255.0, 1.0); // B + F/4
    else
      o = vec4(F / 255.0, 1.0); // B + F, or B - F
  } else {
    o = vec4(F / 255.0, pass == 1 ? 0.0 : bit15);
  }
  return true;
}

// A materialized block: its 1x word in the target's scale.
vec4 hrWordColor(uint w) {
  return vec4(vec3(hrChannels8(w)) / 255.0, 0.0);
}

// The composed N x picture at output pixel p: a block whose tag equals its
// word shows its samples (cut to 15 bits), any other the word. wordTag:
// the display area's (word, tag) per 1x pixel; org: its VRAM position.
// direct (widescreen): target is the wide atlas, org the picture's first
// sample there, and the columns outside [lit.x, lit.y) are black.
vec3 hrComposed(highp usampler2D wordTag, highp sampler2D target, ivec2 p, int n, ivec2 org,
                bool direct, ivec2 lit) {
  if (direct) {
    if (p.x < lit.x || p.x >= lit.y)
      return vec3(0.0);
    uvec3 q = uvec3(floor(texelFetch(target, org + p, 0).rgb * 255.0 + 0.5)) >> 3u;
    return vec3((q << 3u) | (q >> 2u));
  }
  ivec2 px = p / n;
  uvec2 wt = texelFetch(wordTag, px, 0).rg;
  uvec3 k;
  if (wt.x == wt.y) {
    ivec2 vp = ivec2((org.x + px.x) & 1023, (org.y + px.y) & 511);
    vec3 v = texelFetch(target, vp * n + (p - px * n), 0).rgb;
    k = uvec3(floor(v * 255.0 + 0.5)) >> 3u;
  } else {
    k = uvec3(wt.x & 31u, (wt.x >> 5) & 31u, (wt.x >> 10) & 31u);
  }
  return vec3((k << 3u) | (k >> 2u));
}

// down (the Downsample setting): p is a 1x pixel, the rounded mean of its
// n x n samples (downsampleRgb).
vec4 hrCompose(highp usampler2D wordTag, highp sampler2D target, ivec2 p, int n, ivec2 org,
               bool direct, ivec2 lit, bool down) {
  if (!down)
    return vec4(hrComposed(wordTag, target, p, n, org, direct, lit) / 255.0, 1.0);
  vec3 sum = vec3(0.0);
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < n; ++i)
      sum += hrComposed(wordTag, target, p * n + ivec2(i, j), n, org, direct, lit);
  float m = float(n * n);
  return vec4(floor((sum + floor(m * 0.5)) / m + 1e-4) / 255.0, 1.0);
}
