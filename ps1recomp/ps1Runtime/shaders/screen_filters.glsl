// Screen filters: the output pass that turns the composed PS1 picture into
// window pixels. Shared by both presenters, so the code here has no #version
// and no resource declarations. Each wrapper (present.frag for Vulkan, the
// GLSL 3.30 string in renderer_opengl.cpp) defines, before including this:
//
//   uSrcSize   vec2   picture size in PS1 pixels (e.g. 320x240)
//   uOutSize   vec2   size of the 4:3 viewport in window pixels
//   uMode      int    filter: 0 sharp bilinear, 1 bilinear, 2 scanlines,
//                     3 CRT, 4 LCD (runtime/gpu/screen_filter.h)
//   uScanline  float  scanline strength, 0..1 (scanlines mode)
//   uCurvature float  CRT glass curvature, 0 (flat) .. 1 (full curve)
//   vec3 srcFetch(ivec2 p)   one PS1 pixel, clamped to the picture
//   vec3 srcLinear(vec2 p)   bilinear sample; p in PS1 pixels (centres at
//                            i + 0.5), clamped to the picture
//
// and calls screenFilter(uv, fragCoord), with uv = (0,0) at the picture's top
// left and (1,1) at its bottom right. Written for this project; the CRT mode
// follows the published outline of Timothy Lottes' CRT technique (Gaussian
// beam per scanline, Gaussian horizontal reconstruction, bloom, shadow mask,
// barrel warp), not any existing shader's code.

const float kPi = 3.14159265358979;

// ---- shared helpers --------------------------------------------------------

// Sharp bilinear: each PS1 pixel stays a flat block and only the ~1 window
// pixel where two blocks meet is blended. Even block widths at non-integer
// scales, without the blur of plain bilinear. (The presenters' default look.)
vec3 sharpBilinear(vec2 uv) {
  vec2 scale = uOutSize / uSrcSize;
  vec2 texel = uv * uSrcSize - 0.5;
  vec2 f = clamp((fract(texel) - 0.5) * scale + 0.5, 0.0, 1.0);
  return srcLinear(floor(texel) + 0.5 + f);
}

// 480-line (interlaced) modes still have 240 beam lines on a TV.
float beamLines() { return uSrcSize.y > 300.0 ? uSrcSize.y * 0.5 : uSrcSize.y; }

vec3 toLinear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 toGamma(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

// ---- scanlines -------------------------------------------------------------

// Integral of cos^4(pi*y) dy: the dark-line profile below, which is 1 on the
// border between two lines and 0 at a line's centre.
float darkIntegral(float y) {
  return 0.375 * y + sin(2.0 * kPi * y) / (4.0 * kPi) + sin(4.0 * kPi * y) / (32.0 * kPi);
}

vec3 scanlines(vec2 uv) {
  vec3 c = sharpBilinear(uv);
  float lines = beamLines();
  // Average the profile over this window pixel's height (box filter), so the
  // lines never alias into moire bands at small window sizes: they fade into
  // an even dimming instead.
  float y = uv.y * lines;
  float d = max(lines / uOutSize.y, 1e-4);
  float dark = (darkIntegral(y + 0.5 * d) - darkIntegral(y - 0.5 * d)) / d;
  return c * (1.0 - clamp(uScanline, 0.0, 1.0) * dark);
}

// ---- CRT -------------------------------------------------------------------

const float kCrtHardScan = -12.0; // beam profile: more negative = thinner beam
const float kCrtHardPix = -4.0;   // horizontal reconstruction sharpness
const float kCrtGain = 1.25;      // linear-light gain: the dark gaps cost brightness
const float kCrtBloomScan = -2.0; // bloom: a wide, soft version of the above
const float kCrtBloomPix = -1.5;
const float kCrtBloom = 0.12;     // how much bloom is added
const vec2 kCrtWarp = vec2(1.0 / 32.0, 1.0 / 24.0); // barrel curve at uCurvature 1
const float kCrtMaskDark = 0.55;  // shadow mask: the other phosphors' level
const float kCrtMaskLight = 1.45; // and the lit phosphor's

vec2 crtWarp(vec2 uv, float curve) {
  vec2 c = uv * 2.0 - 1.0;
  vec2 k = kCrtWarp * curve;
  c *= vec2(1.0 + c.y * c.y * k.x, 1.0 + c.x * c.x * k.y);
  return c * 0.5 + 0.5;
}

// One beam line's pixel, in linear light. A 480-line picture's two rows per
// line are averaged.
vec3 crtPixel(int x, int line) {
  if (uSrcSize.y > 300.0)
    return 0.5 * (toLinear(srcFetch(ivec2(x, 2 * line))) +
                  toLinear(srcFetch(ivec2(x, 2 * line + 1))));
  return toLinear(srcFetch(ivec2(x, line)));
}

float gauss(float d, float hard) { return exp2(hard * d * d); }

// Horizontally reconstructed colour of beam line `line` at x = `px` (PS1
// pixels), from `taps` neighbours (odd) with a Gaussian of sharpness `hard`.
vec3 crtLine(float px, int line, int taps, float hard) {
  int x0 = int(floor(px));
  float dx = fract(px) - 0.5; // offset from the centre of pixel x0
  vec3 sum = vec3(0.0);
  float wsum = 0.0;
  int r = taps / 2;
  for (int k = -r; k <= r; ++k) {
    float w = gauss(float(k) - dx, hard);
    sum += crtPixel(x0 + k, line) * w;
    wsum += w;
  }
  return sum / wsum;
}

// The beam: each nearby line adds its colour weighted by a Gaussian of the
// distance to the line's centre. Not normalised, so the gaps between lines
// stay dark, as on a TV.
vec3 crtBeam(vec2 p) {
  int l0 = int(floor(p.y));
  float dy = fract(p.y) - 0.5;
  vec3 c = vec3(0.0);
  for (int k = -1; k <= 1; ++k)
    c += crtLine(p.x, l0 + k, 3, kCrtHardPix) * gauss(float(k) - dy, kCrtHardScan);
  return c;
}

// Bloom: the same, wider and softer, and normalised.
vec3 crtBloom(vec2 p) {
  int l0 = int(floor(p.y));
  float dy = fract(p.y) - 0.5;
  vec3 c = vec3(0.0);
  float wsum = 0.0;
  for (int k = -2; k <= 2; ++k) {
    float w = gauss(float(k) - dy, kCrtBloomScan);
    c += crtLine(p.x, l0 + k, 5, kCrtBloomPix) * w;
    wsum += w;
  }
  return c / wsum;
}

// Aperture-grille shadow mask: vertical R, G, B phosphor stripes, one window
// pixel each.
vec3 crtMask(vec2 fragCoord) {
  float s = mod(floor(fragCoord.x), 3.0);
  vec3 m = vec3(kCrtMaskDark);
  if (s < 0.5)
    m.r = kCrtMaskLight;
  else if (s < 1.5)
    m.g = kCrtMaskLight;
  else
    m.b = kCrtMaskLight;
  return m;
}

vec3 crt(vec2 uv, vec2 fragCoord) {
  // Curvature 0 is flat glass: no warp and no corner rounding, so the
  // picture fills its rectangle.
  float curve = clamp(uCurvature, 0.0, 1.0);
  vec2 w = crtWarp(uv, curve);
  if (w.x < 0.0 || w.y < 0.0 || w.x > 1.0 || w.y > 1.0)
    return vec3(0.0);
  vec2 p = vec2(w.x * uSrcSize.x, w.y * beamLines());
  vec3 c = kCrtGain * crtBeam(p) + kCrtBloom * crtBloom(p);
  // The mask needs about three window pixels per PS1 pixel to read as
  // phosphors; below that it only adds colour fringes, so fade it out.
  float maskAmt = clamp(uOutSize.x / uSrcSize.x - 1.5, 0.0, 1.0);
  c *= mix(vec3(1.0), crtMask(fragCoord), maskAmt);
  // Soften the edges of the curved tube face (up to 3 window pixels at full
  // curvature; none when flat).
  if (curve > 0.0) {
    vec2 e = min(w, 1.0 - w) * uOutSize;
    c *= clamp(min(e.x, e.y) / (3.0 * curve), 0.0, 1.0);
  }
  return toGamma(c);
}

// ---- LCD -------------------------------------------------------------------

// A handheld LCD: each PS1 pixel is a cell of three vertical R, G, B
// subpixel stripes with a dark gap around it.
vec3 lcd(vec2 uv) {
  vec2 p = uv * uSrcSize;
  vec2 cell = floor(p);
  vec2 f = p - cell;
  vec3 c = srcFetch(ivec2(cell));
  vec2 scale = uOutSize / uSrcSize; // window pixels per PS1 pixel

  // Grid: a gap of about 15% of the cell (at least half a window pixel)
  // on each side, antialiased; faded out when cells get too small to show it.
  vec2 edge = min(f, 1.0 - f) * scale; // distance to the cell border, window px
  vec2 gap = max(vec2(0.5), 0.15 * scale);
  vec2 g = clamp(edge / gap, 0.0, 1.0);
  float grid = mix(1.0, 0.25 + 0.75 * g.x * g.y,
                   clamp((min(scale.x, scale.y) - 1.5) / 1.5, 0.0, 1.0));

  // Subpixels need about three window pixels per cell to resolve.
  float sx = f.x * 3.0;
  vec3 stripe = clamp(1.0 - abs(vec3(sx) - vec3(0.5, 1.5, 2.5)), 0.0, 1.0);
  vec3 sub = 0.35 + 1.35 * stripe; // ~0.8 per channel across the cell
  sub = mix(vec3(1.0), sub, clamp((scale.x - 2.0) / 2.0, 0.0, 1.0));

  return c * sub * grid * 1.2;
}

// ---- entry -----------------------------------------------------------------

vec3 screenFilter(vec2 uv, vec2 fragCoord) {
  if (uMode == 1)
    return srcLinear(uv * uSrcSize);
  if (uMode == 2)
    return scanlines(uv);
  if (uMode == 3)
    return crt(uv, fragCoord);
  if (uMode == 4)
    return lcd(uv);
  return sharpBilinear(uv);
}
