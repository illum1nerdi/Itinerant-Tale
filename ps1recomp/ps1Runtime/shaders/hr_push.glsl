// Push constants of the Vulkan GPU replay (hr_replay_vk.cpp HrPush): the
// target's size in samples, the scale, the replay pass, the display origin.
layout(push_constant) uniform HrPush {
  vec2 target;
  int n;
  int pass;
  ivec2 org;
} pc;
