#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan presenter, filtered path: the screen filter over the composed
// picture (stage 0), or the video-signal pass that runs before it at PS1
// resolution (stage 1). The source image holds the picture at (0,0); see
// screen_filters.glsl for the interface, and FilterPush in
// presenter_vulkan.cpp for the push-constant layout.

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D srcTex;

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

#include "screen_filters.glsl"

void main() {
  if (pc.stage == 1)
    outColor = vec4(signalPixel(ivec2(gl_FragCoord.xy)), 1.0); // viewport at (0,0)
  else {
    vec3 c = adjustColor(screenFilter(vUv, gl_FragCoord.xy - pc.outOrigin));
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
