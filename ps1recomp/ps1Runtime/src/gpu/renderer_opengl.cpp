#include "runtime/gpu/renderer_opengl.h"
#include <fmt/format.h>
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/host_screen.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gpu/osd.h"
#include "runtime/psyq/psyq_state.h"
#include "screen_filters_glsl.h" // generated: kScreenFiltersGlsl
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>

#if !defined(_WIN32) && !defined(PS1_GLES)
// Desktop GL on Linux/macOS links the 3.x entry points directly.
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <SDL2/SDL_opengl.h>
#endif

#if defined(_WIN32)
// `name` is macro-expanded to ps1::gpu::gl::<name>, so these are qualified
// definitions at global scope of the externs declared in gl_loader.h.
#define PS1_GL_DEFINE(type, name) type name = nullptr;
PS1_GL_FUNCTIONS(PS1_GL_DEFINE)
#undef PS1_GL_DEFINE

bool ps1::gpu::loadGLFunctions() {
  bool ok = true;
#define PS1_GL_LOAD(type, name)                                                \
  name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#name));                 \
  if (!name) {                                                                 \
    fmt::print(stderr, "[RendererGL] missing GL entry point {}\n", #name);     \
    ok = false;                                                                \
  }
  PS1_GL_FUNCTIONS(PS1_GL_LOAD)
#undef PS1_GL_LOAD
  return ok;
}
#endif

namespace ps1::gpu {

// The shaders' first line: desktop GLSL 3.30, or GLSL ES 3.00 with explicit
// precision (highp: the filters do pixel arithmetic on positions up to
// 2304 texels and a 16-bit frame counter).
#if defined(PS1_GLES)
static const char *GLSL_VERSION = "#version 300 es\n"
                                  "precision highp float;\n"
                                  "precision highp int;\n"
                                  "precision highp sampler2D;\n";
#else
static const char *GLSL_VERSION = "#version 330 core\n";
#endif

// How VRAM's 16-bit pixels are uploaded (into a GL_RGB5_A1 texture).
#if defined(PS1_GLES)
static constexpr GLenum kVramUploadType = GL_UNSIGNED_SHORT_5_5_5_1;
#else
static constexpr GLenum kVramUploadType = GL_UNSIGNED_SHORT_1_5_5_5_REV;
#endif

static const char *VERTEX_SHADER_SRC = R"(
layout (location = 0) in vec2 aPos;
layout (location = 1) in vec2 aTexCoord;

out vec2 TexCoord;

void main() {
    gl_Position = vec4(aPos.x, aPos.y, 0.0, 1.0);
    TexCoord = aTexCoord;
}
)";

// The fragment shader: this GLSL 3.30 wrapper around the screen filters
// shared with the Vulkan presenter (shaders/screen_filters.glsl, embedded at
// build time as kScreenFiltersGlsl). The picture is the uSrcSize area at
// uOrigin of a uTexSize texture (VRAM, or the composed 24-bit image).
static const char *FRAGMENT_SHADER_HEAD = R"(
out vec4 FragColor;
in vec2 TexCoord;

uniform sampler2D srcTex;
uniform vec2 uTexSize;
uniform vec2 uOrigin;
uniform vec2 uSrcSize;
uniform vec2 uOutSize;
uniform vec2 uOutOrigin;
uniform int uMode;
uniform float uScanline;
uniform float uCurvature;
uniform int uSignal;
uniform float uFrame;
uniform int uStage; // 0: screen filter, 1: video-signal pass
uniform vec2 uAdjust; // brightness gain, inverse gamma exponent
uniform float uRes;   // texels per PS1 pixel (the internal resolution)
// Black frame insertion, beam simulation (frame_pacing.h): sub-frame,
// refreshes per 60 Hz (< 2: off), light gain, 1 when prevTex holds the
// previous 60 Hz period's picture (at (0,0), same size and scale).
uniform vec4 uBeam;
uniform sampler2D prevTex;
uniform vec2 uPrevTexSize;
uniform vec4 uCrop;      // the visible part (overscan): x, y, w, h in 0..1
uniform float uGlow;     // CRT phosphor glow, 0..1
uniform float uAfterglow; // the history's decay per picture (0: no history read)
uniform float uHistPrev; // stage 4: histB holds the previous picture
uniform sampler2D glowTex; // the glow pass's output (VRAM-sized texture)
uniform sampler2D histA;   // afterglow history: the last picture / the one on show
uniform sampler2D histB;   // the one before (stage 4)
bool gPrev = false; // source reads come from prevTex

// One PS1 pixel; at an internal resolution, the bilinear sample at its
// centre (the average of its middle texels).
vec3 srcFetch(ivec2 p) {
    p = clamp(p, ivec2(0), ivec2(uSrcSize) - 1);
    if (gPrev)
        return uRes <= 1.0 ? texelFetch(prevTex, p, 0).rgb
                           : texture(prevTex, (vec2(p) + 0.5) * uRes / uPrevTexSize).rgb;
    if (uRes <= 1.0)
        return texelFetch(srcTex, ivec2(uOrigin) + p, 0).rgb;
    return texture(srcTex, (uOrigin + (vec2(p) + 0.5) * uRes) / uTexSize).rgb;
}

// p in PS1 pixels. Stays inside the picture, so the other framebuffer never
// bleeds in.
vec3 srcLinear(vec2 p) {
    if (gPrev)
        return texture(prevTex, clamp(p * uRes, vec2(0.5), uSrcSize * uRes - 0.5) /
                                uPrevTexSize).rgb;
    return texture(srcTex, (uOrigin + clamp(p * uRes, vec2(0.5), uSrcSize * uRes - 0.5)) /
                           uTexSize).rgb;
}

vec3 glowFetch(vec2 uv) {
    return texture(glowTex, uv * uSrcSize / vec2(textureSize(glowTex, 0))).rgb;
}
)";

static const char *FRAGMENT_SHADER_MAIN = R"(
// The filter, and the afterglow: what the history at this pixel still glows
// with, where that is brighter.
vec3 filtered() {
    vec3 c = screenFilter(TexCoord, gl_FragCoord.xy - uOutOrigin);
    if (uAfterglow > 0.0)
        c = max(c, uAfterglow * texelFetch(histA, ivec2(gl_FragCoord.xy), 0).rgb);
    return c;
}

void main() {
    if (uStage == 1) // drawn with the viewport at (0,0), one fragment per PS1 pixel
        FragColor = vec4(signalPixel(ivec2(gl_FragCoord.xy)), 1.0);
    else if (uStage == 2) // the glow pass, like the signal pass
        FragColor = vec4(glowPixel(ivec2(gl_FragCoord.xy)), 1.0);
    else if (uStage == 3) // into the afterglow history: no brightness, no BFI
        FragColor = vec4(filtered(), 1.0);
    else if (uStage == 4) { // the history on screen
        ivec2 f = ivec2(gl_FragCoord.xy);
        vec3 c = adjustColor(texelFetch(histA, f, 0).rgb);
        if (uBeam.y > 1.5) {
            vec3 prev = uHistPrev > 0.5 ? adjustColor(texelFetch(histB, f, 0).rgb) : c;
            c = beamSimulate(c, prev, TexCoord.y, uBeam.x, uBeam.y, uBeam.z);
        }
        FragColor = vec4(c, 1.0);
    } else {
        vec3 c = adjustColor(filtered());
        if (uBeam.y > 1.5) {
            vec3 prev = c;
            if (uBeam.w > 0.5) {
                gPrev = true;
                prev = adjustColor(screenFilter(TexCoord, gl_FragCoord.xy - uOutOrigin));
                gPrev = false;
            }
            c = beamSimulate(c, prev, TexCoord.y, uBeam.x, uBeam.y, uBeam.z);
        }
        FragColor = vec4(c, 1.0);
    }
}
)";

RendererOpenGL::RendererOpenGL(GPU &gpu)
    : gpu_(gpu), window_(nullptr), glContext_(nullptr), vao_(0), vbo_(0),
      ebo_(0), shaderProgram_(0), vramTexture_(0) {}

RendererOpenGL::~RendererOpenGL() { destroy(); }

bool RendererOpenGL::init(const std::string &windowTitle) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
    fmt::print(stderr, "[RendererGL] SDL_Init Error: {}\n", SDL_GetError());
    return false;
  }

#if defined(PS1_GLES)
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif

  window_ = SDL_CreateWindow(
      windowTitle.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 800,
      600, // Initial window size (scaled up from native)
      // Hidden: the host sizes it (or makes it full screen), then shows it.
      SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN);

  if (!window_) {
    fmt::print(stderr, "[RendererGL] Window Error: {}\n", SDL_GetError());
    return false;
  }

  glContext_ = SDL_GL_CreateContext(window_);
  if (!glContext_) {
    fmt::print(stderr, "[RendererGL] GL Context Error: {}\n", SDL_GetError());
    return false;
  }
  if (!loadGLFunctions()) {
    fmt::print(stderr, "[RendererGL] OpenGL 3.3 entry points unavailable\n");
    return false;
  }
#if defined(PS1_GLES)
  if (const char *ver = reinterpret_cast<const char *>(glGetString(GL_VERSION)))
    fmt::print("[RendererGL] {} ({})\n", ver,
               reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
#endif

  // Not blocking on vsync: the host loop presents each new guest frame as soon
  // as it exists and polls input in between (main_host.cpp).  A Wayland
  // compositor still paces and tear-proofs what reaches the screen.
  SDL_GL_SetSwapInterval(0);
#if defined(PS1_GLES)
  SDL_AddEventWatch(&RendererOpenGL::onAppEvent, this);
  GLint maxTex = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
  if (maxTex < static_cast<GLint>(GPU::kHiResMaxW))
    fmt::print(stderr, "[RendererGL] max texture size {} < {}: internal resolutions above 1x "
                       "may not show\n",
               maxTex, GPU::kHiResMaxW);
#endif

  return createResources();
}

// Shaders, the quad and the textures, in the current context (init, and
// again if Android hands back a new context after the app was away).
bool RendererOpenGL::createResources() {
  const std::string vertSrc = std::string(GLSL_VERSION) + VERTEX_SHADER_SRC;
  GLuint vs = compileShader(GL_VERTEX_SHADER, vertSrc.c_str());
  const std::string fragSrc = std::string(GLSL_VERSION) + FRAGMENT_SHADER_HEAD +
                              kScreenFiltersGlsl + FRAGMENT_SHADER_MAIN;
  GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragSrc.c_str());
  if (!linkProgram(vs, fs)) {
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteProgram(shaderProgram_);
    shaderProgram_ = 0;
    return false;
  }
  glDeleteShader(vs);
  glDeleteShader(fs);

  setupGeometry();
  setupTexture();

  // The high-res pass's GPU replay: offered when it can run here. It never
  // stops the presenter from working (the CPU pass stays otherwise).
  hrReplayOk_ = hrReplay_.init();
  gpu_.setGpuReplayAvailable(hrReplayOk_);
  if (!hrReplayOk_)
    fmt::print(stderr, "[RendererGL] GPU replay of the high-res pass unavailable\n");
  return true;
}

GLuint RendererOpenGL::compileShader(GLenum type, const char *source) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, nullptr);
  glCompileShader(shader);

  GLint success;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
  if (!success) {
    char infoLog[512];
    glGetShaderInfoLog(shader, 512, nullptr, infoLog);
    fmt::print(stderr, "[RendererGL] Shader Compile Error:\n{}\n", infoLog);
  }
  return shader;
}

bool RendererOpenGL::linkProgram(GLuint vShader, GLuint fShader) {
  shaderProgram_ = glCreateProgram();
  glAttachShader(shaderProgram_, vShader);
  glAttachShader(shaderProgram_, fShader);
  glLinkProgram(shaderProgram_);

  GLint success;
  glGetProgramiv(shaderProgram_, GL_LINK_STATUS, &success);
  if (!success) {
    char infoLog[512];
    glGetProgramInfoLog(shaderProgram_, 512, nullptr, infoLog);
    fmt::print(stderr, "[RendererGL] Program Link Error:\n{}\n", infoLog);
    return false;
  }
  return true;
}

void RendererOpenGL::setupGeometry() {
  // Vertices for a full screen quad
  float vertices[] = {
      // positions  // texcoords
      // Mapping the 320x240 display area of VRAM to the quad
      // For now, map entire 1024x512 for debugging
      1.0f,  1.0f,  1.0f, 0.0f, // top right
      1.0f,  -1.0f, 1.0f, 1.0f, // bottom right
      -1.0f, -1.0f, 0.0f, 1.0f, // bottom left
      -1.0f, 1.0f,  0.0f, 0.0f  // top left
  };
  unsigned int indices[] = {
      0, 1, 3, // first triangle
      1, 2, 3  // second triangle
  };

  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glGenBuffers(1, &ebo_);

  glBindVertexArray(vao_);

  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);

  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices,
               GL_STATIC_DRAW);

  // Position
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)0);
  glEnableVertexAttribArray(0);
  // TexCoord
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                        (void *)(2 * sizeof(float)));
  glEnableVertexAttribArray(1);
}

void RendererOpenGL::setupTexture() {
  glGenTextures(1, &vramTexture_);
  glBindTexture(GL_TEXTURE_2D, vramTexture_);

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  // Linear, so the shader's sharp-bilinear blend has something to blend.
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  // Allocate empty texture 1024x512
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT,
               0, GL_RGBA, kVramUploadType, nullptr);

  // Same size, full 8 bits per channel, for the 24-bit display mode.
  glGenTextures(1, &rgbTexture_);
  glBindTexture(GL_TEXTURE_2D, rgbTexture_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, 0,
               GL_RGB, GL_UNSIGNED_BYTE, nullptr);

  // The video-signal pass's output (PS1 resolution, at (0,0)), and its FBO.
  glGenTextures(1, &sigTex_);
  glBindTexture(GL_TEXTURE_2D, sigTex_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &sigFbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, sigFbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sigTex_, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    // Without it, signals other than rgb show (and capture) nothing.
    fmt::print(stderr, "[OpenGL] video-signal framebuffer incomplete; signals unavailable\n");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &sigFbo_);
    sigFbo_ = 0;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

RendererOpenGL::Source RendererOpenGL::uploadSnapshot() {
  // Upload display snapshot (captured at VBlank) to texture.
  // Always upload regardless of the display-enable flag: our HLE BIOS does not
  // always re-send GP1(0x03) after a GPU reset, so isDisplayEnabled() can stay
  // false even though VRAM has valid content.
  DisplayState ds;
  // rgbBuf_: the true-colour picture, if true colour drew this snapshot.
  // hi: the internal-resolution frame, if this snapshot has one.
  std::shared_ptr<const HiResFrame> hi;
  gpu_.copyDisplaySnapshot(snapVram_, ds, rgbBuf_, hi);
  // GPU replay: what the game thread recorded up to this snapshot (or all of
  // it, when this picture isn't a replayed one), so the stream never waits.
  if (hrReplayOk_)
    hrReplay_.drain(gpu_.gpuReplayQueue(), hi && hi->gpu ? hi->gpuSeq : ~uint64_t{0});
  if (hrReplayOk_ && hrReplay_.failed()) {
    hrReplayOk_ = false;
    gpu_.setGpuReplayAvailable(false); // the CPU draws it instead
  }
  glBindTexture(GL_TEXTURE_2D, vramTexture_);
#if defined(PS1_GLES)
  // GLES has no 1-5-5-5 REV type: reorder each pixel (PS1: A BBBBB GGGGG
  // RRRRR, R in the low bits) into 5-5-5-1 (R in the high bits).
  vram5551_.resize(snapVram_.size());
  for (size_t i = 0; i < snapVram_.size(); ++i) {
    const uint16_t c = snapVram_[i].raw;
    vram5551_[i] = static_cast<uint16_t>(((c & 0x1F) << 11) | (((c >> 5) & 0x1F) << 6) |
                                         (((c >> 10) & 0x1F) << 1) | (c >> 15));
  }
  const void *vramPixels = vram5551_.data();
#else
  const void *vramPixels = snapVram_.data();
#endif
  glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, GL_RGBA,
                  kVramUploadType, vramPixels);

  // The display area from GP1, as of the VRAM snapshot. Never auto-detect
  // the origin: the default (0,0) from reset is correct when the game doesn't
  // send GP1(0x05). Games that store textures at x=320+ would fool a
  // pixel-count heuristic into showing the texture page instead of the
  // actual framebuffer.
  Source src{vramTexture_, static_cast<float>(ds.x0), static_cast<float>(ds.y0), 320, 240};

  // Derive width/height from GPUSTAT only when the game explicitly set
  // GP1(0x08). Otherwise keep the 320x240 default -- many games render 320px
  // wide without ever sending GP1(0x08) (the GPUSTAT reset value of hres=0
  // means "256px" but those bits are meaningless until the game configures them).
  // Shared with the display dump (vram_dump.cpp), including the vertical
  // display range crop.
  uint32_t dispW = 320, dispH = 240;
  displaySize(ds, dispW, dispH);
  src.w = static_cast<int>(dispW);
  src.h = static_cast<int>(dispH);
  src.lines480 = displayLines480(ds);

  // 24-bit display (GPUSTAT bit 21): the display area is a packed RGB888
  // byte stream, not 15-bit pixels. Compose it on the CPU (shared with the
  // display dump) and sample that image from its own texture instead. The
  // true-colour picture comes composed and goes the same way.
  // While an OSD indicator is on, a 15-bit picture goes this way too, so the
  // host can paint it (composeDisplay's 5->8 bit scaling matches the RGB5
  // texture's).
  const bool trueColor = !rgbBuf_.empty();
  const bool ff = osd().fastForward.load(std::memory_order_relaxed);
  const OsdBanner banner = osd().banner();
  // A host menu (host_screen.h) replaces the game's picture.
  uint32_t hostW = 0, hostH = 0;
  // (Its pictures are at most 640x480, inside the VRAM-sized texture.)
  const bool hostPic = hostScreen().copy(rgbBuf_, hostW, hostH);
  // The internal-resolution picture: composed here (the presenter's
  // thread), with the OSD painted at its scale; the layout and the filters
  // still go by the logical size.
  if (!hostPic && hi && hi->gpu) {
    // GPU replay: composed on the GPU. The OSD (painted on the CPU) and the
    // shot path need it read back; otherwise it never leaves the GPU.
    // Downsample (supersampling): composed at the logical size.
    const bool down = hi->n > 1 && filterSettings().downsample.load(std::memory_order_relaxed);
    if (const GLuint tex = hrReplayOk_ ? hrReplay_.compose(*hi, down) : 0) {
      const uint32_t n = down ? 1 : hi->n;
      const uint32_t cw = hi->w * n, ch = hi->h * n;
      const bool osdOn =
          ff || banner != OsdBanner::None || osd().hintShown() || osd().noticeShown();
      const bool shot = gpu_.wantGpuReplayShots();
      src = {tex, 0.0f, 0.0f, static_cast<int>(hi->w), static_cast<int>(hi->h), false,
             static_cast<int>(n), static_cast<int>(GPU::kHiResMaxW),
             static_cast<int>(GPU::kHiResMaxH)};
      if (osdOn || shot) {
        hrRead_.resize(static_cast<size_t>(cw) * ch * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, hrReplay_.composedFbo());
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, cw, ch, GL_RGBA, GL_UNSIGNED_BYTE, hrRead_.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        rgbBuf_.resize(static_cast<size_t>(cw) * ch * 3);
        for (size_t i = 0, e = static_cast<size_t>(cw) * ch; i < e; ++i)
          for (int c = 0; c < 3; ++c)
            rgbBuf_[i * 3 + c] = hrRead_[i * 4 + c];
        if (shot)
          gpu_.putGpuReplayShot(std::vector<uint8_t>(rgbBuf_), cw, ch);
        if (osdOn) {
          drawOsd(rgbBuf_, cw, ch, ff, banner);
          ensureHiTexture();
          glBindTexture(GL_TEXTURE_2D, hiTexture_);
          glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
          glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cw, ch, GL_RGB, GL_UNSIGNED_BYTE, rgbBuf_.data());
          src.tex = hiTexture_;
        }
      }
      return src;
    }
    // (No replayed picture: composeHiResFrame below shows the 1x words; a
    // widescreen frame has none, so the 1x display is shown.)
    if (hi->direct)
      hi.reset();
  }
  if (!hostPic && hi) {
    composeHiResFrame(*hi, rgbBuf_);
    // Downsample (supersampling): box-average the N x picture back to the
    // logical size, then show it as a 1x picture.
    uint32_t n = hi->n;
    if (n > 1 && filterSettings().downsample.load(std::memory_order_relaxed)) {
      downsampleRgb(rgbBuf_, hi->w * n, hi->h * n, n);
      n = 1;
    }
    const uint32_t cw = hi->w * n, ch = hi->h * n;
    drawOsd(rgbBuf_, cw, ch, ff, banner);
    ensureHiTexture();
    glBindTexture(GL_TEXTURE_2D, hiTexture_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cw, ch, GL_RGB, GL_UNSIGNED_BYTE, rgbBuf_.data());
    src = {hiTexture_, 0.0f, 0.0f, static_cast<int>(hi->w), static_cast<int>(hi->h), false,
           static_cast<int>(n), static_cast<int>(GPU::kHiResMaxW),
           static_cast<int>(GPU::kHiResMaxH)};
    return src;
  }
  if (hostPic || trueColor || (ds.modeSet && (ds.stat & (1u << 21))) || ff ||
      banner != OsdBanner::None || osd().hintShown() || osd().noticeShown()) {
    uint32_t cw = 0, ch = 0;
    if (hostPic) {
      cw = hostW;
      ch = hostH;
      src.w = static_cast<int>(cw);
      src.h = static_cast<int>(ch);
      src.lines480 = false;
      src.host = true;
    } else if (trueColor) {
      displaySize(ds, cw, ch);
    } else {
      composeDisplay(ds, snapVram_.data(), rgbBuf_, cw, ch);
    }
    drawOsd(rgbBuf_, cw, ch, ff, banner);
    glBindTexture(GL_TEXTURE_2D, rgbTexture_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cw, ch, GL_RGB, GL_UNSIGNED_BYTE,
                    rgbBuf_.data());
    src.tex = rgbTexture_;
    src.x = 0.0f;
    src.y = 0.0f;
  }
  return src;
}

void RendererOpenGL::ensureHiTexture() {
  if (hiTexture_)
    return;
  glGenTextures(1, &hiTexture_);
  glBindTexture(GL_TEXTURE_2D, hiTexture_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, GPU::kHiResMaxW, GPU::kHiResMaxH, 0, GL_RGB,
               GL_UNSIGNED_BYTE, nullptr);
}

// The glow pass's target (made on first use; false if it can't be).
bool RendererOpenGL::ensureGlow() {
  if (glowFbo_)
    return true;
  if (glowTex_) // tried and failed
    return false;
  glGenTextures(1, &glowTex_);
  glBindTexture(GL_TEXTURE_2D, glowTex_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glowTex_, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
    glowFbo_ = fbo;
  } else {
    fmt::print(stderr, "[OpenGL] phosphor glow framebuffer incomplete; glow off\n");
    glDeleteFramebuffers(1, &fbo);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return glowFbo_ != 0;
}

// The afterglow's two histories, `w` x `h` (made again on a size change,
// cleared to black).
bool RendererOpenGL::ensureHistory(int w, int h) {
  if (histFbo_[0] && histW_ == w && histH_ == h)
    return true;
  for (int i = 0; i < 2; ++i) {
    if (histFbo_[i])
      glDeleteFramebuffers(1, &histFbo_[i]);
    if (histTex_[i])
      glDeleteTextures(1, &histTex_[i]);
    histFbo_[i] = histTex_[i] = 0;
  }
  histW_ = histH_ = 0;
  histLive_ = false;
  if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
    return false;
  bool ok = true;
  for (int i = 0; i < 2; ++i) {
    glGenTextures(1, &histTex_[i]);
    glBindTexture(GL_TEXTURE_2D, histTex_[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &histFbo_[i]);
    glBindFramebuffer(GL_FRAMEBUFFER, histFbo_[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, histTex_[i], 0);
    ok = ok && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (!ok) {
    for (int i = 0; i < 2; ++i) {
      glDeleteFramebuffers(1, &histFbo_[i]);
      glDeleteTextures(1, &histTex_[i]);
      histFbo_[i] = histTex_[i] = 0;
    }
    return false;
  }
  histW_ = w;
  histH_ = h;
  histClear_ = true;
  return true;
}

void RendererOpenGL::destroyGlow() {
  if (glowFbo_)
    glDeleteFramebuffers(1, &glowFbo_);
  if (glowTex_)
    glDeleteTextures(1, &glowTex_);
  glowFbo_ = glowTex_ = 0;
  for (int i = 0; i < 2; ++i) {
    if (histFbo_[i])
      glDeleteFramebuffers(1, &histFbo_[i]);
    if (histTex_[i])
      glDeleteTextures(1, &histTex_[i]);
    histFbo_[i] = histTex_[i] = 0;
  }
  histW_ = histH_ = 0;
  histLive_ = false;
}

// Clears the bound framebuffer (`fbW` x `fbH`) to black and draws the
// picture through `filter` into its rectangle (layoutPictureOverscan, by
// the filter's scaling and overscan). With the CRT's phosphor glow, the glow
// pass runs first; live, each new picture (`fresh`) goes into an afterglow
// history first and the newest history is what is drawn (a capture reads
// the live history instead, when it is the same size).
void RendererOpenGL::drawPicture(const Source &srcIn, int fbW, int fbH,
                                 const FilterParams &filter, const Beam &beam, Glow glowMode,
                                 bool fresh) {
  Source src = srcIn;
  const float decay = crtAfterglowDecay(filter.crtGlow);
  float crop[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  float afterglow = 0.0f, histPrev = 0.0f;
  GLuint histA = 0, histB = 0;
  const bool glow =
      filter.filter == ScreenFilter::Crt && clampUnit(filter.crtGlow) > 0.0f && ensureGlow();
  auto setUniforms = [&](const Source &s, float outW, float outH, float outX, float outY,
                         int stage) {
    glUseProgram(shaderProgram_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s.tex);
    glUniform1i(glGetUniformLocation(shaderProgram_, "srcTex"), 0);
    glUniform2f(glGetUniformLocation(shaderProgram_, "uTexSize"), static_cast<float>(s.texW),
                static_cast<float>(s.texH));
    glUniform1f(glGetUniformLocation(shaderProgram_, "uRes"), static_cast<float>(s.scale));
    glUniform2f(glGetUniformLocation(shaderProgram_, "uOrigin"), s.x, s.y);
    glUniform2f(glGetUniformLocation(shaderProgram_, "uSrcSize"), static_cast<float>(s.w),
                static_cast<float>(s.h));
    glUniform2f(glGetUniformLocation(shaderProgram_, "uOutSize"), outW, outH);
    glUniform2f(glGetUniformLocation(shaderProgram_, "uOutOrigin"), outX, outY);
    glUniform1i(glGetUniformLocation(shaderProgram_, "uMode"), screenFilterMode(filter.filter));
    glUniform1f(glGetUniformLocation(shaderProgram_, "uScanline"),
                clampUnit(filter.scanlineStrength));
    glUniform1f(glGetUniformLocation(shaderProgram_, "uCurvature"),
                clampUnit(filter.crtCurvature));
    glUniform1i(glGetUniformLocation(shaderProgram_, "uSignal"), static_cast<int>(filter.signal));
    glUniform1f(glGetUniformLocation(shaderProgram_, "uFrame"),
                static_cast<float>(filter.frame & 0xFFFF));
    glUniform1i(glGetUniformLocation(shaderProgram_, "uStage"), stage);
    glUniform2f(glGetUniformLocation(shaderProgram_, "uAdjust"),
                brightnessGain(filter.brightness) *
                    (stage == 0 || stage == 4 ? beam.boost : 1.0f),
                gammaExponent(filter.gamma));
    // The beam simulation runs in the filter pass only; its previous
    // picture only when the source is the game's own (not the signal pass).
    const bool prev = stage == 0 && beam.prev && s.tex != sigTex_;
    glUniform4f(glGetUniformLocation(shaderProgram_, "uBeam"), beam.phase,
                stage == 0 || stage == 4 ? beam.frames : 0.0f, beam.gain, prev ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, prevTex_);
    glUniform1i(glGetUniformLocation(shaderProgram_, "prevTex"), 1);
    glUniform2f(glGetUniformLocation(shaderProgram_, "uPrevTexSize"), static_cast<float>(kPrevW),
                static_cast<float>(kPrevH));
    glUniform4f(glGetUniformLocation(shaderProgram_, "uCrop"), crop[0], crop[1], crop[2],
                crop[3]);
    glUniform1f(glGetUniformLocation(shaderProgram_, "uGlow"),
                glow && stage != 1 && stage != 2 ? clampUnit(filter.crtGlow) : 0.0f);
    glUniform1f(glGetUniformLocation(shaderProgram_, "uAfterglow"),
                stage == 0 || stage == 3 ? afterglow : 0.0f);
    glUniform1f(glGetUniformLocation(shaderProgram_, "uHistPrev"), histPrev);
    // Unused samplers get no texture (never read): never the target.
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, glow && stage != 2 ? glowTex_ : 0);
    glUniform1i(glGetUniformLocation(shaderProgram_, "glowTex"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, stage == 0 || stage >= 3 ? histA : 0);
    glUniform1i(glGetUniformLocation(shaderProgram_, "histA"), 3);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, stage == 4 ? histB : 0);
    glUniform1i(glGetUniformLocation(shaderProgram_, "histB"), 4);
    glActiveTexture(GL_TEXTURE0);
  };

  // Video signal: a pass at PS1 resolution into sigTex_, which the filter
  // then reads as its source.
  if (filter.signal != VideoSignal::Rgb && sigFbo_ && src.w > 0 && src.h > 0) {
    GLint target = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, sigFbo_);
    glViewport(0, 0, src.w, src.h);
    setUniforms(src, static_cast<float>(src.w), static_cast<float>(src.h), 0.0f, 0.0f, 1);
    glBindVertexArray(vao_);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target));
    // (The signal runs at PS1 resolution: an internal-resolution picture
    // is averaged per PS1 pixel on the way in, as the cable would.)
    src = {sigTex_, 0.0f, 0.0f, src.w, src.h, src.lines480};
  }

  GLint target = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
  // Overscan crops the game's picture, never a host menu's.
  const PictureLayout layout =
      layoutPictureOverscan(fbW, fbH, src.w, src.h, src.lines480, filter.scaling, wideWidth(),
                            filter.overscan && !srcIn.host);
  const Viewport &vp = layout.vp;
  std::copy(std::begin(layout.crop), std::end(layout.crop), crop);
  const bool havePicture = vp.w > 0 && vp.h > 0 && src.w > 0 && src.h > 0;
  // The history first: a size change makes it again (histLive_ false), so the
  // checks below see the picture as moved even with the viewport unchanged.
  const bool histReady =
      glow && havePicture && glowMode == Glow::Live && ensureHistory(fbW, fbH);
  // Live, a refresh that only shows the history again (a held picture)
  // needs no glow pass.
  const bool histMoved = !histLive_ || vp.x != histVp_.x || vp.y != histVp_.y ||
                         vp.w != histVp_.w || vp.h != histVp_.h;
  // The glow pass, at PS1 resolution like the signal pass.
  if (glow && havePicture && (glowMode != Glow::Live || fresh || histClear_ || histMoved)) {
    glBindFramebuffer(GL_FRAMEBUFFER, glowFbo_);
    glViewport(0, 0, src.w, src.h);
    setUniforms(src, static_cast<float>(src.w), static_cast<float>(src.h), 0.0f, 0.0f, 2);
    glBindVertexArray(vao_);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target));
  }
  auto drawFilter = [&](int stage) {
    glViewport(vp.x, vp.y, vp.w, vp.h);
    setUniforms(src, static_cast<float>(layout.full.w), static_cast<float>(layout.full.h),
                static_cast<float>(vp.x), static_cast<float>(vp.y), stage);
    glBindVertexArray(vao_);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
  };
  int stage = 0;
  if (histReady) {
    // Live: a history from before the glow was off, or with the picture
    // elsewhere, starts black; a new picture goes into the other history
    // with this one decayed; the newest history is drawn.
    if (histMoved)
      histClear_ = true;
    const bool cleared = histClear_;
    if (histClear_) {
      for (GLuint fbo : histFbo_) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, fbW, fbH);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
      }
      histClear_ = false;
      histHasPrev_ = false;
    }
    if (fresh || cleared) {
      const int c = histCur_;
      glBindFramebuffer(GL_FRAMEBUFFER, histFbo_[1 - c]);
      glViewport(0, 0, fbW, fbH);
      glClear(GL_COLOR_BUFFER_BIT);
      histA = histTex_[c];
      afterglow = decay;
      drawFilter(3);
      histCur_ = 1 - c;
      histHasPrev_ = !cleared;
    }
    histA = histTex_[histCur_];
    histB = histTex_[1 - histCur_];
    histPrev = histHasPrev_ && beam.prev ? 1.0f : 0.0f;
    histLive_ = true;
    histVp_ = vp;
    stage = 4;
  } else if (glow && havePicture && glowMode == Glow::Capture && !histMoved && histHasPrev_ &&
             histW_ == fbW && histH_ == fbH) {
    // A capture the window's size: the live afterglow too, from the history
    // before the newest picture (merged with this one as the window did).
    histA = histTex_[1 - histCur_];
    afterglow = decay;
  } else if (glowMode == Glow::Live) {
    histLive_ = false;
  }

  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target));
  glViewport(0, 0, fbW, fbH);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  if (!havePicture)
    return;
  drawFilter(stage);
}

void RendererOpenGL::renderFrame() {
  if (!window_)
    return;
#if defined(PS1_GLES)
  // Android: SDL drops the EGL surface while the app is in the background
  // (home, an app switch, the file picker) and makes a new one, with the
  // context current again, when it is back. Should the context itself have
  // been lost, SDL makes a new one: everything in it is made again.
  if (SDL_GLContext cur = SDL_GL_GetCurrentContext(); cur != glContext_) {
    if (!cur)
      return; // no surface yet
    // (The old names belonged to the lost context: forget, don't delete.)
    vao_ = vbo_ = ebo_ = shaderProgram_ = vramTexture_ = 0;
    rgbTexture_ = sigTex_ = sigFbo_ = hiTexture_ = 0;
    // The replay's target went with the context: the game thread starts
    // its high-res picture over.
    hrReplay_ = HrReplayGL{};
    gpu_.gpuReplayQueue().requestRestart();
    if (!createResources())
      return; // tried again next frame (glContext_ still differs)
    fmt::print("[RendererGL] GL context replaced: made its resources again\n");
    glContext_ = cur;
    prevTex_ = readFbo_ = prevFbo_ = 0;
    glowTex_ = glowFbo_ = 0;
    for (int i = 0; i < 2; ++i)
      histTex_[i] = histFbo_[i] = 0;
    histW_ = histH_ = 0;
    histLive_ = false;
    havePic_ = false;
    SDL_GL_SetSwapInterval(paced_ ? 1 : 0);
  }
  // A new EGL surface (after the app was away) may come back with the
  // default swap interval (1): set ours again on the first frame back.
  if (foreground_.exchange(false, std::memory_order_relaxed))
    SDL_GL_SetSwapInterval(paced_ ? 1 : 0);
#endif
  const RefreshPlan plan = takePlan();
  if (swapDirty_) {
    swapDirty_ = false;
    SDL_GL_SetSwapInterval(paced_ ? 1 : 0);
    havePic_ = false;
  }
  int w, h;
  SDL_GL_GetDrawableSize(window_, &w, &h); // pixels, not points (HiDPI)
#if defined(PS1_GLES)
  if (w <= 0 || h <= 0)
    return; // no surface
#endif
  if (paced_ && !plan.lit) {
    // Black frame insertion: a black refresh.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    swapPaced();
    return;
  }
  // Paced, a held picture (Classic Framerate, the refreshes between two
  // pictures) is drawn from the textures as they are.
  Source src;
  bool fresh = false; // a new picture (the afterglow advances)
  if (!paced_ || plan.newPicture || !havePic_) {
    fresh = true;
    if (paced_ && havePic_ && plan.beam)
      copyToPrev(lastSrc_); // before the upload overwrites it
    src = uploadSnapshot();
    lastSrc_ = src;
    havePic_ = true;
  } else {
    src = lastSrc_;
  }
  FilterParams params = filterSettings().params();
  // The subcarrier phase flips every emulated VBlank (field), so dot crawl
  // follows the game's frame rate, not the host's.
  params.frame = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  Beam beam;
  if (paced_) {
    if (plan.beam) {
      beam.phase = static_cast<float>(plan.beamPhase);
      beam.frames = static_cast<float>(plan.beamFrames);
      beam.gain = std::min(1.0f, 0.7f * plan.gain);
      beam.prev = !plan.beamPrevSame && prevValid_ && prevW_ == src.w && prevH_ == src.h &&
                  prevScale_ == src.scale;
    } else {
      beam.boost = plan.gain;
    }
  }
  drawPicture(src, w, h, params, beam, Glow::Live, fresh);
  swapPaced();
}

void RendererOpenGL::setPaced(bool on) {
  if (on != paced_) {
    paced_ = on;
    swapDirty_ = true; // swap interval 1 / 0, set on the GL thread
  }
}

int64_t RendererOpenGL::awaitRefresh() {
  // Paced, the previous swap already waited for its refresh (swapPaced);
  // 0 when there was none since (no surface): the caller keeps time.
  if (!paced_)
    return steadyNowNs();
  const int64_t t = lastSwapNs_;
  lastSwapNs_ = 0;
  return t;
}

// Swap; paced, then wait until the frame is on screen (no frame queued
// behind it), and note when.
void RendererOpenGL::swapPaced() {
  SDL_GL_SwapWindow(window_);
  if (paced_) {
    glFinish();
    lastSwapNs_ = steadyNowNs();
  }
}

// The picture `s` into prevTex_ at (0,0): the beam simulation's previous
// 60 Hz period.
void RendererOpenGL::copyToPrev(const Source &s) {
  prevValid_ = false;
  const int tw = s.w * s.scale, th = s.h * s.scale;
  if (tw <= 0 || th <= 0 || tw > kPrevW || th > kPrevH)
    return;
  if (!prevTex_) {
    glGenTextures(1, &prevTex_);
    glBindTexture(GL_TEXTURE_2D, prevTex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kPrevW, kPrevH, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);
    glGenFramebuffers(1, &readFbo_);
    glGenFramebuffers(1, &prevFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, prevTex_, 0);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo_);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.tex, 0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevFbo_);
  if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
      glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
    const int x = static_cast<int>(s.x), y = static_cast<int>(s.y);
    glBlitFramebuffer(x, y, x + tw, y + th, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    prevValid_ = true;
    prevW_ = s.w;
    prevH_ = s.h;
    prevScale_ = s.scale;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool RendererOpenGL::capture(const std::vector<FilterParams> &filters, uint32_t w, uint32_t h,
                             std::vector<std::vector<uint8_t>> &images) {
  images.assign(filters.size(), {});
  if (!window_ || w == 0 || h == 0 || w > 8192 || h > 8192)
    return false;
  while (glGetError() != GL_NO_ERROR) {
  }
  GLuint tex = 0, fbo = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
               GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);

  // One snapshot for every filter, so they all show the same frame.
  const Source src = uploadSnapshot();
  // PS1_GLOW_BENCH=<n> (as in the Vulkan presenter): the CRT filter at this
  // size without and with the phosphor glow (glow pass, filter into the
  // afterglow history, history onto the target), n times each, timed on the
  // wall clock around glFinish and printed. The live history is cleared
  // afterwards (a measurement run, not a play session).
  static const int benchRuns = [] {
    const char *e = std::getenv("PS1_GLOW_BENCH");
    return e ? std::clamp(std::atoi(e), 0, 1000) : 0;
  }();
  if (benchRuns > 0 && !filters.empty() && filters[0].filter == ScreenFilter::Crt &&
      clampUnit(filters[0].crtGlow) > 0.0f && src.w > 0 && src.h > 0) {
    const int fw = static_cast<int>(w), fh = static_cast<int>(h);
    FilterParams off = filters[0];
    off.crtGlow = 0.0f;
    const Beam none;
    auto timeRuns = [&](const FilterParams &f, Glow mode) {
      drawPicture(src, fw, fh, f, none, mode, true); // warm-up (history made)
      glFinish();
      const auto t0 = std::chrono::steady_clock::now();
      for (int i = 0; i < benchRuns; ++i)
        drawPicture(src, fw, fh, f, none, mode, true);
      glFinish();
      return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                 .count() /
             benchRuns;
    };
    const double base = timeRuns(off, Glow::Capture), glow = timeRuns(filters[0], Glow::Live);
    fmt::print("[glow] bench {}x{} (GL), {} runs: crt {:.3f} ms, crt + glow {:.3f} ms, glow adds "
               "{:.3f} ms\n",
               w, h, benchRuns, base, glow, glow - base);
    histLive_ = false;
    histClear_ = true;
  }
  // Read back as RGBA (the one format GLES guarantees), kept as RGB.
  std::vector<uint8_t> flipped(static_cast<size_t>(w) * h * 4);
  const size_t row = static_cast<size_t>(w) * 3;
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  for (size_t i = 0; i < filters.size(); ++i) {
    // Without the signal pass, a signal shot would be the plain picture
    // saved under the signal's name: leave it empty (failed).
    if (filters[i].signal != VideoSignal::Rgb && !sigFbo_)
      continue;
    Beam beam; // PS1_SHOT_BEAM: a beam-simulation sub-frame
    int phase = 0, frames = 0;
    if (shotBeam(phase, frames)) {
      beam.phase = static_cast<float>(phase);
      beam.frames = static_cast<float>(frames);
    }
    drawPicture(src, static_cast<int>(w), static_cast<int>(h), filters[i], beam);
    // GL rows run bottom-up.
    glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA,
                 GL_UNSIGNED_BYTE, flipped.data());
    auto &rgb = images[i];
    rgb.resize(row * h);
    for (uint32_t y = 0; y < h; ++y) {
      const uint8_t *src = &flipped[static_cast<size_t>(h - 1 - y) * w * 4];
      uint8_t *dst = &rgb[y * row];
      for (uint32_t x = 0; x < w; ++x)
        std::copy_n(src + x * 4, 3, dst + x * 3);
    }
  }

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  glDeleteTextures(1, &tex);
  if (glGetError() != GL_NO_ERROR) {
    images.assign(filters.size(), {});
    return false;
  }
  return !filters.empty();
}

bool RendererOpenGL::processEvents() {
  // Main loop in main_host.cpp already handles SDL_PollEvent.
  // We don't want to steal SDL_QUIT or other events here.
  return true;
}

#if defined(PS1_GLES)
// SDL event watch (any thread): note the return to the foreground.
int RendererOpenGL::onAppEvent(void *self, SDL_Event *e) {
  if (e->type == SDL_APP_DIDENTERFOREGROUND)
    static_cast<RendererOpenGL *>(self)->foreground_.store(true, std::memory_order_relaxed);
  return 0;
}
#endif

void RendererOpenGL::destroy() {
#if defined(PS1_GLES)
  SDL_DelEventWatch(&RendererOpenGL::onAppEvent, this);
#endif
  gpu_.setGpuReplayAvailable(false);
  if (glContext_)
    hrReplay_.destroy();
  hrReplayOk_ = false;
  if (vao_) {
    glDeleteVertexArrays(1, &vao_);
    vao_ = 0;
  }
  if (vbo_) {
    glDeleteBuffers(1, &vbo_);
    vbo_ = 0;
  }
  if (ebo_) {
    glDeleteBuffers(1, &ebo_);
    ebo_ = 0;
  }
  if (shaderProgram_) {
    glDeleteProgram(shaderProgram_);
    shaderProgram_ = 0;
  }
  if (vramTexture_) {
    glDeleteTextures(1, &vramTexture_);
    vramTexture_ = 0;
  }
  if (rgbTexture_) {
    glDeleteTextures(1, &rgbTexture_);
    rgbTexture_ = 0;
  }
  if (hiTexture_) {
    glDeleteTextures(1, &hiTexture_);
    hiTexture_ = 0;
  }
  if (sigFbo_) {
    glDeleteFramebuffers(1, &sigFbo_);
    sigFbo_ = 0;
  }
  if (sigTex_) {
    glDeleteTextures(1, &sigTex_);
    sigTex_ = 0;
  }
  destroyGlow();
  if (prevTex_) {
    glDeleteTextures(1, &prevTex_);
    glDeleteFramebuffers(1, &readFbo_);
    glDeleteFramebuffers(1, &prevFbo_);
    prevTex_ = readFbo_ = prevFbo_ = 0;
  }

  if (glContext_) {
    SDL_GL_DeleteContext(glContext_);
    glContext_ = nullptr;
  }
  if (window_) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }

  SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

} // namespace ps1::gpu
