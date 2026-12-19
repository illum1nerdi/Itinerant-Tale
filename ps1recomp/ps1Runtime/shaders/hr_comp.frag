#version 450
#extension GL_GOOGLE_include_directive : require
// Vulkan GPU replay: the display compose (tag current: the N x samples,
// else the 1x word).
#include "hr_replay.glsl"
#include "hr_push.glsl"
layout(set = 0, binding = 0) uniform highp usampler2D uWordTag;
layout(set = 0, binding = 1) uniform sampler2D uTargetTex;
layout(location = 0) out vec4 oColor;
void main() {
  oColor = hrCompose(uWordTag, uTargetTex, ivec2(gl_FragCoord.xy), pc.n, pc.org,
                     (pc.pass & 1) != 0, ivec2(pc.target), (pc.pass & 2) != 0);
}
