#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan GPU replay: the exact CPU raster rule per sample (hrShade).
#include "hr_replay.glsl"
#include "hr_push.glsl"
layout(set = 0, binding = 0) uniform highp usampler2D uVram;
layout(set = 0, binding = 1) uniform highp sampler2D uWide; // a wide slot's copy
layout(location = 0) flat in ivec4 vP01;
layout(location = 1) flat in ivec2 vP2;
layout(location = 2) flat in uvec2 vUV;
layout(location = 3) flat in uvec3 vCol;
layout(location = 4) flat in uvec4 vAttr;
layout(location = 5) flat in vec3 vIz;
layout(location = 0) out vec4 oColor;
void main() {
  vec4 o;
  if (!hrShade(uVram, uWide, gl_FragCoord.xy, vP01, vP2, vUV, vCol, vAttr, vIz, pc.n, pc.pass, o))
    discard;
  oColor = o;
}
