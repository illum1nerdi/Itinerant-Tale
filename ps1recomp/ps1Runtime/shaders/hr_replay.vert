#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan GPU replay: one triangle record per instance, 6 vertices
// (hr_replay_gl.cpp kReplayVert is the OpenGL twin).
#include "hr_replay.glsl"
#include "hr_push.glsl"
layout(location = 0) in ivec4 aP01;
layout(location = 1) in ivec2 aP2;
layout(location = 2) in uvec2 aUV;
layout(location = 3) in uvec3 aCol;
layout(location = 4) in uvec4 aAttr;
layout(location = 5) in vec3 aIz;
layout(location = 0) flat out ivec4 vP01;
layout(location = 1) flat out ivec2 vP2;
layout(location = 2) flat out uvec2 vUV;
layout(location = 3) flat out uvec3 vCol;
layout(location = 4) flat out uvec4 vAttr;
layout(location = 5) flat out vec3 vIz;
void main() {
  gl_Position = vec4((hrCorner(aP01, aP2, aAttr.y, gl_VertexIndex) + 0.5) / pc.target * 2.0 - 1.0, 0.0, 1.0);
  vP01 = aP01;
  vP2 = aP2;
  vUV = aUV;
  vCol = aCol;
  vAttr = aAttr;
  vIz = aIz;
}
