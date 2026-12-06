#pragma once

// ps1Runtime -- the in-RAM log (docs/notes/logging.md).
//
// Nothing the runtime prints touches the disk while the game plays (flash
// wear on handhelds). Every line goes to a ring in RAM; the ring is written to
// last_played.log once, when the game quits or crashes. Bug reports take their
// log tail from the same ring.
//
// LogRing is the plain data structure (unit tested). The capture below it
// redirects stdout and stderr into a pipe at the file-descriptor level, so
// every fmt::print / printf / library message lands in the ring without
// editing the call sites; a pump thread copies the pipe into the ring and on
// to the console (or the file smoke.py gave us) exactly as before.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace ps1::debug {

/// A byte ring that keeps the newest `capacity` bytes. Thread safe: append()
/// and snapshot() take a tiny spin lock, held only for a memcpy.
class LogRing {
public:
  explicit LogRing(std::size_t capacity);
  std::size_t capacity() const { return cap_; }
  /// Bytes ever appended (not capped), so a reader can tell how much was lost.
  uint64_t totalBytes() const { return total_.load(std::memory_order_relaxed); }
  void append(const char *data, std::size_t len);
  void append(const std::string &s) { append(s.data(), s.size()); }
  /// The newest min(maxBytes, size) bytes, oldest first. When that cuts a line
  /// in two, the partial first line is dropped.
  std::string snapshot(std::size_t maxBytes = SIZE_MAX) const;
  /// The content as up to two segments (oldest first), pointing into the
  /// ring, without allocating or locking. For the crash path, where the lock
  /// holder may be the thread that died: a few bytes can be torn, and that
  /// beats no log.
  struct Segments {
    const char *a = nullptr;
    std::size_t na = 0;
    const char *b = nullptr;
    std::size_t nb = 0;
    uint64_t dropped = 0; // bytes that fell off the front
  };
  Segments segments() const;

private:
  void lock() const;
  void unlock() const { lock_.clear(std::memory_order_release); }

  std::unique_ptr<char[]> buf_;
  std::size_t cap_;
  std::size_t head_ = 0;   // next write position
  std::size_t filled_ = 0; // valid bytes (<= cap_)
  std::atomic<uint64_t> total_{0};
  mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

/// The process-wide ring, or nullptr before startLogCapture().
LogRing *logRing();

struct LogCaptureOptions {
  /// 50 MB. The buffer is allocated but never written up front, so the OS
  /// commits pages only as the log grows into them (start-up pays nothing).
  std::size_t ringBytes = 50u << 20;
  /// Where last_played.log goes (the folder holding the saves). Can be set
  /// later with setLastPlayedDir().
  std::string dir;
  /// Pass stdout/stderr output on to the original console/file/pipe.
  bool forward = true;
};

/// Redirects stdout and stderr into the ring (see above), installs the crash
/// handlers and the exit hook. Call first thing in main(). `PS1_LOG_RAM_MB`
/// overrides the ring size. Returns false (nothing changed) if the pipe could
/// not be made; logging then works as before and nothing is kept.
bool startLogCapture(const LogCaptureOptions &opts);
/// Where last_played.log is written; takes effect at once, also for a crash.
void setLastPlayedDir(const std::string &dir);
/// Writes the ring to last_played.log (the old one becomes
/// last_played.prev.log). Once per process; later calls do nothing. Gives the
/// pump a moment to drain the pipe first. `reason` goes in the header.
void finishLogCapture(const char *reason);
/// Path last_played.log will be written to ("" before startLogCapture).
std::string lastPlayedPath();

/// Test trigger (env PS1_TEST_CRASH=<vblank>[:kind]; kind "quit" quits cleanly): crashes the process on purpose, `kind` = "segv", "terminate",
/// "abort" or "thread" (an uncaught exception on a worker thread).
[[noreturn]] void crashForTest(const char *kind);

/// Whether a per-event debug log is switched on (env var `name` set to
/// anything but "" or "0"). Cached by the caller in a static.
bool logEnvEnabled(const char *name);

} // namespace ps1::debug
