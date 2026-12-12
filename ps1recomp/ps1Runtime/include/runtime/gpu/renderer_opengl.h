#pragma once

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/gl_loader.h"
#include "runtime/gpu/hr_replay_gl.h"
#include "runtime/gpu/presenter.h"
#include <SDL2/SDL.h>
#include <atomic>
#include <string>
#include <vector>

namespace ps1::gpu {

class RendererOpenGL : public Presenter {
public:
  RendererOpenGL(GPU &gpu);
  ~RendererOpenGL() override;

  // Initialize SDL Window, GL Context, and compile shaders
  bool init(const std::string &windowTitle) override;

  // Upload VRAM texture and swap buffers
  void renderFrame() override;
  void setPaced(bool on) override;
  int64_t awaitRefresh() override;

  // Process SDL Events (close window, etc.)
  bool processEvents() override;

  // Cleanup
  void destroy() override;

#if defined(PS1_GLES)
  const char *name() const override { return "OpenGL ES"; }
#else
  const char *name() const override { return "OpenGL"; }
#endif
  SDL_Window *window() const override { return window_; }
  bool capture(const std::vector<FilterParams> &filters, uint32_t w, uint32_t h,
               std::vector<std::vector<uint8_t>> &images) override;

private:
  GPU &gpu_;
  SDL_Window *window_;
  SDL_GLContext glContext_;

  GLuint vao_, vbo_, ebo_;
  GLuint shaderProgram_;
  GLuint vramTexture_;
  // 24-bit display mode (MDEC movies): the composed RGB888 image.
  GLuint rgbTexture_ = 0;
  // Video-signal pass output (screen_filter.h VideoSignal) and its FBO.
  GLuint sigTex_ = 0;
  GLuint sigFbo_ = 0;
  std::vector<uint8_t> rgbBuf_;
  std::vector<Color16> snapVram_; // VRAM of the snapshot being presented
#if defined(PS1_GLES)
  std::vector<uint16_t> vram5551_; // snapVram_ as GLES's 5-5-5-1
  // Set by an SDL event watch when the app is back in the foreground.
  std::atomic<bool> foreground_{false};
  static int onAppEvent(void *self, SDL_Event *e);
#endif

  // Compile a shader stage
  GLuint compileShader(GLenum type, const char *source);

  // Link the program
  bool linkProgram(GLuint vShader, GLuint fShader);

  bool createResources();
  void setupGeometry();
  void setupTexture();

  // The internal-resolution picture (GPU::setInternalRes), up to
  // GPU::kHiResMaxW x kHiResMaxH; made on first use.
  GLuint hiTexture_ = 0;
  void ensureHiTexture();
  // The high-res pass's GPU replay (hr_replay_gl.h), offered to the GPU
  // when it initialised.
  HrReplayGL hrReplay_;
  bool hrReplayOk_ = false;
  std::vector<uint8_t> hrRead_; // its picture read back (OSD, shots)

  // The picture to draw: the w x h area at (x, y) of texture `tex` (a
  // texW x texH texture), in logical PS1 pixels; with `scale` N the
  // texture holds N x N texels per pixel (the internal resolution).
  // `lines480`: a 480-line interlaced mode (displayLines480).
  struct Source {
    GLuint tex;
    float x, y;
    int w, h;
    bool lines480 = false;
    int scale = 1;
    int texW = GPU::VRAM_WIDTH, texH = GPU::VRAM_HEIGHT;
    bool host = false; // a host menu's picture (overscan never crops it)
  };
  Source uploadSnapshot();
  // Black frame insertion for the filter pass (frame_pacing.h).
  struct Beam {
    float phase = 0, frames = 0, gain = 0.7f;
    bool prev = false;   // prevTex_ holds the previous period's picture
    float boost = 1.0f;  // brightness gain multiplier (Full frame boost)
  };
  // How drawPicture uses the phosphor glow's afterglow history: a capture
  // reads it (when it is the target's size), a live frame advances it
  // (`fresh`: a new picture) and shows it.
  enum class Glow { Capture, Live };
  void drawPicture(const Source &src, int fbW, int fbH, const FilterParams &filter,
                   const Beam &beam, Glow glowMode = Glow::Capture, bool fresh = false);

  // Phosphor glow (screen_filter.h crtGlow): the glow pass's output at PS1
  // resolution, and the afterglow's two histories at the window's size,
  // ping-ponged (presenter_vulkan.cpp has the same design).
  bool ensureGlow();
  bool ensureHistory(int w, int h);
  void destroyGlow();
  GLuint glowTex_ = 0, glowFbo_ = 0;
  GLuint histTex_[2] = {0, 0}, histFbo_[2] = {0, 0};
  int histW_ = 0, histH_ = 0, histCur_ = 0;
  bool histClear_ = true, histHasPrev_ = false, histLive_ = false;
  Viewport histVp_{0, 0, 0, 0};

  // Paced presentation: the swap interval to set, the last swap's time, the
  // picture on show (held between pictures) and the previous one (beam).
  void swapPaced();
  void copyToPrev(const Source &s);
  bool swapDirty_ = false;
  int64_t lastSwapNs_ = 0;
  bool havePic_ = false;
  Source lastSrc_{};
  static constexpr int kPrevW = static_cast<int>(GPU::kHiResMaxW);
  static constexpr int kPrevH = static_cast<int>(GPU::kHiResMaxH);
  GLuint prevTex_ = 0, readFbo_ = 0, prevFbo_ = 0;
  bool prevValid_ = false;
  int prevW_ = 0, prevH_ = 0, prevScale_ = 1;
};

} // namespace ps1::gpu
