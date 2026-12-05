// Platform shims for the few POSIX facilities the runtime uses for diagnostics.
//
// On Linux/macOS this simply pulls in <execinfo.h>.  On Windows (MinGW or
// MSVC) it provides backtrace()/backtrace_symbols()/backtrace_symbols_fd()
// on top of CaptureStackBackTrace, so diagnostic paths that print a host
// stack keep compiling and still print raw return addresses.
#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define PS1_HAVE_POSIX_SIGNALS 0

inline int backtrace(void **buffer, int size) {
  if (size <= 0)
    return 0;
  return static_cast<int>(
      CaptureStackBackTrace(1, static_cast<DWORD>(size), buffer, nullptr));
}

// Returns a single malloc'd block (array of pointers followed by the strings),
// matching glibc's contract that the caller frees only the outer pointer.
inline char **backtrace_symbols(void *const *buffer, int size) {
  if (size <= 0)
    return nullptr;
  constexpr std::size_t kLen = 2 + sizeof(void *) * 2 + 1;
  char **out = static_cast<char **>(
      std::malloc(size * (sizeof(char *) + kLen)));
  if (!out)
    return nullptr;
  char *strings = reinterpret_cast<char *>(out + size);
  for (int i = 0; i < size; ++i) {
    out[i] = strings + i * kLen;
    std::snprintf(out[i], kLen, "%p", buffer[i]);
  }
  return out;
}

inline void backtrace_symbols_fd(void *const *buffer, int size, int /*fd*/) {
  for (int i = 0; i < size; ++i)
    std::fprintf(stderr, "  #%d %p\n", i, buffer[i]);
  std::fflush(stderr);
}

#else
#include <execinfo.h>
#define PS1_HAVE_POSIX_SIGNALS 1
#endif
