#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan presenter, filtered path: the screen filter over the composed
// picture (stage 0), the video-signal pass that runs before it at PS1
// resolution (stage 1), the phosphor glow pass, also at PS1 resolution
// (stage 2), and the afterglow's two passes: the filter into the history
// image (stage 3) and the history onto the screen (stage 4). The source
// image holds the picture at (0,0); see screen_filters.glsl for the
// interface, and FilterPush in presenter_vulkan.cpp for the push-constant
// layout.

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D srcTex;
// Phosphor glow (screen_filter.h crtGlow): the glow pass's output (PS1
// resolution, at (0,0) of a 1024x512 image: glowFetch), and the
// afterglow history: A the picture before (stage 0/3) or the one on show
// (stage 4), B the one before that (stage 4, the beam simulation). Unused
// ones are bound to a 1x1 black image.
layout(set = 1, binding = 0) uniform sampler2D glowTex;
layout(set = 1, binding = 1) uniform sampler2D histA;
layout(set = 1, binding = 2) uniform sampler2D histB;

layout(push_constant) uniform Push {
  vec2 srcSize;
  vec2 outSize;
  vec2 texSize;
  vec2 outOrigin;
  int mode;
  float scanline;
  float curvature;
  int signal;
  float frame;
  int stage; // 0: screen filter, 1: video-signal pass
  vec2 adjust; // brightness gain, inverse gamma exponent
  float res;   // texels per PS1 pixel (the internal resolution)
  // Black frame insertion, beam simulation (frame_pacing.h): this refresh's
  // sub-frame, refreshes per 60 Hz (< 2: off), the light gain, and where the
  // previous picture sits below this one in the source (texel rows; 0: the
  // same picture).
  float beamPhase;
  float beamFrames;
  float beamGain;
  float prevOff;
  float glow;      // CRT phosphor glow, 0..1 (0: off)
  float afterglow; // the history's decay per picture (0: no history read)
  float histPrev;  // stage 4: histB holds the previous picture (1) or not (0)
  vec4 crop;       // the visible part (overscan): x, y, w, h in 0..1
} pc;

// Rows added to every source read: the previous picture is stacked below.
float gYOff = 0.0;

#define uSrcSize pc.srcSize
#define uOutSize pc.outSize
#define uMode pc.mode
#define uScanline pc.scanline
#define uCurvature pc.curvature
#define uSignal pc.signal
#define uFrame pc.frame
#define uAdjust pc.adjust
#define uRes pc.res
#define uCrop pc.crop
#define uGlow pc.glow

// One PS1 pixel; at an internal resolution, the bilinear sample at its
// centre (the average of its middle texels).
vec3 srcFetch(ivec2 p) {
  p = clamp(p, ivec2(0), ivec2(pc.srcSize) - 1);
  if (pc.res <= 1.0)
    return texelFetch(srcTex, p + ivec2(0, int(gYOff)), 0).rgb;
  return texture(srcTex, ((vec2(p) + 0.5) * pc.res + vec2(0.0, gYOff)) / pc.texSize).rgb;
}

// p in PS1 pixels.
vec3 srcLinear(vec2 p) {
  return texture(srcTex, (clamp(p * pc.res, vec2(0.5), pc.srcSize * pc.res - 0.5) + vec2(0.0, gYOff)) /
                             pc.texSize).rgb;
}

// The glow image is the same size as the signal image (1024x512).
vec3 glowFetch(vec2 uv) { return texture(glowTex, uv * pc.srcSize / vec2(1024.0, 512.0)).rgb; }

#include "screen_filters.glsl"

// The filter, and the afterglow: what the history at this pixel still glows
// with, where that is brighter.
vec3 filtered() {
  vec3 c = screenFilter(vUv, gl_FragCoord.xy - pc.outOrigin);
  if (pc.afterglow > 0.0)
    c = max(c, pc.afterglow * texelFetch(histA, ivec2(gl_FragCoord.xy), 0).rgb);
  return c;
}

void main() {
  if (pc.stage == 1)
    outColor = vec4(signalPixel(ivec2(gl_FragCoord.xy)), 1.0); // viewport at (0,0)
  else if (pc.stage == 2)
    outColor = vec4(glowPixel(ivec2(gl_FragCoord.xy)), 1.0); // viewport at (0,0)
  else if (pc.stage == 3)
    outColor = vec4(filtered(), 1.0); // the history: no brightness, no BFI
  else if (pc.stage == 4) {
    // The history on screen; the beam simulation's previous picture is the
    // history before it.
    ivec2 f = ivec2(gl_FragCoord.xy);
    vec3 c = adjustColor(texelFetch(histA, f, 0).rgb);
    if (pc.beamFrames > 1.5) {
      vec3 prev = pc.histPrev > 0.5 ? adjustColor(texelFetch(histB, f, 0).rgb) : c;
      c = beamSimulate(c, prev, vUv.y, pc.beamPhase, pc.beamFrames, pc.beamGain);
    }
    outColor = vec4(c, 1.0);
  } else {
    vec3 c = adjustColor(filtered());
    if (pc.beamFrames > 1.5) {
      vec3 prev = c;
      if (pc.prevOff > 0.0) {
        gYOff = pc.prevOff;
        prev = adjustColor(screenFilter(vUv, gl_FragCoord.xy - pc.outOrigin));
        gYOff = 0.0;
      }
      c = beamSimulate(c, prev, vUv.y, pc.beamPhase, pc.beamFrames, pc.beamGain);
    }
    outColor = vec4(c, 1.0);
  }
}
