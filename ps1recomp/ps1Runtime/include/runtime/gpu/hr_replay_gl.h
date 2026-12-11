#pragma once
// GPU replay of the high-res pass, OpenGL 3.3 / GLES 3.0 back end
// (hr_gpu.h). Lives on the presenter's thread with its GL context current.
#include "runtime/gpu/gl_loader.h"
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/hr_gpu.h"

#include <cstdint>
#include <vector>

namespace ps1::gpu {

class HrReplayGL {
public:
  // Compiles the shaders and checks the limits (an N x VRAM target up to
  // 4x: 4096 x 2048). False: replay is not offered.
  bool init();
  void destroy();
  bool ready() const { return prog_ != 0; }
  // Replays every packet sealed up to `upTo` into the target.
  void drain(hrgpu::Queue &q, uint64_t upTo);
  // Composes `f` (a GPU-replay frame) into an RGBA8 texture of
  // GPU::kHiResMaxW x kHiResMaxH; the picture is its (w*n) x (h*n) corner.
  // 0: not possible (no target at that scale yet).
  GLuint compose(const HiResFrame &f);
  GLuint composedFbo() const { return outFbo_; }
  GLuint vramTexture() const { return vram_; } // (tests)
  // The GL state the replay changed, for the presenter: framebuffer 0,
  // blending and the scissor off, texture unit 0. (Callers set the rest.)
  static void restoreState();

private:
  void ensureTarget(int n);
  void runSegment(const hrgpu::Segment &s);
  void bindRecords(uint32_t first); // the triangle records' attributes from record `first`
  GLuint prog_ = 0, matProg_ = 0, compProg_ = 0;
  GLuint vao_ = 0, vbo_ = 0, matVao_ = 0, matVbo_ = 0, emptyVao_ = 0;
  GLuint vram_ = 0;               // 1024 x 512 R16UI: the 1x VRAM copy textures are read from
  GLuint target_ = 0, fbo_ = 0;   // (1024 n) x (512 n) RGBA8
  GLuint wordTag_ = 0;            // the display area's (word, tag), RG16UI
  GLuint out_ = 0, outFbo_ = 0;   // the composed picture
  int n_ = 0;
  int wtW_ = 0, wtH_ = 0;
  std::vector<uint16_t> wt_;
  // Uniform locations.
  GLint uN_ = -1, uPass_ = -1, uTarget_ = -1, uMatN_ = -1, uMatTarget_ = -1;
  GLint uCompN_ = -1, uCompOrg_ = -1;
};

} // namespace ps1::gpu
