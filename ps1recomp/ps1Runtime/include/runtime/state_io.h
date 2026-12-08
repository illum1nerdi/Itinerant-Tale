#pragma once
/**
 * @file state_io.h
 * @brief Byte streams for save states (runtime/save_state.h).
 *
 * Every subsystem that keeps state across a VBlank writes it with a
 * `state::Writer` and reads it back with a `state::Reader`, in the same order.
 * A subsystem's block is a tagged section (`begin`/`end`): its length is
 * stored, so a reader that consumes a different number of bytes (a field
 * added on one side only) fails with the section's name instead of reading
 * the rest of the file shifted.
 *
 * The usual shape in a class is one template visiting every field, used for
 * both directions:
 *
 *     template <class Ar> void stateIo(Ar &a) { a.io(x_); a.io(vec_); ... }
 *     void saveState(state::Writer &w) const { const_cast<T *>(this)->stateIo(w); }
 *     void loadState(state::Reader &r) { stateIo(r); }
 *
 * `io` takes trivially copyable values (ints, enums, PODs, arrays of them),
 * `std::atomic<T>`, `std::vector<T>`, `std::deque<T>` and `std::string`.
 * Fixed-layout data only: never pointers or host handles.
 */

#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <type_traits>
#include <vector>

namespace ps1::state {

class Writer {
public:
  static constexpr bool kLoading = false;

  void bytes(const void *p, size_t n) {
    const auto *b = static_cast<const uint8_t *>(p);
    buf_.insert(buf_.end(), b, b + n);
  }
  template <typename T> void io(const T &v) {
    static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>,
                  "save states hold plain data only");
    bytes(&v, sizeof(T));
  }
  template <typename T> void io(const std::atomic<T> &v) { io(v.load(std::memory_order_relaxed)); }
  template <typename T> void io(const std::vector<T> &v) {
    io(static_cast<uint32_t>(v.size()));
    if constexpr (std::is_trivially_copyable_v<T>) {
      if (!v.empty())
        bytes(v.data(), v.size() * sizeof(T));
    } else {
      for (const T &e : v)
        io(e);
    }
  }
  template <typename T> void io(const std::deque<T> &v) {
    io(static_cast<uint32_t>(v.size()));
    for (const T &e : v)
      io(e);
  }
  void io(const std::string &s) {
    io(static_cast<uint32_t>(s.size()));
    bytes(s.data(), s.size());
  }
  // Raw block of `n` bytes (RAM, VRAM...).
  void block(const void *p, size_t n) { bytes(p, n); }

  // A tagged section (4 characters); sections may nest.
  void begin(const char (&tag)[5]) {
    bytes(tag, 4);
    open_.push_back(buf_.size());
    io(uint32_t{0}); // length, patched by end()
  }
  void end() {
    const size_t at = open_.back();
    open_.pop_back();
    const uint32_t len = static_cast<uint32_t>(buf_.size() - at - 4);
    std::memcpy(buf_.data() + at, &len, 4);
  }

  const std::vector<uint8_t> &data() const { return buf_; }
  std::vector<uint8_t> &data() { return buf_; }

private:
  std::vector<uint8_t> buf_;
  std::vector<size_t> open_;
};

class Reader {
public:
  static constexpr bool kLoading = true;

  Reader(const uint8_t *p, size_t n) : p_(p), end_(p + n) {}

  bool ok() const { return error_.empty(); }
  const std::string &error() const { return error_; }
  void fail(const std::string &why) {
    if (error_.empty())
      error_ = why;
  }

  void bytes(void *out, size_t n) {
    if (!ok() || static_cast<size_t>(end_ - p_) < n) {
      fail("truncated");
      std::memset(out, 0, n);
      return;
    }
    std::memcpy(out, p_, n);
    p_ += n;
  }
  template <typename T> void io(T &v) {
    static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>,
                  "save states hold plain data only");
    bytes(&v, sizeof(T));
  }
  template <typename T> void io(std::atomic<T> &v) {
    T t{};
    io(t);
    v.store(t, std::memory_order_relaxed);
  }
  template <typename T> void io(std::vector<T> &v) {
    uint32_t n = 0;
    io(n);
    // Every element is at least one byte (sizeof(T) for plain data): a bad
    // count fails here instead of asking for gigabytes.
    const size_t minBytes = std::is_trivially_copyable_v<T> ? sizeof(T) : 1;
    if (!ok() || n > remaining() / minBytes) {
      fail("bad vector size");
      return;
    }
    v.resize(n);
    if constexpr (std::is_trivially_copyable_v<T>) {
      if (n)
        bytes(v.data(), n * sizeof(T));
    } else {
      for (T &e : v)
        io(e);
    }
  }
  template <typename T> void io(std::deque<T> &v) {
    uint32_t n = 0;
    io(n);
    if (!ok() || n > remaining()) {
      fail("bad deque size");
      return;
    }
    v.clear();
    for (uint32_t i = 0; i < n && ok(); ++i) {
      T e{};
      io(e);
      v.push_back(std::move(e));
    }
  }
  void io(std::string &s) {
    uint32_t n = 0;
    io(n);
    if (!ok() || n > remaining()) {
      fail("bad string size");
      return;
    }
    s.assign(reinterpret_cast<const char *>(p_), n);
    p_ += n;
  }
  void block(void *p, size_t n) { bytes(p, n); }

  void begin(const char (&tag)[5]) {
    char got[4] = {};
    bytes(got, 4);
    uint32_t len = 0;
    io(len);
    if (!ok())
      return;
    if (std::memcmp(got, tag, 4) != 0) {
      fail(std::string("expected section ") + tag + ", found " + std::string(got, 4));
      return;
    }
    if (len > remaining()) {
      fail(std::string("section ") + tag + " truncated");
      return;
    }
    open_.push_back({p_ + len, tag});
  }
  void end() {
    if (open_.empty())
      return;
    const Open o = open_.back();
    open_.pop_back();
    if (ok() && p_ != o.end)
      fail(std::string("section ") + o.tag + " has a different layout (" +
           std::to_string(static_cast<long>(o.end - p_)) + " bytes left)");
    if (ok())
      p_ = o.end;
  }
  /// Skips to the end of the current section (an optional trailing part).
  size_t sectionLeft() const { return open_.empty() ? remaining() : static_cast<size_t>(open_.back().end - p_); }
  size_t remaining() const { return static_cast<size_t>(end_ - p_); }

private:
  struct Open {
    const uint8_t *end;
    const char *tag;
  };
  const uint8_t *p_, *end_;
  std::vector<Open> open_;
  std::string error_;
};

} // namespace ps1::state
