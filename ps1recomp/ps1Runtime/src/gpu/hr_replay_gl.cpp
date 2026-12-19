// GPU replay of the high-res pass, OpenGL back end (hr_replay_gl.h).
#include "runtime/gpu/hr_replay_gl.h"
#include "hr_replay_glsl.h" // generated from shaders/hr_replay.glsl: kHrReplayGlsl

#include <algorithm>
#include <fmt/format.h>
#include <string>

namespace ps1::gpu {

namespace {

#if defined(PS1_GLES)
const char *kHead = "#version 300 es\n"
                    "precision highp float;\n"
                    "precision highp int;\n"
                    "precision highp sampler2D;\n"
                    "precision highp usampler2D;\n";
#else
const char *kHead = "#version 330 core\n";
#endif

// The replayed polygons. Positions are in 1/16 sample; sample (sx, sy) is
// put at the pixel centre (sx + 0.5, sy + 0.5), where GL tests coverage. The
// projection is 2D (w = 1), so the interpolation is linear in the screen, as
// the CPU raster's is.
const char *kReplayVert = R"(
layout(location = 0) in ivec4 aP01;
layout(location = 1) in ivec2 aP2;
layout(location = 2) in uvec2 aUV;
layout(location = 3) in uvec3 aCol;
layout(location = 4) in uvec4 aAttr;
layout(location = 5) in vec3 aIz;
uniform vec2 uTarget;
flat out ivec4 vP01;
flat out ivec2 vP2;
flat out uvec2 vUV;
flat out uvec3 vCol;
flat out uvec4 vAttr;
flat out vec3 vIz;
void main() {
  gl_Position = vec4((hrCorner(aP01, aP2, aAttr.y, gl_VertexID) + 0.5) / uTarget * 2.0 - 1.0, 0.0, 1.0);
  vP01 = aP01;
  vP2 = aP2;
  vUV = aUV;
  vCol = aCol;
  vAttr = aAttr;
  vIz = aIz;
}
)";

const char *kReplayFrag = R"(
uniform highp usampler2D uVram;
uniform highp sampler2D uWide;
uniform int uN;
uniform int uPass;
flat in ivec4 vP01;
flat in ivec2 vP2;
flat in uvec2 vUV;
flat in uvec3 vCol;
flat in uvec4 vAttr;
flat in vec3 vIz;
out vec4 oColor;
void main() {
  vec4 o;
  if (!hrShade(uVram, uWide, gl_FragCoord.xy, vP01, vP2, vUV, vCol, vAttr, vIz, uN, uPass, o))
    discard;
  oColor = o;
}
)";

// Materialized blocks: one N x N quad per instance (VRAM index, word).
const char *kMatVert = R"(
layout(location = 0) in uvec2 aMat;
uniform int uN;
uniform vec2 uTarget;
flat out uint vWord;
void main() {
  int idx = int(aMat.x);
  int c = gl_VertexID;
  vec2 p = vec2(float(((idx & 1023) + (c & 1)) * uN), float(((idx >> 10) + (c >> 1)) * uN));
  gl_Position = vec4(p / uTarget * 2.0 - 1.0, 0.0, 1.0);
  vWord = aMat.y;
}
)";

const char *kMatFrag = R"(
flat in uint vWord;
out vec4 oColor;
void main() { oColor = hrWordColor(vWord); }
)";

// A full-screen triangle (no vertex data) over the composed picture.
const char *kCompVert = R"(
void main() {
  vec2 p = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID >> 1) * 4 - 1));
  gl_Position = vec4(p, 0.0, 1.0);
}
)";

const char *kCompFrag = R"(
uniform highp usampler2D uWordTag;
uniform highp sampler2D uTargetTex;
uniform int uN;
uniform ivec2 uOrg;
uniform ivec2 uLit;
uniform int uFlags; // 1: direct, 2: down
out vec4 oColor;
void main() {
  oColor = hrCompose(uWordTag, uTargetTex, ivec2(gl_FragCoord.xy), uN, uOrg, (uFlags & 1) != 0,
                     uLit, (uFlags & 2) != 0);
}
)";

GLuint compile(GLenum type, const std::string &src) {
  GLuint s = glCreateShader(type);
  const char *p = src.c_str();
  glShaderSource(s, 1, &p, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[2048];
    glGetShaderInfoLog(s, sizeof(log), nullptr, log);
    fmt::print(stderr, "[hr-gpu] shader: {}\n", log);
    glDeleteShader(s);
    return 0;
  }
  return s;
}

GLuint link(const char *vert, const char *frag, bool common) {
  const std::string lib = common ? std::string(kHrReplayGlsl) : std::string();
  GLuint v = compile(GL_VERTEX_SHADER, std::string(kHead) + lib + vert);
  GLuint f = compile(GL_FRAGMENT_SHADER, std::string(kHead) + lib + frag);
  if (!v || !f) {
    if (v)
      glDeleteShader(v);
    if (f)
      glDeleteShader(f);
    return 0;
  }
  GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  glLinkProgram(p);
  glDeleteShader(v);
  glDeleteShader(f);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[2048];
    glGetProgramInfoLog(p, sizeof(log), nullptr, log);
    fmt::print(stderr, "[hr-gpu] link: {}\n", log);
    glDeleteProgram(p);
    return 0;
  }
  return p;
}

void texParams(GLenum filter) {
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
}

} // namespace

bool HrReplayGL::init() {
  GLint maxTex = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
  if (maxTex < static_cast<GLint>(GPU::VRAM_WIDTH) * 4) {
    fmt::print(stderr, "[hr-gpu] GL_MAX_TEXTURE_SIZE {} is under 4096: no GPU replay\n", maxTex);
    return false;
  }
  prog_ = link(kReplayVert, kReplayFrag, true);
  matProg_ = link(kMatVert, kMatFrag, true);
  compProg_ = link(kCompVert, kCompFrag, true);
  if (!prog_ || !matProg_ || !compProg_) {
    destroy();
    return false;
  }
  glUseProgram(prog_);
  glUniform1i(glGetUniformLocation(prog_, "uVram"), 0);
  glUniform1i(glGetUniformLocation(prog_, "uWide"), 1);
  uN_ = glGetUniformLocation(prog_, "uN");
  uPass_ = glGetUniformLocation(prog_, "uPass");
  uTarget_ = glGetUniformLocation(prog_, "uTarget");
  glUseProgram(matProg_);
  uMatN_ = glGetUniformLocation(matProg_, "uN");
  uMatTarget_ = glGetUniformLocation(matProg_, "uTarget");
  glUseProgram(compProg_);
  glUniform1i(glGetUniformLocation(compProg_, "uWordTag"), 0);
  glUniform1i(glGetUniformLocation(compProg_, "uTargetTex"), 1);
  uCompN_ = glGetUniformLocation(compProg_, "uN");
  uCompOrg_ = glGetUniformLocation(compProg_, "uOrg");
  uCompLit_ = glGetUniformLocation(compProg_, "uLit");
  uCompFlags_ = glGetUniformLocation(compProg_, "uFlags");
  glUseProgram(0);

  // Vertex layouts (hrgpu::Vert, and the materializations' index/word pairs).
  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  for (GLuint a = 0; a <= 5; ++a) {
    glEnableVertexAttribArray(a);
    glVertexAttribDivisor(a, 1); // one record per triangle: 6 vertices, one instance
  }
  bindRecords(0);
  glGenVertexArrays(1, &matVao_);
  glGenBuffers(1, &matVbo_);
  glBindVertexArray(matVao_);
  glBindBuffer(GL_ARRAY_BUFFER, matVbo_);
  glEnableVertexAttribArray(0);
  glVertexAttribIPointer(0, 2, GL_UNSIGNED_INT, 8, nullptr);
  glVertexAttribDivisor(0, 1);
  glGenVertexArrays(1, &emptyVao_);
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);

  glGenTextures(1, &vram_);
  glBindTexture(GL_TEXTURE_2D, vram_);
  texParams(GL_NEAREST);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R16UI, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, 0, GL_RED_INTEGER,
               GL_UNSIGNED_SHORT, nullptr);
  glGenTextures(1, &out_);
  glBindTexture(GL_TEXTURE_2D, out_);
  texParams(GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GPU::kHiResMaxW, GPU::kHiResMaxH, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &outFbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, outFbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_, 0);
  const bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glBindTexture(GL_TEXTURE_2D, 0);
  if (!ok) {
    fmt::print(stderr, "[hr-gpu] the composed picture's framebuffer is incomplete\n");
    destroy();
    return false;
  }
  return true;
}

void HrReplayGL::bindRecords(uint32_t first) {
  const GLsizei st = sizeof(hrgpu::Vert);
  const size_t base = static_cast<size_t>(first) * st;
  auto off = [&](size_t o) { return reinterpret_cast<void *>(base + o); };
  glVertexAttribIPointer(0, 4, GL_INT, st, off(offsetof(hrgpu::Vert, x0)));
  glVertexAttribIPointer(1, 2, GL_INT, st, off(offsetof(hrgpu::Vert, x2)));
  glVertexAttribIPointer(2, 2, GL_UNSIGNED_INT, st, off(offsetof(hrgpu::Vert, uv01)));
  glVertexAttribIPointer(3, 3, GL_UNSIGNED_INT, st, off(offsetof(hrgpu::Vert, col)));
  glVertexAttribIPointer(4, 4, GL_UNSIGNED_INT, st, off(offsetof(hrgpu::Vert, tex)));
  glVertexAttribPointer(5, 3, GL_FLOAT, GL_FALSE, st, off(offsetof(hrgpu::Vert, iz)));
}

void HrReplayGL::destroy() {
  for (GLuint *p : {&prog_, &matProg_, &compProg_})
    if (*p) {
      glDeleteProgram(*p);
      *p = 0;
    }
  for (GLuint *v : {&vao_, &matVao_, &emptyVao_})
    if (*v) {
      glDeleteVertexArrays(1, v);
      *v = 0;
    }
  for (GLuint *b : {&vbo_, &matVbo_})
    if (*b) {
      glDeleteBuffers(1, b);
      *b = 0;
    }
  for (GLuint *f : {&fbo_, &outFbo_, &wideFbo_})
    if (*f) {
      glDeleteFramebuffers(1, f);
      *f = 0;
    }
  for (GLuint *t : {&vram_, &target_, &wordTag_, &out_, &wide_, &slot_})
    if (*t) {
      glDeleteTextures(1, t);
      *t = 0;
    }
  n_ = wideW_ = 0;
  outSeq_ = 0;
  wtW_ = wtH_ = 0;
}

bool HrReplayGL::ensureTarget(int n, int wideW) {
  if (n == n_ && wideW == wideW_ && target_)
    return true;
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) { // (someone else's)
  }
  n_ = 0;
  bool ok = true;
  auto complete = [] {
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  };
  for (GLuint *t : {&wide_, &slot_})
    if (*t) {
      glDeleteTextures(1, t);
      *t = 0;
    }
  if (wideW) {
    const int slotH = hrgpu::kWideRows * n;
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &slot_);
    glBindTexture(GL_TEXTURE_2D, slot_);
    texParams(GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wideW * n, slotH, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);
    glGenTextures(1, &wide_);
    glBindTexture(GL_TEXTURE_2D, wide_);
    texParams(GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wideW * n, slotH * hrgpu::kWideSlots, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    if (!wideFbo_)
      glGenFramebuffers(1, &wideFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, wideFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, wide_, 0);
    ok = complete();
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  wideW_ = wideW;
  if (!target_)
    glGenTextures(1, &target_);
  glBindTexture(GL_TEXTURE_2D, target_);
  texParams(GL_NEAREST);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GPU::VRAM_WIDTH * n, GPU::VRAM_HEIGHT * n, 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  if (!fbo_)
    glGenFramebuffers(1, &fbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_, 0);
  // (Every block starts stale on the CPU: the content is never shown.)
  glClearColor(0, 0, 0, 0);
  glDisable(GL_SCISSOR_TEST);
  glClear(GL_COLOR_BUFFER_BIT);
  if (!ok || !complete() || glGetError() != GL_NO_ERROR) {
    fmt::print(stderr, "[hr-gpu] OpenGL: the {}x target failed\n", n);
    failed_ = true;
    return false;
  }
  n_ = n;
  return true;
}

void HrReplayGL::drain(hrgpu::Queue &q, uint64_t upTo) {
  std::vector<hrgpu::Packet> packets = q.take(upTo);
  if (packets.empty())
    return;
  for (hrgpu::Packet &p : packets) {
    if (p.reset)
      ensureTarget(p.reset, p.wideW);
    if (!n_ || failed_)
      continue; // nothing to draw into yet (the first packet carries a reset)
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    for (const hrgpu::Segment &s : p.segs)
      runSegment(s);
  }
  restoreState();
}

void HrReplayGL::runSegment(const hrgpu::Segment &s) {
  const int tw = static_cast<int>(GPU::VRAM_WIDTH) * n_, th = static_cast<int>(GPU::VRAM_HEIGHT) * n_;
  if (!s.mat.empty()) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, tw, th);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(matProg_);
    glUniform1i(uMatN_, n_);
    glUniform2f(uMatTarget_, static_cast<float>(tw), static_cast<float>(th));
    glBindVertexArray(matVao_);
    glBindBuffer(GL_ARRAY_BUFFER, matVbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(s.mat.size() * 4), s.mat.data(),
                 GL_STREAM_DRAW);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(s.mat.size() / 2));
  }
  if (s.ops.empty() && s.wide.empty())
    return;
  glUseProgram(prog_);
  glUniform1i(uN_, n_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(s.verts.size() * sizeof(hrgpu::Vert)),
               s.verts.data(), GL_STREAM_DRAW);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, slot_);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, vram_);
  glEnable(GL_SCISSOR_TEST);
  pass_ = -1;
  auto into = [&](GLuint fbo, int w, int h) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glUniform2f(uTarget_, static_cast<float>(w), static_cast<float>(h));
  };
  hrgpu::runLists(
      s,
      [&](size_t k, size_t e) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
        for (; k < e; ++k) {
          const hrgpu::Op &op = s.ops[k];
          glTexSubImage2D(GL_TEXTURE_2D, 0, op.x, op.y, op.w, op.h, GL_RED_INTEGER,
                          GL_UNSIGNED_SHORT, s.words.data() + op.first);
        }
      },
      [&](size_t k, size_t e) {
        into(fbo_, tw, th);
        drawOps(s.ops, k, e);
      },
      [&](size_t k, size_t e) {
        if (!wide_)
          return;
        const int slotH = hrgpu::kWideRows * n_;
        into(wideFbo_, wideW_ * n_, slotH * hrgpu::kWideSlots);
        while (k < e) {
          if (s.wide[k].kind != hrgpu::Op::Copy) {
            size_t j = k;
            while (j < e && s.wide[j].kind != hrgpu::Op::Copy)
              ++j;
            drawOps(s.wide, k, j);
            k = j;
            continue;
          }
          // The slot copy that the next draws sample.
          const hrgpu::Op &op = s.wide[k++];
          glActiveTexture(GL_TEXTURE1);
          glCopyTexSubImage2D(GL_TEXTURE_2D, 0, op.clipX0,
                              op.clipY0 - static_cast<int>(op.first) * slotH, op.clipX0, op.clipY0,
                              op.clipX1 - op.clipX0 + 1, op.clipY1 - op.clipY0 + 1);
          glActiveTexture(GL_TEXTURE0);
        }
      });
  glBlendEquation(GL_FUNC_ADD);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
}

void HrReplayGL::drawOps(const std::vector<hrgpu::Op> &ops, size_t i, size_t j) {
  int eq = -1;
  bool alphaOnly = false;
  for (; i < j; ++i) {
    const hrgpu::Op &op = ops[i];
    const int p = static_cast<int>(op.pass);
    if (p != pass_) {
      glUniform1i(uPass_, p);
      pass_ = p;
    }
    if ((op.pass == hrgpu::Pass::Alpha) != alphaOnly) {
      alphaOnly = !alphaOnly;
      const GLboolean rgb = alphaOnly ? GL_FALSE : GL_TRUE;
      glColorMask(rgb, rgb, rgb, GL_TRUE);
    }
    if (op.pass == hrgpu::Pass::Opaque || op.pass == hrgpu::Pass::Sub2Opaque || alphaOnly) {
      glDisable(GL_BLEND);
    } else {
      glEnable(GL_BLEND);
      // result = src + dst * src.a; mode 2: dst * src.a - src.
      const int e = op.blendMode == 2 ? 1 : 0;
      if (e != eq) {
        glBlendEquation(e ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
        eq = e;
      }
      // The alpha is the draw's (bit 15: hrgpu::Pass::Alpha).
      glBlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ONE, GL_ZERO);
    }
    glScissor(op.clipX0, op.clipY0, op.clipX1 - op.clipX0 + 1, op.clipY1 - op.clipY0 + 1);
    // (No base instance in GL 3.3 / GLES 3.0: the records start where the
    // attribute pointers say.)
    bindRecords(op.first);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(op.count));
  }
  if (alphaOnly)
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

GLuint HrReplayGL::compose(const HiResFrame &f, bool down) {
  const size_t px = static_cast<size_t>(f.w) * f.h;
  if (!n_ || static_cast<int>(f.n) != n_ || f.w == 0 || f.h == 0 ||
      f.w * f.n > GPU::kHiResMaxW || f.h * f.n > GPU::kHiResMaxH ||
      (f.direct ? !wide_ || f.x0 + f.w * f.n > static_cast<uint32_t>(wideW_ * n_)
                : f.word.size() < px || f.tag.size() < px))
    // (The target may have been remade at another scale while the game thread
    // holds the last wide picture: out_ still has it.)
    return f.direct && outSeq_ && outSeq_ == f.gpuSeq && outN_ == f.n && outDown_ == down ? out_
                                                                                          : 0;
  glActiveTexture(GL_TEXTURE0);
  if (f.direct) {
    composeDraw(f, down);
    return out_;
  }
  // The display area's words and tags, interleaved for one RG16UI texture.
  wt_.resize(static_cast<size_t>(f.w) * f.h * 2);
  for (size_t i = 0, e = static_cast<size_t>(f.w) * f.h; i < e; ++i) {
    wt_[2 * i] = f.word[i];
    wt_[2 * i + 1] = f.tag[i];
  }
  glActiveTexture(GL_TEXTURE0);
  if (!wordTag_) {
    glGenTextures(1, &wordTag_);
    glBindTexture(GL_TEXTURE_2D, wordTag_);
    texParams(GL_NEAREST);
  }
  glBindTexture(GL_TEXTURE_2D, wordTag_);
  if (static_cast<int>(f.w) != wtW_ || static_cast<int>(f.h) != wtH_) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16UI, f.w, f.h, 0, GL_RG_INTEGER, GL_UNSIGNED_SHORT,
                 nullptr);
    wtW_ = static_cast<int>(f.w);
    wtH_ = static_cast<int>(f.h);
  }
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.w, f.h, GL_RG_INTEGER, GL_UNSIGNED_SHORT, wt_.data());
  composeDraw(f, down);
  return out_;
}

void HrReplayGL::composeDraw(const HiResFrame &f, bool down) {
  const uint32_t k = down ? 1 : f.n;
  glActiveTexture(GL_TEXTURE0);
  if (f.direct) // (not read: no texture of another type may be left there)
    glBindTexture(GL_TEXTURE_2D, vram_);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, f.direct ? wide_ : target_);
  glBindFramebuffer(GL_FRAMEBUFFER, outFbo_);
  glViewport(0, 0, f.w * k, f.h * k);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glUseProgram(compProg_);
  glUniform1i(uCompN_, n_);
  glUniform2i(uCompOrg_, static_cast<GLint>(f.x0), static_cast<GLint>(f.y0));
  glUniform2i(uCompLit_, static_cast<GLint>(f.lit0), static_cast<GLint>(f.lit1));
  glUniform1i(uCompFlags_, (f.direct ? 1 : 0) | (down ? 2 : 0));
  glBindVertexArray(emptyVao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  restoreState();
  outSeq_ = f.gpuSeq;
  outN_ = f.n;
  outDown_ = down;
}

void HrReplayGL::restoreState() {
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glBindVertexArray(0);
  glUseProgram(0);
  glActiveTexture(GL_TEXTURE0);
}

} // namespace ps1::gpu
