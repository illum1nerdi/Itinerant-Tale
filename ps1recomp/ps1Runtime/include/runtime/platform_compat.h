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

#elif defined(__ANDROID__) && __ANDROID_API__ < 33
// Bionic has <execinfo.h> only from API 33: the same three calls on top of
// the unwinder (raw return addresses, as on Windows).
#include <unwind.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#define PS1_HAVE_POSIX_SIGNALS 1

namespace ps1_android_bt {
struct BacktraceState {
  void **cur, **end;
  int skip;
};
inline _Unwind_Reason_Code backtraceStep(_Unwind_Context *ctx, void *arg) {
  auto *st = static_cast<BacktraceState *>(arg);
  const uintptr_t pc = _Unwind_GetIP(ctx);
  if (!pc)
    return _URC_NO_REASON;
  if (st->skip > 0) {
    --st->skip;
    return _URC_NO_REASON;
  }
  if (st->cur == st->end)
    return _URC_END_OF_STACK;
  *st->cur++ = reinterpret_cast<void *>(pc);
  return _URC_NO_REASON;
}
} // namespace ps1_android_bt

inline int backtrace(void **buffer, int size) {
  if (size <= 0)
    return 0;
  ps1_android_bt::BacktraceState st{buffer, buffer + size, 1};
  _Unwind_Backtrace(ps1_android_bt::backtraceStep, &st);
  return static_cast<int>(st.cur - buffer);
}

inline char **backtrace_symbols(void *const *buffer, int size) {
  if (size <= 0)
    return nullptr;
  constexpr std::size_t kLen = 2 + sizeof(void *) * 2 + 1;
  char **out = static_cast<char **>(std::malloc(size * (sizeof(char *) + kLen)));
  if (!out)
    return nullptr;
  char *strings = reinterpret_cast<char *>(out + size);
  for (int i = 0; i < size; ++i) {
    out[i] = strings + i * kLen;
    std::snprintf(out[i], kLen, "%p", buffer[i]);
  }
  return out;
}

inline void backtrace_symbols_fd(void *const *buffer, int size, int fd) {
  for (int i = 0; i < size; ++i)
    dprintf(fd, "  #%d %p\n", i, buffer[i]);
}

#else
#include <execinfo.h>
#define PS1_HAVE_POSIX_SIGNALS 1
#endif
