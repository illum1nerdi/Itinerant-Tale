// Minimal OpenGL 3.3 core loader.
//
// Linux/macOS link GL 3.x entry points directly.  Windows' opengl32.dll only
// exports GL 1.1, so everything newer is fetched through SDL_GL_GetProcAddress
// once a context exists.  Call ps1::gpu::loadGLFunctions() right after
// SDL_GL_CreateContext; it is a no-op where direct linking works.
#pragma once

#if defined(_WIN32)
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h> // GL 1.1 prototypes + glext.h PFN typedefs

// X(type, name) for every post-1.1 entry point the runtime uses.
#define PS1_GL_FUNCTIONS(X)                                                    \
  X(PFNGLATTACHSHADERPROC, glAttachShader)                                     \
  X(PFNGLBINDBUFFERPROC, glBindBuffer)                                         \
  X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                               \
  X(PFNGLBUFFERDATAPROC, glBufferData)                                         \
  X(PFNGLCOMPILESHADERPROC, glCompileShader)                                   \
  X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                   \
  X(PFNGLCREATESHADERPROC, glCreateShader)                                     \
  X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers)                                   \
  X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                                   \
  X(PFNGLDELETESHADERPROC, glDeleteShader)                                     \
  X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays)                         \
  X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray)               \
  X(PFNGLGENBUFFERSPROC, glGenBuffers)                                         \
  X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)                               \
  X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)                           \
  X(PFNGLGETPROGRAMIVPROC, glGetProgramiv)                                     \
  X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                             \
  X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                       \
  X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                         \
  X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                       \
  X(PFNGLSHADERSOURCEPROC, glShaderSource)                                     \
  X(PFNGLUNIFORM1IPROC, glUniform1i)                                           \
  X(PFNGLUNIFORM1FPROC, glUniform1f)                                           \
  X(PFNGLUNIFORM2FPROC, glUniform2f)                                           \
  X(PFNGLUNIFORM4FPROC, glUniform4f)                                           \
  X(PFNGLUSEPROGRAMPROC, glUseProgram)                                         \
  X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer)                       \
  X(PFNGLACTIVETEXTUREPROC, glActiveTexture)                                   \
  X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers)                               \
  X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)                               \
  X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)                     \
  X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers)                         \
  X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus)                 \
  X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer)                               \
  X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer)                     \
  X(PFNGLVERTEXATTRIBDIVISORPROC, glVertexAttribDivisor)                       \
  X(PFNGLDRAWARRAYSINSTANCEDPROC, glDrawArraysInstanced)                       \
  X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate)                           \
  X(PFNGLBLENDEQUATIONPROC, glBlendEquation)                                   \
  X(PFNGLUNIFORM2IPROC, glUniform2i)

namespace ps1::gpu::gl {
#define PS1_GL_DECLARE(type, name) extern type name;
PS1_GL_FUNCTIONS(PS1_GL_DECLARE)
#undef PS1_GL_DECLARE
} // namespace ps1::gpu::gl

// Route bare gl* calls to the loaded pointers (the glad approach).
#define glAttachShader ps1::gpu::gl::glAttachShader
#define glBindBuffer ps1::gpu::gl::glBindBuffer
#define glBindVertexArray ps1::gpu::gl::glBindVertexArray
#define glBufferData ps1::gpu::gl::glBufferData
#define glCompileShader ps1::gpu::gl::glCompileShader
#define glCreateProgram ps1::gpu::gl::glCreateProgram
#define glCreateShader ps1::gpu::gl::glCreateShader
#define glDeleteBuffers ps1::gpu::gl::glDeleteBuffers
#define glDeleteProgram ps1::gpu::gl::glDeleteProgram
#define glDeleteShader ps1::gpu::gl::glDeleteShader
#define glDeleteVertexArrays ps1::gpu::gl::glDeleteVertexArrays
#define glEnableVertexAttribArray ps1::gpu::gl::glEnableVertexAttribArray
#define glGenBuffers ps1::gpu::gl::glGenBuffers
#define glGenVertexArrays ps1::gpu::gl::glGenVertexArrays
#define glGetProgramInfoLog ps1::gpu::gl::glGetProgramInfoLog
#define glGetProgramiv ps1::gpu::gl::glGetProgramiv
#define glGetShaderInfoLog ps1::gpu::gl::glGetShaderInfoLog
#define glGetShaderiv ps1::gpu::gl::glGetShaderiv
#define glGetUniformLocation ps1::gpu::gl::glGetUniformLocation
#define glLinkProgram ps1::gpu::gl::glLinkProgram
#define glShaderSource ps1::gpu::gl::glShaderSource
#define glUniform1i ps1::gpu::gl::glUniform1i
#define glUniform1f ps1::gpu::gl::glUniform1f
#define glUniform2f ps1::gpu::gl::glUniform2f
#define glUniform4f ps1::gpu::gl::glUniform4f
#define glUseProgram ps1::gpu::gl::glUseProgram
#define glVertexAttribPointer ps1::gpu::gl::glVertexAttribPointer
#define glActiveTexture ps1::gpu::gl::glActiveTexture
#define glGenFramebuffers ps1::gpu::gl::glGenFramebuffers
#define glBindFramebuffer ps1::gpu::gl::glBindFramebuffer
#define glFramebufferTexture2D ps1::gpu::gl::glFramebufferTexture2D
#define glDeleteFramebuffers ps1::gpu::gl::glDeleteFramebuffers
#define glCheckFramebufferStatus ps1::gpu::gl::glCheckFramebufferStatus
#define glBlitFramebuffer ps1::gpu::gl::glBlitFramebuffer
#define glVertexAttribIPointer ps1::gpu::gl::glVertexAttribIPointer
#define glVertexAttribDivisor ps1::gpu::gl::glVertexAttribDivisor
#define glDrawArraysInstanced ps1::gpu::gl::glDrawArraysInstanced
#define glBlendFuncSeparate ps1::gpu::gl::glBlendFuncSeparate
#define glBlendEquation ps1::gpu::gl::glBlendEquation
#define glUniform2i ps1::gpu::gl::glUniform2i

namespace ps1::gpu {
/// Resolve GL entry points for the current context.  Returns false (and
/// names the first missing function on stderr) if any could not be found.
bool loadGLFunctions();
} // namespace ps1::gpu

#else // !_WIN32
#include <GLES3/gl3.h>
namespace ps1::gpu {
inline bool loadGLFunctions() { return true; }
} // namespace ps1::gpu
#endif
