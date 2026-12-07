// How the disc readers open an image file.
//
// Desktop: plain std::ifstream / fopen.
//
// Android: the image is a document the player picked with the system file
// picker; the app holds an open descriptor and names it /proc/self/fd/<n>
// (runtime/platform/android.h). That name can't be opened again (the storage
// daemon refuses the app's own uid), so those paths are read through the
// descriptor itself, with pread: every reader keeps its own position, and the
// descriptor is shared by all of them (the game, the dump check, First Boot).
#pragma once

#include <cstdio>
#include <filesystem>
#include <fstream>

#if defined(__ANDROID__)
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <istream>
#include <memory>
#include <streambuf>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ps1::cdrom {

#if !defined(__ANDROID__)

using ImageStream = std::ifstream;

inline std::FILE *openImageFile(const std::filesystem::path &path) {
#ifdef _WIN32
  return _wfopen(path.wstring().c_str(), L"rb");
#else
  return std::fopen(path.string().c_str(), "rb");
#endif
}

#else // __ANDROID__

// The descriptor behind a /proc/self/fd/<n> path, or -1.
inline int imageDescriptor(const std::filesystem::path &path) {
  static constexpr char kPrefix[] = "/proc/self/fd/";
  const std::string s = path.string();
  if (s.compare(0, sizeof kPrefix - 1, kPrefix) != 0 || s.size() == sizeof kPrefix - 1)
    return -1;
  char *end = nullptr;
  const long fd = std::strtol(s.c_str() + sizeof kPrefix - 1, &end, 10);
  if (!end || *end != '\0' || fd < 0)
    return -1;
  struct stat st {};
  if (fstat(static_cast<int>(fd), &st) != 0 || !S_ISREG(st.st_mode))
    return -1; // not an open regular file (a stale number, a pipe)
  return static_cast<int>(fd);
}

// A read-only stream buffer over a descriptor, by pread (no shared offset).
class FdReadBuf : public std::streambuf {
public:
  explicit FdReadBuf(int fd) : fd_(fd) { setg(buf_, buf_, buf_); }

protected:
  int_type underflow() override {
    if (gptr() < egptr())
      return traits_type::to_int_type(*gptr());
    pos_ += egptr() - eback();
    const ssize_t n = pread(fd_, buf_, sizeof buf_, static_cast<off_t>(pos_));
    if (n <= 0) {
      setg(buf_, buf_, buf_);
      return traits_type::eof();
    }
    setg(buf_, buf_, buf_ + n);
    return traits_type::to_int_type(*gptr());
  }
  pos_type seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode) override {
    off_type base = 0;
    if (dir == std::ios_base::cur) {
      base = pos_ + (gptr() - eback());
      if (off == 0)
        return pos_type(base); // tellg: keep the buffer
    } else if (dir == std::ios_base::end) {
      struct stat st {};
      if (fstat(fd_, &st) != 0)
        return pos_type(off_type(-1));
      base = st.st_size;
    }
    return seekpos(pos_type(base + off), std::ios_base::in);
  }
  pos_type seekpos(pos_type p, std::ios_base::openmode) override {
    if (off_type(p) < 0)
      return pos_type(off_type(-1));
    // Inside the buffer: keep it (the readers seek before every sector).
    if (off_type(p) >= pos_ && off_type(p) < pos_ + (egptr() - eback())) {
      setg(eback(), eback() + (off_type(p) - pos_), egptr());
      return p;
    }
    pos_ = off_type(p);
    setg(buf_, buf_, buf_); // the next read starts at pos_
    return p;
  }

private:
  int fd_;
  off_type pos_ = 0; // file offset of buf_[0]
  char buf_[64 * 1024];
};

// The std::ifstream subset the readers use, for both kinds of path.
class ImageStream : public std::istream {
public:
  ImageStream() : std::istream(nullptr) {}
  explicit ImageStream(const std::filesystem::path &p, std::ios_base::openmode m = std::ios_base::in)
      : ImageStream() {
    open(p, m);
  }
  void open(const std::filesystem::path &p, std::ios_base::openmode m = std::ios_base::in) {
    close();
    if (const int fd = imageDescriptor(p); fd >= 0) {
      fdBuf_ = std::make_unique<FdReadBuf>(fd);
      rdbuf(fdBuf_.get());
      open_ = true;
    } else if (file_.open(p, m | std::ios_base::in)) {
      rdbuf(&file_);
      open_ = true;
    }
    clear();
    if (!open_) {
      setstate(std::ios_base::failbit);
      return;
    }
    if (m & std::ios_base::ate)
      seekg(0, std::ios_base::end);
  }
  bool is_open() const { return open_; }
  void close() {
    rdbuf(nullptr);
    fdBuf_.reset();
    if (file_.is_open())
      file_.close();
    open_ = false;
  }

private:
  std::filebuf file_;
  std::unique_ptr<FdReadBuf> fdBuf_;
  bool open_ = false;
};

namespace detail {
struct FdCookie {
  int fd;
  off_t pos;
};
inline int fdCookieRead(void *c, char *buf, int n) {
  auto *k = static_cast<FdCookie *>(c);
  const ssize_t r = pread(k->fd, buf, static_cast<size_t>(n), k->pos);
  if (r > 0)
    k->pos += r;
  return static_cast<int>(r);
}
inline fpos_t fdCookieSeek(void *c, fpos_t off, int whence) {
  auto *k = static_cast<FdCookie *>(c);
  off_t base = 0;
  if (whence == SEEK_CUR) {
    base = k->pos;
  } else if (whence == SEEK_END) {
    struct stat st {};
    if (fstat(k->fd, &st) != 0)
      return -1;
    base = st.st_size;
  }
  if (base + off < 0) {
    errno = EINVAL;
    return -1;
  }
  k->pos = base + off;
  return k->pos;
}
inline int fdCookieClose(void *c) {
  delete static_cast<FdCookie *>(c); // the descriptor stays open (the app owns it)
  return 0;
}
} // namespace detail

inline std::FILE *openImageFile(const std::filesystem::path &path) {
  if (const int fd = imageDescriptor(path); fd >= 0) {
    auto *cookie = new detail::FdCookie{fd, 0};
    std::FILE *f = funopen(cookie, detail::fdCookieRead, nullptr, detail::fdCookieSeek,
                           detail::fdCookieClose);
    if (!f)
      delete cookie;
    return f;
  }
  return std::fopen(path.string().c_str(), "rb");
}

#endif // __ANDROID__

} // namespace ps1::cdrom
