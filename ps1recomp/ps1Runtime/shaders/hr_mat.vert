#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan GPU replay: block fills, one N x N quad per instance (VRAM index, word).
#include "hr_push.glsl"
layout(location = 0) in uvec2 aMat;
layout(location = 0) flat out uint vWord;
void main() {
  int idx = int(aMat.x);
  int c = gl_VertexIndex;
  vec2 p = vec2(float(((idx & 1023) + (c & 1)) * pc.n), float(((idx >> 10) + (c >> 1)) * pc.n));
  gl_Position = vec4(p / pc.target * 2.0 - 1.0, 0.0, 1.0);
  vWord = aMat.y;
}
