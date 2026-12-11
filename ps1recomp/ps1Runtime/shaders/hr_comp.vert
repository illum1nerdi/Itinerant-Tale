#version 450
// Vulkan GPU replay: a full-screen triangle over the composed picture.
void main() {
  vec2 p = vec2(float((gl_VertexIndex & 1) * 4 - 1), float((gl_VertexIndex >> 1) * 4 - 1));
  gl_Position = vec4(p, 0.0, 1.0);
}
