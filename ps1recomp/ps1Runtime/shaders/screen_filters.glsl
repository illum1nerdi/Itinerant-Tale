// Screen filters: the output pass that turns the composed PS1 picture into
// window pixels. Shared by both presenters, so the code here has no #version
// and no resource declarations. Each wrapper (present.frag for Vulkan, the
// GLSL 3.30 string in renderer_opengl.cpp) defines, before including this:
//
//   uSrcSize   vec2   picture size in PS1 pixels (e.g. 320x240)
//   uOutSize   vec2   size of the picture's viewport in window pixels
//   uMode      int    filter: 0 sharp bilinear, 1 bilinear, 2 scanlines,
//                     3 CRT, 4 LCD (runtime/gpu/screen_filter.h)
//   uScanline  float  scanline strength, 0..1 (scanlines mode)
//   uCurvature float  CRT glass curvature, 0 (flat) .. 1 (full curve)
//   uSignal    int    video connection: 0 rgb, 1 component, 2 svideo,
//                     3 composite, 4 rf (signalPixel only)
//   uFrame     float  presented-frame counter (signalPixel only)
//   uAdjust    vec2   brightness gain and inverse gamma exponent (1,1 = off);
//                     applied by adjustColor() to the final colour
//   uRes       float  texels per PS1 pixel: 1, or the internal resolution N
//                     (the source then holds N x N texels per PS1 pixel)
//   uCrop      vec4   the part of the picture that shows (overscan): x, y,
//                     w, h in the picture's 0..1 coordinates; (0,0,1,1) for
//                     all of it (an exact identity)
//   uGlow      float  CRT phosphor glow, 0 (off) .. 1
//   vec3 glowFetch(vec2 uv)  the glow pass's output (glowPixel) at picture
//                            coordinate uv, bilinear, gamma-encoded
//   vec3 srcFetch(ivec2 p)   one PS1 pixel, clamped to the picture (at N > 1
//                            the bilinear sample at the pixel's centre)
//   vec3 srcLinear(vec2 p)   bilinear sample; p in PS1 pixels (centres at
//                            i + 0.5), clamped to the picture
//
// Everything that models the screen (scanline count, CRT beam lines and
// mask, LCD cells, the signal's dot clock) goes by uSrcSize, the logical PS1
// size, so the internal resolution only changes the sharpness, never the
// size or the look; only the sharp and smooth reconstructions sample the
// finer grid.
//
// and calls screenFilter(uv, fragCoord), with uv = (0,0) at the visible
// part's top left and (1,1) at its bottom right (the whole picture without
// an overscan crop; uOutSize is then the whole picture's size, as if it were
// all on screen). The video-signal emulation is a
// separate pass before it, at PS1 resolution: signalPixel(p) for each PS1
// pixel p, into an image the filter pass then reads as its source. Written for this project; the CRT mode
// follows the published outline of Timothy Lottes' CRT technique (Gaussian
// beam per scanline, Gaussian horizontal reconstruction, bloom, shadow mask,
// barrel warp), not any existing shader's code.

const float kPi = 3.14159265358979;

// Brightness and gamma, the very last step: gain, clamp, then the gamma
// curve. The neutral setting returns the colour untouched (exact identity).
vec3 adjustColor(vec3 c) {
  if (uAdjust.x == 1.0 && uAdjust.y == 1.0)
    return c;
  return pow(clamp(c * uAdjust.x, 0.0, 1.0), vec3(uAdjust.y));
}

// ---- shared helpers --------------------------------------------------------

// The visible part's uv -> the picture's (overscan).
vec2 cropUv(vec2 uv) { return uCrop.xy + uv * uCrop.zw; }

// Sharp bilinear: each PS1 pixel stays a flat block and only the ~1 window
// pixel where two blocks meet is blended. Even block widths at non-integer
// scales, without the blur of plain bilinear. (The presenters' default look.)
vec3 sharpBilinear(vec2 uv) {
  vec2 grid = uSrcSize * uRes; // texels of the picture (internal resolution)
  vec2 scale = uOutSize / grid;
  vec2 texel = uv * grid - 0.5;
  vec2 f = clamp((fract(texel) - 0.5) * scale + 0.5, 0.0, 1.0);
  return srcLinear((floor(texel) + 0.5 + f) / uRes);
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
const float kCrtGlow = 0.9;       // phosphor glow at uGlow 1 (linear light)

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
  // The tube face shows the visible part (overscan) of the picture.
  vec2 pu = cropUv(w);
  vec2 p = vec2(pu.x * uSrcSize.x, pu.y * beamLines());
  vec3 c = kCrtGain * crtBeam(p) + kCrtBloom * crtBloom(p);
  // The mask needs about three window pixels per PS1 pixel to read as
  // phosphors; below that it only adds colour fringes, so fade it out.
  float maskAmt = clamp(uOutSize.x / uSrcSize.x - 1.5, 0.0, 1.0);
  c *= mix(vec3(1.0), crtMask(fragCoord), maskAmt);
  // Phosphor glow: the light of bright phosphors scattered in the glass,
  // over the mask (the glow pass's wide blur of the bright parts).
  if (uGlow > 0.0)
    c += uGlow * kCrtGlow * toLinear(glowFetch(pu));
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

// ---- video signal ----------------------------------------------------------
//
// The cable between console and TV, NTSC (the US release). Each scanline is
// treated as a signal in time: a PS1 pixel holds its colour for one dot-clock
// period (53.693175 MHz / divider: 8 for 320 wide, 10 for 256, 5 for 512,
// 4 for 640, 7 for 368). The colour is split into YIQ and each part is
// band-limited by a Gaussian low-pass with its channel's bandwidth: the
// filter's sigma, in PS1 pixels, is 0.1325 * dotClock / bandwidth (a
// Gaussian's -3 dB point is at 0.1325 / sigma cycles per sample).
//
// Composite (and RF) put chroma on a 3.579545 MHz subcarrier added to luma:
//   s(t) = Y + I cos(phi) + Q sin(phi),  phi = 2 pi (t * fsc/dot + line/2 + frame/2)
// (fsc/dot = divider/15: the PS1's GPU clock is 15 * fsc, so the phase steps
// a fixed fraction per pixel; NTSC has 227.5 subcarrier cycles per line and
// an odd number of half-lines per frame, so it also flips each line and each
// frame). The TV then separates them again:
//   chroma: I and Q low-passed to their bandwidths (the bleed), plus cross-
//           colour: fine luma detail near the subcarrier frequency that the
//           chroma filter lets through demodulates (by 2 cos / 2 sin, minus
//           the local luma) as false colour, the rainbowing. How much gets
//           through depends on the TV's separation (a comb filter keeps most
//           of it out), so it is scaled per signal.
//   luma:   low-pass s; the chroma that passes (a share the decoder does not
//           cancel) stays in luma as the subcarrier's checkerboard, crawling
//           as the phase moves (dot crawl).
// The time axis is sampled 4 times per PS1 pixel so the subcarrier (above
// the pixel Nyquist rate in 320 mode) is represented properly. RF adds a
// faint delayed echo (ghost) and a little noise.

const mat3 kRgbToYiq = mat3(0.299, 0.5959, 0.2115,   // columns: R, G, B
                            0.587, -0.2746, -0.5227,
                            0.114, -0.3213, 0.3112);
const mat3 kYiqToRgb = mat3(1.0, 1.0, 1.0,           // columns: Y, I, Q
                            0.956, -0.272, -1.106,
                            0.619, -0.647, 1.703);

// Bandwidths in MHz: x luma, y I, z Q.
vec3 signalBands(int s) {
  if (s == 4)
    return vec3(3.0, 1.0, 0.4); // RF: the modulator's trap filter softens luma
  if (s == 3)
    return vec3(4.2, 1.3, 0.5); // composite
  if (s == 2)
    return vec3(5.0, 1.3, 0.5); // S-Video: chroma still band-limited
  return vec3(4.5, 2.5, 2.5);   // component
}

// Subcarrier crosstalk (composite and RF only): x the share of chroma left
// in luma (dot crawl), y the share of luma detail decoded as colour
// (rainbowing). Zero: luma and chroma on their own wires.
vec2 signalCrosstalk(int s) {
  if (s == 4)
    return vec2(0.5, 0.6);   // RF: a cheap notch-filter decoder
  if (s == 3)
    return vec2(0.15, 0.25); // composite: a decent (comb-filter) TV
  return vec2(0.0);
}

float gaussW(float d, float sigma) { return exp(-0.5 * d * d / (sigma * sigma)); }

// RF noise: a 0..1 value per pixel, frame and channel. Integer maths, so
// both presenters get the same bits. The finaliser is Chris Wellons'
// public-domain "lowbias32" mixer (see THIRD_PARTY.md).
float noise01(ivec2 p, uint frame, uint channel) {
  uint h = uint(p.x) + 1024u * (uint(p.y) + 512u * (frame + 64u * channel));
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return float(h >> 8) * (1.0 / 16777216.0);
}

vec3 signalPixel(ivec2 p) {
  if (uSignal <= 0)
    return srcFetch(p);
  float div = clamp(floor(2560.0 / uSrcSize.x + 0.5), 4.0, 10.0);
  float dotMHz = 53.693175 / div;
  float cyc = div / 15.0; // subcarrier cycles per PS1 pixel
  vec3 b = signalBands(uSignal);
  vec2 xt = signalCrosstalk(uSignal);
  bool modulated = xt.y > 0.0;
  bool rf = uSignal == 4;
  float sY = 0.1325 * dotMHz / b.x;
  float sI = 0.1325 * dotMHz / b.y;
  float sQ = 0.1325 * dotMHz / b.z;
  float sBar = 0.1325 * dotMHz / 2.0; // "local luma" for the chroma band-pass
  float sGhost = 0.6;
  float dGhost = 0.45 * dotMHz;       // echo ~0.45 us late
  float reach = 3.0 * max(max(sY, sI), max(sQ, modulated ? sBar : 0.0));
  if (rf)
    reach = max(reach, dGhost + 3.0 * sGhost);
  int R = int(clamp(ceil(reach), 1.0, 8.0));

  float phase0 = 0.5 * float(p.y) + 0.5 * mod(uFrame, 2.0);
  float xc = float(p.x) + 0.5;
  float yS = 0.0, yW = 0.0, iS = 0.0, iW = 0.0, qS = 0.0, qW = 0.0;
  float xI = 0.0, xQ = 0.0, iC = 0.0, qC = 0.0; // cross-colour sums
  float bS = 0.0, bW = 0.0, gS = 0.0, gW = 0.0;
  for (int k = -R; k <= R; ++k) {
    vec3 yiq = kRgbToYiq * srcFetch(ivec2(p.x + k, p.y));
    for (int j = 0; j < 4; ++j) {
      float t = float(p.x + k) + (float(j) + 0.5) * 0.25;
      float d = t - xc;
      float wy = gaussW(d, sY), wi = gaussW(d, sI), wq = gaussW(d, sQ);
      iS += wi * yiq.y;
      qS += wq * yiq.z;
      if (modulated) {
        float ph = 6.2831853 * (t * cyc + phase0);
        float c = cos(ph), sn = sin(ph);
        float s = yiq.x + yiq.y * c + yiq.z * sn;
        yS += wy * s;
        xI += wi * 2.0 * yiq.x * c;
        iC += wi * c;
        xQ += wq * 2.0 * yiq.x * sn;
        qC += wq * sn;
        float wb = gaussW(d, sBar);
        bS += wb * yiq.x;
        bW += wb;
        if (rf) {
          float wg = gaussW(d + dGhost, sGhost);
          gS += wg * s;
          gW += wg;
        }
      } else {
        yS += wy * yiq.x;
      }
      yW += wy;
      iW += wi;
      qW += wq;
    }
  }

  vec3 o = vec3(yS / yW, iS / iW, qS / qW);
  if (modulated) {
    // Luma: the chroma the low-pass let through, less what the decoder
    // cancels (a Gaussian passes exp(-2 pi^2 sigma^2 f^2) at frequency f).
    float ph = 6.2831853 * (xc * cyc + phase0);
    float hY = exp(-19.7392 * sY * sY * cyc * cyc);
    o.x -= (1.0 - xt.x) * hY * (o.y * cos(ph) + o.z * sin(ph));
    // Chroma: plus the luma detail demodulated as colour.
    float yBar = bS / bW;
    o.y += xt.y * (xI - 2.0 * yBar * iC) / iW;
    o.z += xt.y * (xQ - 2.0 * yBar * qC) / qW;
    if (rf) {
      o.x = (o.x + 0.12 * gS / gW) / 1.12;
      o.yz *= 0.9;
      uint f = uint(mod(uFrame, 64.0));
      o.x += (noise01(p, f, 0u) - 0.5) * 0.035;
      o.yz += (vec2(noise01(p, f, 1u), noise01(p, f, 2u)) - 0.5) * 0.02;
    }
  }
  return clamp(kYiqToRgb * o, 0.0, 1.0);
}

// ---- phosphor glow ---------------------------------------------------------
//
// The glow pass, at PS1 resolution like the signal pass: for each PS1 pixel
// a Gaussian (sigma about 1.8 pixels of a 320-wide, 240-line picture) over
// the bright parts of the picture in linear light (a soft knee keeps dark
// and mid tones out), stored gamma-encoded. The CRT filter adds it, scaled
// by uGlow, on top of the tube's light.
vec3 glowBright(vec3 c) {
  vec3 l = toLinear(c);
  return l * smoothstep(0.08, 0.6, max(l.r, max(l.g, l.b)));
}

vec3 glowPixel(ivec2 p) {
  // Kernel steps in source pixels: wider pictures and 480-line ones have
  // smaller pixels, so the glow keeps its size on the screen.
  float sx = max(1.0, floor(uSrcSize.x / 320.0 + 0.5));
  float sy = uSrcSize.y > 300.0 ? 2.0 : 1.0;
  vec3 sum = vec3(0.0);
  float wsum = 0.0;
  for (int dy = -4; dy <= 4; ++dy)
    for (int dx = -4; dx <= 4; ++dx) {
      float w = exp(-0.154 * float(dx * dx + dy * dy)); // sigma 1.8
      sum += w * glowBright(srcFetch(p + ivec2(int(float(dx) * sx), int(float(dy) * sy))));
      wsum += w;
    }
  return toGamma(sum / wsum);
}

// ---- entry -----------------------------------------------------------------

vec3 screenFilter(vec2 uv, vec2 fragCoord) {
  // The CRT warps the visible part (the tube face) and crops inside.
  if (uMode == 3)
    return crt(uv, fragCoord);
  uv = cropUv(uv);
  if (uMode == 1)
    return srcLinear(uv * uSrcSize);
  if (uMode == 2)
    return scanlines(uv);
  if (uMode == 4)
    return lcd(uv);
  return sharpBilinear(uv);
}

// ---- black frame insertion: beam simulation --------------------------------
//
// A rolling scan, like a CRT's electron beam, on a display refreshing k times
// per 60 Hz picture (frame_pacing.h): each refresh draws sub-frame `phase`
// (0..k-1) of the sweep. Each pixel's light for one 60 Hz period, in linear
// light, is emitted as a pulse that starts when the beam passes its row
// (tubePos 0 at the top, 1 at the bottom, in sub-frames: tubePos * k) and
// lasts as many sub-frames as its brightness needs (brightness x k x gain:
// a bright pixel spreads over more sub-frames, a dark one fades sooner).
// This refresh shows the part of the pulse inside [phase, phase + 1), from
// this period's picture (`cur`) and the tail of the previous period's
// (`prev`), whose bottom rows lit late. Adapted from the CRT beam simulator by
// Mark Rejhon (Blur Busters) and Timothy Lottes, MIT licence, (c) 2024
// (github.com/blurbusters/crt-beam-simulator; THIRD_PARTY.md): the
// interval-overlap model and its sRGB conversions; per refresh rather than
// on a free-running frame counter, so without its LCD anti-retention phase
// drift.
float beamToLinear(float c) {
  return c > 0.04045 ? pow(c / 1.055 + 0.055 / 1.055, 2.4) : c / 12.92;
}
float beamToSrgb(float c) {
  return clamp(c * 12.92, 0.0031308 * 12.92, pow(max(c, 0.0), 1.0 / 2.4) * 1.055 - 0.055);
}
vec3 beamToLinear(vec3 c) { return vec3(beamToLinear(c.r), beamToLinear(c.g), beamToLinear(c.b)); }
vec3 beamToSrgb(vec3 c) { return vec3(beamToSrgb(c.r), beamToSrgb(c.g), beamToSrgb(c.b)); }

vec3 beamOverlap(vec3 aStart, vec3 aEnd, float bStart, float bEnd) {
  return max(vec3(0.0), min(aEnd, vec3(bEnd)) - max(aStart, vec3(bStart)));
}

vec3 beamSimulate(vec3 cur, vec3 prev, float tubePos, float phase, float frames, float gain) {
  float scale = frames * gain;
  vec3 lc = beamToLinear(clamp(cur, 0.0, 1.0)) * scale;
  vec3 lp = beamToLinear(clamp(prev, 0.0, 1.0)) * scale;
  float tube = clamp(tubePos, 0.0, 1.0) * frames;
  vec3 sPrev = vec3(tube - frames), sCur = vec3(tube);
  vec3 o = beamOverlap(sPrev, sPrev + lp, phase, phase + 1.0) +
           beamOverlap(sCur, sCur + lc, phase, phase + 1.0);
  return clamp(beamToSrgb(o), 0.0, 1.0);
}
