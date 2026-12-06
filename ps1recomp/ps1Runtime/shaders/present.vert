#version 450
// Vulkan presenter, filtered path: one triangle covering the viewport.
// uv = (0,0) at the picture's top left (Vulkan clip space has y down).

layout(location = 0) out vec2 vUv;

void main() {
  vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
  vUv = pos;
  gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
