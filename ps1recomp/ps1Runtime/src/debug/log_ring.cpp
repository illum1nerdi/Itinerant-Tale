// In-RAM log, stdio capture and crash dump. See runtime/debug/log_ring.h.
//
// Why a pipe and not a wrapper around fmt::print: ~380 call sites print to
// stdout/stderr, plus printf in helpers and messages from SDL, Mesa or the C++
// runtime. Pointing file descriptors 1 and 2 at a pipe catches all of them,
// including whatever gets added later, with no per-call cost beyond the write
// the program already did. One pipe serves both streams so the ring keeps the
// real order of lines (the console and smoke.py already merge them).

#include <runtime/debug/log_ring.h>
#include <runtime/debug/bug_report.h>
#include <runtime/debug/crash_report.h>
#include <runtime/debug/log_level.h>
#include <runtime/debug/report_rings.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unwind.h>
#endif

namespace ps1::debug {

// --- LogRing ---------------------------------------------------------------

LogRing::LogRing(std::size_t capacity)
    : buf_(new char[std::max<std::size_t>(capacity, 1)]), cap_(std::max<std::size_t>(capacity, 1)) {
  lock_.clear();
}

void LogRing::lock() const {
  for (unsigned spins = 0; lock_.test_and_set(std::memory_order_acquire); ++spins) {
    if (spins > 64)
      std::this_thread::yield();
  }
}

void LogRing::append(const char *data, std::size_t len) {
  if (len == 0)
    return;
  lock();
  total_.fetch_add(len, std::memory_order_relaxed);
  if (len >= cap_) {
    std::memcpy(buf_.get(), data + (len - cap_), cap_);
    head_ = 0;
    filled_ = cap_;
  } else {
    const std::size_t first = std::min(len, cap_ - head_);
    std::memcpy(buf_.get() + head_, data, first);
    if (first < len)
      std::memcpy(buf_.get(), data + first, len - first);
    head_ = (head_ + len) % cap_;
    filled_ = std::min(cap_, filled_ + len);
  }
  unlock();
}

std::string LogRing::snapshot(std::size_t maxBytes) const {
  // Allocate outside the lock: a throwing resize must not leave it held.
  std::size_t want;
  lock();
  want = std::min(filled_, maxBytes);
  unlock();
  std::string out(want, '\0');
  lock();
  const std::size_t n = std::min(want, filled_);
  out.resize(n);
  const std::size_t start = (head_ + cap_ - n) % cap_;
  const std::size_t first = std::min(n, cap_ - start);
  std::memcpy(out.data(), buf_.get() + start, first);
  if (first < n)
    std::memcpy(out.data() + first, buf_.get(), n - first);
  // Something precedes the first byte (older or dropped); it starts a whole
  // line only if that preceding byte was a newline.
  bool cut = false;
  if (n < filled_)
    cut = buf_[(start + cap_ - 1) % cap_] != '\n';
  else
    cut = total_.load(std::memory_order_relaxed) > filled_;
  unlock();
  if (cut) // started mid-line: drop the partial first line
    if (const auto nl = out.find('\n'); nl != std::string::npos)
      out.erase(0, nl + 1);
  return out;
}

LogRing::Segments LogRing::segments() const {
  // No lock: this runs from a crash handler, where the lock holder may be the
  // thread that died. The content can be a few bytes torn; that is acceptable.
  Segments s;
  const std::size_t filled = filled_, head = head_;
  const std::size_t start = (head + cap_ - filled) % cap_;
  s.a = buf_.get() + start;
  s.na = std::min(filled, cap_ - start);
  s.b = buf_.get();
  s.nb = filled - s.na;
  const uint64_t total = total_.load(std::memory_order_relaxed);
  s.dropped = total > filled ? total - filled : 0;
  return s;
}

// --- capture state ---------------------------------------------------------

namespace {

LogRing *g_ring = nullptr;

struct Capture {
  int readFd = -1;
  int writeFd = -1;   // the pipe's write end, also installed as fds 1 and 2
  int origOut = -1;   // dup of the original stdout (-1: none)
  int origErr = -1;
  int forwardFd = -1; // where the pump copies to (-1: nowhere)
  std::thread *pump = nullptr;
  std::atomic<bool> pumpDone{false};
  std::atomic<bool> dumped{false};
  std::chrono::steady_clock::time_point started;
#if defined(_WIN32)
  wchar_t pathW[1024] = {};
  wchar_t prevW[1024] = {};
  wchar_t crashDirW[1024] = {};
#endif
  char path[1024] = {};
  char prev[1024] = {};
  char crashDir[1024] = {};
};
Capture *g_cap = nullptr;

#if defined(_WIN32)
bool fdUsable(int fd) {
  if (fd < 0)
    return false;
  const intptr_t h = _get_osfhandle(fd);
  if (h == -1 || h == -2 || h == 0)
    return false;
  return GetFileType(reinterpret_cast<HANDLE>(h)) != FILE_TYPE_UNKNOWN;
}
#else
bool fdUsable(int fd) { return fd >= 0 && fcntl(fd, F_GETFD) != -1; }
#endif

int sysDup(int fd) {
#if defined(_WIN32)
  return _dup(fd);
#else
  return dup(fd);
#endif
}
int sysDup2(int from, int to) {
#if defined(_WIN32)
  return _dup2(from, to);
#else
  return dup2(from, to);
#endif
}
void sysClose(int fd) {
#if defined(_WIN32)
  _close(fd);
#else
  close(fd);
#endif
}
long sysRead(int fd, void *b, unsigned n) {
#if defined(_WIN32)
  return _read(fd, b, n);
#else
  return static_cast<long>(read(fd, b, n));
#endif
}
long sysWrite(int fd, const void *b, unsigned n) {
#if defined(_WIN32)
  return _write(fd, b, n);
#else
  return static_cast<long>(write(fd, b, n));
#endif
}

std::atomic<bool> g_capturing{false};

void forwardBytes(const std::string &s) {
  if (g_cap->forwardFd < 0 || s.empty())
    return;
  const char *p = s.data();
  long left = static_cast<long>(s.size());
  while (left > 0) {
    const long w = sysWrite(g_cap->forwardFd, p, static_cast<unsigned>(std::min<long>(left, 1 << 20)));
    if (w <= 0) { // the reader went away: stop forwarding, keep logging
      g_cap->forwardFd = -1;
      return;
    }
    p += w;
    left -= w;
  }
}

// One whole line (no '\n'): its level comes from the marker PS1_LOG puts in
// front, or from classifyLine for the older plain prints. The ring and the
// console each keep it or not by their own threshold.
void routeLine(std::string_view line, const ps1::log::Filter &f, std::string &ringOut,
               std::string &conOut) {
  ps1::log::Level lv = ps1::log::Info;
  std::string clean;
  // A marker normally opens the line; another thread's write can split a line
  // so one lands mid-line. Strip every marker, level from the first.
  bool marked = false;
  if (line.find(ps1::log::kMarker) != std::string_view::npos) {
    for (std::size_t i = 0; i < line.size(); ++i) {
      if (line[i] == ps1::log::kMarker && i + 1 < line.size() && line[i + 1] >= '0' &&
          line[i + 1] <= '4') {
        if (!marked)
          lv = static_cast<ps1::log::Level>(line[i + 1] - '0');
        marked = true;
        ++i;
      } else {
        clean.push_back(line[i]);
      }
    }
    line = clean;
  }
  if (!marked)
    lv = ps1::log::classifyLine(line);
  ps1::debug::noteLogLine(line, static_cast<int>(lv)); // the events ring, whatever the ring keeps
  const std::string tag = ps1::log::tagOf(line);
  if (f.allowsRing(lv, tag)) {
    ringOut.append(line);
    ringOut.push_back('\n');
  }
  if (f.allowsConsole(lv, tag)) {
    conOut.append(line);
    conOut.push_back('\n');
  }
}

void pumpMain() {
  static char buf[1 << 16];
  std::string carry, ringOut, conOut;
  for (;;) {
    const long n = sysRead(g_cap->readFd, buf, sizeof buf);
    if (n <= 0)
      break;
    carry.append(buf, static_cast<std::size_t>(n));
    const ps1::log::Filter &f = ps1::log::filter();
    ringOut.clear();
    conOut.clear();
    std::size_t pos = 0;
    for (std::size_t nl; (nl = carry.find('\n', pos)) != std::string::npos; pos = nl + 1)
      routeLine(std::string_view(carry).substr(pos, nl - pos), f, ringOut, conOut);
    carry.erase(0, pos);
    if (carry.size() > (1u << 20)) { // no newline for ages: treat as one line
      routeLine(carry, f, ringOut, conOut);
      carry.clear();
    }
    g_ring->append(ringOut);
    forwardBytes(conOut);
  }
  if (!carry.empty()) { // last line without a newline
    ringOut.clear();
    conOut.clear();
    routeLine(carry, ps1::log::filter(), ringOut, conOut);
    if (!ringOut.empty() && ringOut.back() == '\n')
      ringOut.pop_back();
    if (!conOut.empty() && conOut.back() == '\n')
      conOut.pop_back();
    g_ring->append(ringOut);
    forwardBytes(conOut);
  }
  g_cap->pumpDone.store(true, std::memory_order_release);
}

// --- the dump (no allocation, no locks: also runs from crash handlers) -----

#if defined(_WIN32)
struct OutFile {
  HANDLE h = INVALID_HANDLE_VALUE;
  bool open() {
    MoveFileExW(g_cap->pathW, g_cap->prevW, MOVEFILE_REPLACE_EXISTING);
    h = CreateFileW(g_cap->pathW, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    return h != INVALID_HANDLE_VALUE;
  }
  void write(const char *p, std::size_t n) {
    while (n > 0) {
      DWORD got = 0;
      const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(n, 1u << 20));
      if (!WriteFile(h, p, chunk, &got, nullptr) || got == 0)
        return;
      p += got;
      n -= got;
    }
  }
  void close() {
    if (h != INVALID_HANDLE_VALUE)
      CloseHandle(h);
  }
};
#else
struct OutFile {
  int fd = -1;
  bool open() {
    rename(g_cap->path, g_cap->prev);
    fd = ::open(g_cap->path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    return fd >= 0;
  }
  void write(const char *p, std::size_t n) {
    while (n > 0) {
      const ssize_t w = ::write(fd, p, n);
      if (w <= 0)
        return;
      p += w;
      n -= static_cast<std::size_t>(w);
    }
  }
  void close() {
    if (fd >= 0)
      ::close(fd);
  }
};
#endif

/// Writes the ring, then `tail` (a crash line), to last_played.log.
bool writeDump(const char *reason, const char *tail) {
  if (!g_cap || !g_ring || !g_cap->path[0])
    return false;
  OutFile f;
  if (!f.open())
    return false;
  const auto up = std::chrono::duration_cast<std::chrono::seconds>(
                      std::chrono::steady_clock::now() - g_cap->started)
                      .count();
  const LogRing::Segments s = g_ring->segments();
  char head[256];
  const int hn = std::snprintf(head, sizeof head,
                               "=== last played log | %s | unix_time=%lld uptime=%llds | logged=%llu "
                               "bytes, %llu older bytes dropped ===\n",
                               reason, static_cast<long long>(std::time(nullptr)),
                               static_cast<long long>(up),
                               static_cast<unsigned long long>(g_ring->totalBytes()),
                               static_cast<unsigned long long>(s.dropped));
  f.write(head, hn > 0 ? static_cast<std::size_t>(std::min<int>(hn, sizeof head - 1)) : 0);
  const char *a = s.a;
  std::size_t na = s.na;
  const char *b = s.b;
  std::size_t nb = s.nb;
  if (s.dropped > 0) { // skip the partial first line
    const void *nl = std::memchr(a, '\n', na);
    if (nl) {
      const std::size_t skip = static_cast<std::size_t>(static_cast<const char *>(nl) - a) + 1;
      a += skip;
      na -= skip;
    } else {
      const void *nl2 = std::memchr(b, '\n', nb);
      const std::size_t skip =
          nl2 ? static_cast<std::size_t>(static_cast<const char *>(nl2) - b) + 1 : nb;
      a = b + skip;
      na = nb - skip;
      nb = 0;
    }
  }
  f.write(a, na);
  f.write(b, nb);
  if (tail && *tail)
    f.write(tail, std::strlen(tail));
  f.close();
  return true;
}

void echoToConsole(const char *line) {
  if (!g_cap)
    return;
  const int fd = g_cap->origErr >= 0 ? g_cap->origErr : g_cap->origOut;
  if (fd >= 0)
    sysWrite(fd, line, static_cast<unsigned>(std::strlen(line)));
}

void drainPause() {
  // Lets the pump move what is still in the pipe into the ring.
#if defined(_WIN32)
  Sleep(120);
#else
  struct timespec ts = {0, 120 * 1000 * 1000};
  nanosleep(&ts, nullptr);
#endif
}

unsigned long threadId() {
#if defined(_WIN32)
  return GetCurrentThreadId();
#else
  return static_cast<unsigned long>((uintptr_t)pthread_self());
#endif
}

// --- Crash call stack --------------------------------------------------------
// One extra line in the crash log: "[CRASH] build <commit> <platform> stack:
// +OFF +OFF ?ADDR ...". +OFF is an offset into our own executable (so it
// survives ASLR and can be looked up in that build's symbol map,
// tools/symbolize.py --map); ?ADDR is a frame in another module. Taken in the
// handler with fixed buffers only.

uintptr_t g_exeLo = 0, g_exeHi = 0, g_exeBase = 0;

void initExeRange() {
#if defined(_WIN32)
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  g_exeBase = g_exeLo = base;
  g_exeHi = base + nt->OptionalHeader.SizeOfImage;
#else
  dl_iterate_phdr(
      [](struct dl_phdr_info *info, size_t, void *) -> int {
        // The first entry is the main program.
        uintptr_t lo = UINTPTR_MAX, hi = 0;
        for (int i = 0; i < info->dlpi_phnum; ++i) {
          const auto &ph = info->dlpi_phdr[i];
          if (ph.p_type != PT_LOAD)
            continue;
          const uintptr_t a = info->dlpi_addr + ph.p_vaddr;
          lo = std::min(lo, a);
          hi = std::max<uintptr_t>(hi, a + ph.p_memsz);
        }
        g_exeBase = info->dlpi_addr;
        g_exeLo = lo == UINTPTR_MAX ? 0 : lo;
        g_exeHi = hi;
        return 1;
      },
      nullptr);
#endif
}

#if !defined(_WIN32)
struct UnwindState {
  uintptr_t *pcs;
  int n, cap;
};
_Unwind_Reason_Code unwindStep(struct _Unwind_Context *ctx, void *arg) {
  auto *st = static_cast<UnwindState *>(arg);
  const uintptr_t pc = _Unwind_GetIP(ctx);
  if (pc == 0 || st->n >= st->cap)
    return _URC_END_OF_STACK;
  st->pcs[st->n++] = pc;
  return _URC_NO_REASON;
}
#endif

/// Up to `cap` return addresses of the calling thread, innermost first.
/// `ctxArg` (Windows): the faulting thread's CONTEXT, so the walk starts at
/// the crash rather than in the handler.
int captureStack(uintptr_t *pcs, int cap, void *ctxArg) {
  int n = 0;
#if defined(_WIN32)
#if defined(_M_X64) || defined(__x86_64__)
  if (ctxArg) {
    CONTEXT c = *static_cast<const CONTEXT *>(ctxArg);
    const NT_TIB *tib = reinterpret_cast<const NT_TIB *>(NtCurrentTeb());
    const auto lo = reinterpret_cast<DWORD64>(tib->StackLimit);
    const auto hi = reinterpret_cast<DWORD64>(tib->StackBase);
    for (; n < cap && c.Rip; ++n) {
      pcs[n] = static_cast<uintptr_t>(c.Rip);
      if (c.Rsp < lo || c.Rsp + 8 > hi || (c.Rsp & 7))
        return n + 1;
      DWORD64 imageBase = 0;
      PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
      if (!fn) { // leaf: the return address is at [rsp]
        c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp);
        c.Rsp += 8;
        continue;
      }
      void *handlerData = nullptr;
      DWORD64 establisher = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData, &establisher,
                       nullptr);
    }
    return n;
  }
#endif
  void *raw[64];
  n = RtlCaptureStackBackTrace(1, static_cast<DWORD>(std::min(cap, 64)), raw, nullptr);
  for (int i = 0; i < n; ++i)
    pcs[i] = reinterpret_cast<uintptr_t>(raw[i]);
#else
  (void)ctxArg;
  UnwindState st{pcs, 0, cap};
  _Unwind_Backtrace(unwindStep, &st);
  n = st.n;
#endif
  return n;
}

/// Appends "[CRASH] build ... stack: ..." to `out` (NUL-terminated, never
/// past `cap`). `fromSignal` (POSIX signal handlers): the walk starts in the
/// handler, so the frames up to the kernel's signal trampoline (the first one
/// outside our exe, within the first few) are dropped; the crash site follows.
void appendStackLine(char *out, std::size_t cap, void *ctxArg, bool fromSignal = false) {
  uintptr_t raw[56];
  const int got = captureStack(raw, 56, ctxArg);
  const uintptr_t *pcs = raw;
  int n = got;
  if (fromSignal) {
    for (int i = 0; i < got && i < 6; ++i) {
      if (!(g_exeHi && raw[i] >= g_exeLo && raw[i] < g_exeHi)) {
        pcs = raw + i + 1;
        n = got - i - 1;
        break;
      }
    }
  }
  n = std::min(n, 48);
  std::size_t len = std::strlen(out);
  auto advance = [&](int w) {
    if (w > 0)
      len = std::min(cap - 1, len + static_cast<std::size_t>(w));
  };
  if (len + 1 < cap)
    advance(std::snprintf(out + len, cap - len, "%s build %s %s stack:", kCrashStackTag,
                          buildGitHash(), crashPlatformName()));
  for (int i = 0; i < n && len + 1 < cap; ++i) {
    const uintptr_t pc = pcs[i];
    const bool ours = g_exeHi && pc >= g_exeLo && pc < g_exeHi;
    advance(std::snprintf(out + len, cap - len, ours ? " +%llX" : " ?%llX",
                          static_cast<unsigned long long>(ours ? pc - g_exeBase : pc)));
  }
  if (len + 1 < cap)
    advance(std::snprintf(out + len, cap - len, "\n"));
  else
    out[cap - 2] = '\n'; // full: still end the line
}

/// Crash path: writes the state ring and the events ring next to the crash log
/// as crash_<stamp>.state.csv, .events.log and .inputs.txt (no allocation;
/// plain text, no game data). `base` is the path without extension.
#if defined(_WIN32)
void crashSinkWrite(void *ctx, const char *p, std::size_t n) {
  const HANDLE h = static_cast<HANDLE>(ctx);
  while (n > 0) {
    DWORD got = 0;
    if (!WriteFile(h, p, static_cast<DWORD>(std::min<std::size_t>(n, 1u << 20)), &got, nullptr) ||
        got == 0)
      return;
    p += got;
    n -= got;
  }
}
void writeCrashRings(const wchar_t *base) {
  wchar_t path[1200];
  for (int which = 0; which < 3; ++which) {
    if (_snwprintf(path, 1200, which == 2 ? L"%ls.inputs.txt" : which ? L"%ls.events.log" : L"%ls.state.csv", base) <= 0)
      return;
    path[1199] = 0;
    const HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      continue;
    if (which == 2)
      ps1::debug::dumpInputsRaw(crashSinkWrite, h);
    else if (which)
      ps1::debug::eventRing() ? ps1::debug::eventRing()->dumpRaw(crashSinkWrite, h) : void();
    else
      ps1::debug::dumpStateRaw(crashSinkWrite, h);
    CloseHandle(h);
  }
}
#else
void crashSinkWrite(void *ctx, const char *p, std::size_t n) {
  const int fd = static_cast<int>(reinterpret_cast<intptr_t>(ctx));
  while (n > 0) {
    const ssize_t w = ::write(fd, p, n);
    if (w <= 0)
      return;
    p += w;
    n -= static_cast<std::size_t>(w);
  }
}
void writeCrashRings(const char *base) {
  char path[1200];
  for (int which = 0; which < 3; ++which) {
    if (std::snprintf(path, sizeof path, which == 2 ? "%s.inputs.txt" : which ? "%s.events.log" : "%s.state.csv", base) <= 0)
      return;
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0)
      continue;
    void *ctx = reinterpret_cast<void *>(static_cast<intptr_t>(fd));
    if (which == 2)
      ps1::debug::dumpInputsRaw(crashSinkWrite, ctx);
    else if (which)
      ps1::debug::eventRing() ? ps1::debug::eventRing()->dumpRaw(crashSinkWrite, ctx) : void();
    else
      ps1::debug::dumpStateRaw(crashSinkWrite, ctx);
    ::close(fd);
  }
}
#endif

/// Keeps every crash: copies the just-written last_played.log to
/// crashes/crash_YYYYMMDD-HHMMSS.log beside it (no allocation).
void keepCrashCopy() {
  if (!g_cap || !g_cap->crashDir[0])
    return;
#if defined(_WIN32)
  SYSTEMTIME t;
  GetLocalTime(&t);
  CreateDirectoryW(g_cap->crashDirW, nullptr);
  wchar_t dst[1100];
  const int n = _snwprintf(dst, 1100, L"%ls\\crash_%04u%02u%02u-%02u%02u%02u.log",
                           g_cap->crashDirW, t.wYear, t.wMonth, t.wDay, t.wHour,
                           t.wMinute, t.wSecond);
  if (n <= 0 || n >= 1100)
    return;
  dst[1099] = 0;
  if (CopyFileW(g_cap->pathW, dst, TRUE)) {
    char msg[1300];
    std::snprintf(msg, sizeof msg, "[log] crash log kept as %ls\n", dst);
    echoToConsole(msg);
  }
  // After the log copy: the older artifact must not depend on this one.
  {
    wchar_t base[1100];
    wcsncpy(base, dst, 1099);
    base[1099] = 0;
    if (wchar_t *dot = wcsrchr(base, L'.'))
      *dot = 0;
    writeCrashRings(base);
  }
#else
  const std::time_t now = std::time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  ::mkdir(g_cap->crashDir, 0755);
  char dst[1100];
  const int n = std::snprintf(dst, sizeof dst, "%s/crash_%04d%02d%02d-%02d%02d%02d.log",
                              g_cap->crashDir, tmv.tm_year + 1900, tmv.tm_mon + 1,
                              tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  if (n <= 0 || n >= static_cast<int>(sizeof dst))
    return;
  struct RingsAfter { // runs after the log copy, on every exit path
    const char *dst;
    int n;
    ~RingsAfter() {
      char base[1100];
      std::memcpy(base, dst, static_cast<std::size_t>(n) + 1);
      if (char *dot = std::strrchr(base, '.'))
        *dot = 0;
      writeCrashRings(base);
    }
  } ringsAfter{dst, n};
  const int in = ::open(g_cap->path, O_RDONLY);
  if (in < 0)
    return;
  const int out = ::open(dst, O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (out >= 0) {
    char buf[65536];
    ssize_t r;
    while ((r = ::read(in, buf, sizeof buf)) > 0) {
      const char *q = buf;
      while (r > 0) {
        const ssize_t w = ::write(out, q, static_cast<std::size_t>(r));
        if (w <= 0) {
          r = 0;
          break;
        }
        q += w;
        r -= w;
      }
    }
    ::close(out);
  }
  ::close(in);
#endif
}

/// Common crash exit: dump once, then the process dies the way it was going to.
void crashDump(const char *reason, const char *line) {
  if (!g_cap || g_cap->dumped.exchange(true))
    return;
  drainPause();
  echoToConsole(line);
  const bool ok = writeDump(reason, line);
  if (ok) {
    char msg[1200];
    std::snprintf(msg, sizeof msg, "[log] crash log written to %s\n", g_cap->path);
    echoToConsole(msg);
    keepCrashCopy();
  }
}

[[noreturn]] void dieNow(int code) {
#if defined(_WIN32)
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
  std::_Exit(code);
}

#if defined(_WIN32)
LONG WINAPI unhandledFilter(EXCEPTION_POINTERS *ep) {
  char line[1536];
  const EXCEPTION_RECORD *r = ep ? ep->ExceptionRecord : nullptr;
  const unsigned long code = r ? r->ExceptionCode : 0;
  void *at = r ? r->ExceptionAddress : nullptr;
  unsigned long long info1 = 0;
  if (r && r->NumberParameters >= 2)
    info1 = r->ExceptionInformation[1]; // access violation: the address touched
  const char *what = code == 0xC0000005 ? " (access violation)"
                     : (code == 0xE06D7363 || code == 0x20474343) ? " (uncaught C++ exception)"
                                                                  : "";
  std::snprintf(line, sizeof line,
                "[CRASH] unhandled exception 0x%08lX%s at %p (address touched %p) on thread %lu\n",
                code, what, at, reinterpret_cast<void *>(static_cast<uintptr_t>(info1)), threadId());
  appendStackLine(line, sizeof line, ep ? ep->ContextRecord : nullptr);
  crashDump("crash: unhandled exception", line);
  dieNow(static_cast<int>(code ? code : 3));
}

BOOL WINAPI consoleCtrl(DWORD type) {
  if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT) {
    char line[96];
    std::snprintf(line, sizeof line, "[CRASH] console closed (event %lu)\n",
                  static_cast<unsigned long>(type));
    if (g_cap && !g_cap->dumped.exchange(true)) {
      drainPause();
      writeDump("console closed", line);
    }
  }
  return FALSE; // default handling: the process ends
}
#else
void fatalSignal(int sig) {
  char line[1536];
  std::snprintf(line, sizeof line, "[CRASH] fatal signal %d (%s) on thread %lu\n", sig,
                sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS ? "bus error"
                : sig == SIGFPE ? "arithmetic error" : sig == SIGILL ? "illegal instruction" : "?",
                threadId());
  appendStackLine(line, sizeof line, nullptr, true);
  crashDump("crash: signal", line);
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}
#endif

void terminateHandler() {
  char line[2048];
  const char *what = "(no active exception)";
  std::string held;
  try {
    if (auto ep = std::current_exception())
      std::rethrow_exception(ep);
  } catch (const std::exception &e) {
    held = e.what();
    what = held.c_str();
  } catch (...) {
    what = "(non-standard exception)";
  }
  std::snprintf(line, sizeof line, "[CRASH] std::terminate: %.400s (thread %lu)\n", what, threadId());
  appendStackLine(line, sizeof line, nullptr);
  crashDump("crash: std::terminate", line);
#if defined(_WIN32)
  dieNow(3);
#else
  std::signal(SIGABRT, SIG_DFL);
  std::abort();
#endif
}

void abortSignal(int) {
  char line[1536];
  std::snprintf(line, sizeof line, "[CRASH] abort() on thread %lu\n", threadId());
#if defined(_WIN32)
  appendStackLine(line, sizeof line, nullptr);
#else
  appendStackLine(line, sizeof line, nullptr, true);
#endif
  crashDump("crash: abort", line);
  dieNow(3);
}

void setPaths(const std::string &dir) {
  if (!g_cap)
    return;
  namespace fs = std::filesystem;
  fs::path d = dir.empty() ? fs::path(".") : fs::path(dir);
  std::error_code ec;
  fs::path abs = fs::absolute(d, ec);
  if (ec)
    abs = d;
  const fs::path cur = abs / "last_played.log";
  const fs::path prev = abs / "last_played.prev.log";
  const fs::path crashes = abs / "crashes";
  const std::string c = cur.string(), p = prev.string();
  if (c.size() >= sizeof g_cap->path || p.size() >= sizeof g_cap->prev)
    return; // absurdly long: keep the old path
#if defined(_WIN32)
  const std::wstring cw = cur.wstring(), pw = prev.wstring();
  if (cw.size() >= 1024 || pw.size() >= 1024)
    return;
  std::wmemcpy(g_cap->pathW, cw.c_str(), cw.size() + 1);
  std::wmemcpy(g_cap->prevW, pw.c_str(), pw.size() + 1);
  if (const std::wstring xw = crashes.wstring(); xw.size() < 1024)
    std::wmemcpy(g_cap->crashDirW, xw.c_str(), xw.size() + 1);
#endif
  std::memcpy(g_cap->path, c.c_str(), c.size() + 1);
  std::memcpy(g_cap->prev, p.c_str(), p.size() + 1);
  if (const std::string x = crashes.string(); x.size() < sizeof g_cap->crashDir)
    std::memcpy(g_cap->crashDir, x.c_str(), x.size() + 1);
}

void atExitHook() { finishLogCapture("game quit"); }

} // namespace

LogRing *logRing() { return g_ring; }

std::string lastPlayedPath() { return g_cap ? std::string(g_cap->path) : std::string(); }

void setLastPlayedDir(const std::string &dir) { setPaths(dir); }

bool startLogCapture(const LogCaptureOptions &opts) {
  if (g_cap)
    return true;
  std::size_t bytes = opts.ringBytes;
  if (const char *e = std::getenv("PS1_LOG_RAM_MB"); e && *e) {
    const long mb = std::strtol(e, nullptr, 10);
    if (mb >= 1 && mb <= 1024)
      bytes = static_cast<std::size_t>(mb) << 20;
  }

  int fds[2];
#if defined(_WIN32)
  if (_pipe(fds, 1 << 18, _O_BINARY | _O_NOINHERIT) != 0)
    return false;
#else
  if (pipe(fds) != 0)
    return false;
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  std::signal(SIGPIPE, SIG_IGN);
#endif

  auto *cap = new Capture;
  cap->readFd = fds[0];
  cap->writeFd = fds[1];
  cap->started = std::chrono::steady_clock::now();
  // Nothing stdio holds back: lines reach the pipe as they are printed.
  std::fflush(stdout);
  std::fflush(stderr);
  if (fdUsable(1))
    cap->origOut = sysDup(1);
  if (fdUsable(2))
    cap->origErr = sysDup(2);
  if (opts.forward)
    cap->forwardFd = cap->origOut >= 0 ? cap->origOut : cap->origErr;

  // A GUI-subsystem process on Windows has no stdout: give the FILEs a sink so
  // the dup2 below has a descriptor to replace.
#if defined(_WIN32)
  if (!fdUsable(1))
    (void)std::freopen("NUL", "w", stdout);
  if (!fdUsable(2))
    (void)std::freopen("NUL", "w", stderr);
#endif
  ps1::debug::initReportRings();
  initExeRange();
  {
    uintptr_t warm[2]; // loads the unwinder now, not first in a signal handler
    (void)captureStack(warm, 2, nullptr);
  }
  g_ring = new LogRing(bytes);
  g_cap = cap;
  setPaths(opts.dir);
  if (sysDup2(cap->writeFd, 1) < 0 || sysDup2(cap->writeFd, 2) < 0) {
    // Could not take over: leave things as they were.
    if (cap->origOut >= 0)
      sysDup2(cap->origOut, 1);
    if (cap->origErr >= 0)
      sysDup2(cap->origErr, 2);
    g_cap = nullptr;
    g_ring = nullptr; // so readLogTail falls back to the file/console
    sysClose(cap->readFd);
    sysClose(cap->writeFd);
    return false;
  }
  {
    std::string err;
    if (!ps1::log::configureFromEnv(&err))
      std::fprintf(stderr, "[log] PS1_LOG_LEVEL: %s (using what parsed)\n", err.c_str());
  }
  g_capturing.store(true, std::memory_order_release);
  cap->pump = new std::thread(pumpMain);

  std::set_terminate(terminateHandler);
#if defined(_WIN32)
  SetUnhandledExceptionFilter(unhandledFilter);
  SetConsoleCtrlHandler(consoleCtrl, TRUE);
  std::signal(SIGABRT, abortSignal);
#else
  for (int sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL})
    std::signal(sig, fatalSignal);
  std::signal(SIGABRT, abortSignal);
#endif
  std::atexit(atExitHook);
  return true;
}

void finishLogCapture(const char *reason) {
  if (!g_cap || g_cap->dumped.exchange(true))
    return;
  g_capturing.store(false, std::memory_order_release);
  std::fflush(stdout);
  std::fflush(stderr);
  // Put the real stdout/stderr back (or a null sink), close the pipe's write
  // end so the pump sees end-of-file after the last byte.
#if defined(_WIN32)
  const char *nullDev = "NUL";
#else
  const char *nullDev = "/dev/null";
#endif
  auto restore = [&](int orig, int target) {
    if (orig >= 0) {
      sysDup2(orig, target);
    } else if (std::FILE *f = std::fopen(nullDev, "w")) {
      sysDup2(
#if defined(_WIN32)
          _fileno(f),
#else
          fileno(f),
#endif
          target);
    }
  };
  restore(g_cap->origOut, 1);
  restore(g_cap->origErr, 2);
  sysClose(g_cap->writeFd);
  g_cap->writeFd = -1;
  for (int i = 0; i < 300 && !g_cap->pumpDone.load(std::memory_order_acquire); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  if (g_cap->pumpDone.load(std::memory_order_acquire) && g_cap->pump->joinable())
    g_cap->pump->join();
  else if (g_cap->pump->joinable())
    g_cap->pump->detach(); // stuck writing to a stalled console: leave it
  const bool ok = writeDump(reason ? reason : "quit", nullptr);
  std::fprintf(stdout, "[log] %llu bytes logged this run; %s %s\n",
               static_cast<unsigned long long>(g_ring->totalBytes()),
               ok ? "last played log written to" : "could not write", g_cap->path);
  std::fflush(stdout);
}

void crashForTest(const char *kind) {
  const std::string k = kind ? kind : "segv";
  std::fprintf(stderr, "[test] PS1_TEST_CRASH: crashing on purpose (%s)\n", k.c_str());
  std::fflush(stderr);
  if (k == "terminate")
    std::terminate();
  if (k == "abort")
    std::abort();
  if (k == "thread") {
    std::thread([] { throw std::runtime_error("test crash on a worker thread"); }).join();
  }
  volatile int *p = nullptr;
  *p = 1;
  std::abort();
}

} // namespace ps1::debug

namespace ps1::log {
void emit(Level level, std::string_view line) {
  if (debug::g_capturing.load(std::memory_order_acquire)) {
    // One write, so lines from other threads don't split it.
    std::string s;
    s.reserve(line.size() + 3);
    s.push_back(kMarker);
    s.push_back(static_cast<char>('0' + level));
    s.append(line);
    s.push_back('\n');
    std::fflush(stderr);
    debug::sysWrite(2, s.data(), static_cast<unsigned>(s.size())); // one write: not split
    return;
  }
  if (filter().allowsConsole(level, tagOf(line))) {
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fputc('\n', stderr);
  }
}
} // namespace ps1::log

namespace ps1::debug {
bool logEnvEnabled(const char *name) {
  const char *e = std::getenv(name);
  return e && *e && std::strcmp(e, "0") != 0;
}

} // namespace ps1::debug
