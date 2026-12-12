#version 450
#extension GL_GOOGLE_include_directive : require
#include "hr_replay.glsl"
layout(location = 0) flat in uint vWord;
layout(location = 0) out vec4 oColor;
void main() { oColor = hrWordColor(vWord); }
