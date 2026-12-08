// ECM ("Error Code Modeler") files, decoded on the fly.
//
// ECM strips the parts of each sector that can be recomputed (sync, EDC,
// ECC, the duplicated subheader) and stores the rest as a stream of chunks:
//   header byte: type in bits 0-1, count-1 in bits 2-6, bit 7 = more bytes
//   (each further byte adds 7 bits); count-1 == 0xFFFFFFFF ends the stream,
//   followed by the EDC of the whole decoded file.
//   type 0: `count` literal bytes
//   type 1: `count` Mode 1 sectors, 3 address bytes + 2048 data each
//           -> 2352 bytes
//   type 2: `count` Mode 2 Form 1 sectors, 4 subheader + 2048 data
//           -> 2336 bytes (everything after the header)
//   type 3: `count` Mode 2 Form 2 sectors, 4 subheader + 2324 data
//           -> 2336 bytes
// The chunks are position-independent, so one pass builds an index (output
// offset -> input offset) and reads then decode only what they touch.  The
// pass runs on a background thread from open(); reads wait only for the
// part of the index they need.  Written from the format description; no ECM code copied.

#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/image_stream.h"
#include "runtime/cdrom/disc_image.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace ps1::cdrom::detail {

namespace {

struct Chunk {
  uint64_t out;  // decoded offset
  uint64_t in;   // payload offset in the .ecm file
  uint32_t count; // bytes (type 0) or sectors
  uint8_t type;
};

constexpr uint32_t kInSize[4] = {1, 2051, 2052, 2328};
constexpr uint32_t kOutSize[4] = {1, 2352, 2336, 2336};

// Indexing runs on a background thread started by open(): it publishes
// chunks in batches while read() waits only until the chunk holding the
// bytes it needs has been published.  size() needs the whole stream, so it
// waits for the end of the index (or returns 0 if the file is damaged; the
// message is then in error()).
class EcmSource : public ByteSource {
public:
  ~EcmSource() override {
    stop_ = true;
    if (indexer_.joinable())
      indexer_.join();
  }

  // Checks the signature and starts the indexer.  A damaged file is
  // reported by error() once the indexer reaches the damage.
  bool open(const fs::path &p, std::string *error) {
    name_ = p.filename().string();
    path_ = p;
    file_.open(p, std::ios::binary);
    if (!file_.is_open()) {
      if (error)
        *error = fmt::format("can't open {}", p.string());
      return false;
    }
    char magic[4] = {};
    file_.read(magic, 4);
    if (std::memcmp(magic, "ECM\0", 4) != 0) {
      if (error)
        *error = fmt::format("{}: no ECM signature at byte 4 (damaged ECM file?)", name_);
      return false;
    }
    indexer_ = std::thread([this] { index(); });
    return true;
  }

  bool read(uint64_t offset, void *dstv, size_t len) override {
    auto *dst = static_cast<uint8_t *>(dstv);
    if (len == 0) { // a zero-length read at or before the end is fine
      std::unique_lock<std::mutex> lk(mu_);
      cv_.wait(lk, [&] { return done_ || offset <= indexedOut_; });
      return offset <= indexedOut_;
    }
    while (len) {
      Chunk c;
      if (!findChunk(offset, c))
        return false;
      const uint64_t rel = offset - c.out;
      size_t n;
      std::lock_guard<std::mutex> io(ioMu_);
      if (c.type == 0) {
        n = size_t(std::min<uint64_t>(len, c.count - rel));
        if (!rawRead(c.in + rel, dst, n))
          return false;
      } else {
        const uint32_t k = uint32_t(rel / kOutSize[c.type]);
        const uint32_t within = uint32_t(rel % kOutSize[c.type]);
        const uint8_t *sec = decode(c, k);
        if (!sec)
          return false;
        n = std::min<size_t>(len, kOutSize[c.type] - within);
        std::memcpy(dst, sec + within, n);
      }
      dst += n;
      offset += n;
      len -= n;
    }
    return true;
  }

  // The size is only known once the index is complete; callers that can
  // do without it (the image layout) ask for it later.
  bool lazySize() const override { return true; }

  uint64_t size() const override {
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&] { return done_; });
    return failed_ ? 0 : size_;
  }
  std::string name() const override { return name_; }
  // The damage found by the indexer ("" while fine or still indexing).
  std::string error() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return error_;
  }

private:
  // The chunk holding `offset`, waiting for the indexer to get that far.
  bool findChunk(uint64_t offset, Chunk &out) const {
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&] { return done_ || offset < indexedOut_; });
    if (offset >= indexedOut_)
      return false; // past the end (or the damage)
    auto it = std::upper_bound(chunks_.begin(), chunks_.end(), offset,
                               [](uint64_t o, const Chunk &c) { return o < c.out; });
    if (it == chunks_.begin())
      return false;
    out = *(it - 1);
    return true;
  }

  // Thread body: an exception (bad_alloc on a crafted file, ...) must not
  // reach std::terminate; it is reported like any other damage.
  void index() {
    try {
      indexChunks();
    } catch (const std::exception &e) {
      fail(e.what());
    } catch (...) {
      fail("unexpected error");
    }
  }

  void fail(const char *why) {
    std::lock_guard<std::mutex> lk(mu_);
    error_ = fmt::format("{}: {} while indexing (damaged ECM file?)", name_, why);
    failed_ = true;
    size_ = indexedOut_;
    done_ = true;
    cv_.notify_all();
  }

  void indexChunks() {
    // Own handle and buffer: reads use file_ concurrently.
    ImageStream in(path_, std::ios::binary | std::ios::ate);
    const uint64_t fileSize = in.is_open() ? uint64_t(in.tellg()) : 0;
    std::vector<uint8_t> buf(1 << 20);
    uint64_t bufStart = 0;
    size_t bufLen = 0;
    uint64_t pos = 4;
    auto byteAt = [&](uint64_t at, int &o) -> bool {
      if (at < bufStart || at >= bufStart + bufLen) {
        in.clear();
        in.seekg(std::streamoff(at));
        in.read(reinterpret_cast<char *>(buf.data()), std::streamsize(buf.size()));
        bufStart = at;
        bufLen = size_t(in.gcount());
        if (bufLen == 0)
          return false;
      }
      o = buf[size_t(at - bufStart)];
      return true;
    };
    std::string why;
    uint64_t out = 0;
    std::vector<Chunk> batch;
    auto publish = [&](bool last) {
      std::lock_guard<std::mutex> lk(mu_);
      chunks_.insert(chunks_.end(), batch.begin(), batch.end());
      batch.clear();
      indexedOut_ = out;
      if (last) {
        size_ = out;
        done_ = true;
      }
      cv_.notify_all();
    };
    uint64_t published = pos;
    bool ok = in.is_open();
    if (!ok)
      why = "can't reopen the file";
    while (ok && !stop_) {
      int c;
      if (!byteAt(pos++, c)) {
        why = "file ends before the end marker";
        ok = false;
        break;
      }
      const uint8_t type = uint8_t(c & 3);
      uint32_t num = uint32_t(c >> 2) & 0x1F;
      int bits = 5;
      while (c & 0x80) {
        if (!byteAt(pos++, c)) {
          why = "file ends inside a chunk header";
          ok = false;
          break;
        }
        if (bits > 31) {
          why = "chunk length too long";
          ok = false;
          break;
        }
        num |= uint32_t(c & 0x7F) << bits;
        bits += 7;
      }
      if (!ok)
        break;
      if (num == 0xFFFFFFFFu)
        break;
      const uint64_t count = uint64_t(num) + 1;
      if (count >= 0x80000000u) {
        why = "chunk length too long";
        ok = false;
        break;
      }
      batch.push_back({out, pos, uint32_t(count), type});
      pos += count * kInSize[type];
      out += count * kOutSize[type];
      if (pos > fileSize) {
        why = "chunk runs past the end of the file";
        ok = false;
        break;
      }
      // Publish by input scanned as well, so small images become readable
      // early instead of all at the end.
      if (batch.size() >= kBatch || pos - published >= kPublishBytes) {
        publish(false);
        published = pos;
      }
    }
    if (stop_) { // closing: nobody will read the result, but wake any waiter
      std::lock_guard<std::mutex> lk(mu_);
      failed_ = true;
      done_ = true;
      cv_.notify_all();
      return;
    }
    if (ok && pos + 4 > fileSize) {
      why = "missing the final EDC";
      ok = false;
    }
    if (!ok) {
      // Chunks before the damage stay readable, but the image as a whole
      // is rejected (size() == 0), as before.
      std::lock_guard<std::mutex> lk(mu_);
      error_ = fmt::format("{}: {} at byte {} (damaged ECM file?)", name_, why, pos);
      failed_ = true;
    }
    publish(true);
  }

  bool rawRead(uint64_t at, uint8_t *dst, size_t n) {
    file_.clear();
    file_.seekg(std::streamoff(at));
    return bool(file_.read(reinterpret_cast<char *>(dst), std::streamsize(n)));
  }

  // Decodes sector `k` of chunk `c`; returns its output bytes.  Caller holds
  // ioMu_ (file_ and the one-sector cache).
  const uint8_t *decode(const Chunk &c, uint32_t k) {
    const uint64_t in = c.in + uint64_t(k) * kInSize[c.type];
    if (in == cachedIn_)
      return cachedOut_;
    uint8_t s[2352] = {};
    switch (c.type) {
    case 1:
      std::memcpy(s, sector::SYNC, 12);
      if (!rawRead(in, s + 12, 3) || !rawRead(in + 3, s + 16, 2048))
        return nullptr;
      s[15] = 1;
      sector::finishMode1(s);
      std::memcpy(cache_, s, 2352);
      cachedOut_ = cache_;
      break;
    case 2:
      if (!rawRead(in, s + 0x14, 2052))
        return nullptr;
      std::memcpy(s + 0x10, s + 0x14, 4);
      sector::finishMode2Form1(s);
      std::memcpy(cache_, s + 0x10, 2336);
      cachedOut_ = cache_;
      break;
    case 3:
      if (!rawRead(in, s + 0x14, 2328))
        return nullptr;
      std::memcpy(s + 0x10, s + 0x14, 4);
      sector::finishMode2Form2(s);
      std::memcpy(cache_, s + 0x10, 2336);
      cachedOut_ = cache_;
      break;
    default:
      return nullptr;
    }
    cachedIn_ = in;
    return cachedOut_;
  }

  static constexpr size_t kBatch = 4096;           // chunks per publish
  static constexpr uint64_t kPublishBytes = 1 << 20; // or input bytes

  fs::path path_;
  std::string name_;
  std::thread indexer_;
  std::atomic<bool> stop_{false};

  mutable std::mutex mu_; // guards the block below
  mutable std::condition_variable cv_;
  std::vector<Chunk> chunks_;
  uint64_t indexedOut_ = 0; // decoded bytes covered by chunks_
  bool done_ = false;
  bool failed_ = false;
  uint64_t size_ = 0;
  std::string error_;

  std::mutex ioMu_; // guards file_ and the cache
  ImageStream file_;
  uint8_t cache_[2352] = {};
  const uint8_t *cachedOut_ = nullptr;
  uint64_t cachedIn_ = ~uint64_t(0);
};

} // namespace

std::unique_ptr<ByteSource> openEcm(const fs::path &path, std::string *error) {
  auto src = std::make_unique<EcmSource>();
  if (!src->open(path, error))
    return nullptr;
  return src;
}

} // namespace ps1::cdrom::detail

namespace ps1::cdrom {

namespace {

class EcmWriter {
public:
  explicit EcmWriter(std::ostream &out) : out_(out) { put("ECM\0", 4, false); }

  // One raw sector of the image.
  void sector(const uint8_t *s) {
    uint8_t t[2352];
    std::memcpy(t, s, 2352);
    if (std::memcmp(s, sector::SYNC, 12) == 0) {
      if (s[15] == 1) {
        sector::finishMode1(t);
        if (std::memcmp(t, s, 2352) == 0) {
          chunk(1, s + 12, 3);
          append(s + 16, 2048);
          return;
        }
      } else if (s[15] == 2 && std::memcmp(s + 0x10, s + 0x14, 4) == 0) {
        sector::finishMode2(t);
        if (std::memcmp(t, s, 2352) == 0) {
          chunk(0, s, 16);
          const bool form2 = (s[0x12] & 0x20) != 0;
          chunk(form2 ? 3 : 2, s + 0x14, 4);
          append(s + 0x18, form2 ? 2324 : 2048);
          return;
        }
      }
    }
    chunk(0, s, 2352);
  }

  void finish() {
    flushPending();
    writeHeader(0, 0xFFFFFFFFu);
    uint8_t e[4];
    for (int i = 0; i < 4; ++i)
      e[i] = uint8_t(edc_ >> (8 * i));
    out_.write(reinterpret_cast<const char *>(e), 4);
  }

private:
  // Starts (or extends) a run of `type`; type 0 counts bytes, else sectors.
  void chunk(uint8_t type, const uint8_t *data, size_t len) {
    if (type != pendingType_ || (type == 0 ? pendingCount_ + len : pendingCount_ + 1) >= 0x7FFFFFFF)
      flushPending();
    pendingType_ = type;
    pendingCount_ += type == 0 ? uint32_t(len) : 1;
    append(data, len);
  }
  void append(const uint8_t *data, size_t len) { pending_.insert(pending_.end(), data, data + len); }
  void flushPending() {
    if (pendingCount_) {
      writeHeader(pendingType_, pendingCount_ - 1);
      out_.write(reinterpret_cast<const char *>(pending_.data()), std::streamsize(pending_.size()));
    }
    pending_.clear();
    pendingCount_ = 0;
  }
  void writeHeader(uint8_t type, uint32_t num) {
    uint8_t b = uint8_t(((num & 0x1F) << 2) | type);
    num >>= 5;
    if (num)
      b |= 0x80;
    out_.put(char(b));
    while (num) {
      b = uint8_t(num & 0x7F);
      num >>= 7;
      if (num)
        b |= 0x80;
      out_.put(char(b));
    }
  }
  void put(const char *p, size_t n, bool) { out_.write(p, std::streamsize(n)); }

  std::ostream &out_;
  std::vector<uint8_t> pending_;
  uint8_t pendingType_ = 0;
  uint32_t pendingCount_ = 0;

public:
  uint32_t edc_ = 0;
};

} // namespace

bool writeEcm(SectorReader &disc, std::ostream &out, uint32_t *unreadable) {
  EcmWriter w(out);
  uint32_t missing = 0;
  for (uint32_t lba = 0; lba < disc.getTotalSectors(); ++lba) {
    auto s = disc.readSector(lba);
    Sector zero{};
    const uint8_t *raw = s ? s->raw : zero.raw;
    if (!s)
      ++missing;
    w.edc_ = sector::edc(raw, 2352, w.edc_);
    w.sector(raw);
  }
  w.finish();
  if (unreadable)
    *unreadable = missing;
  return bool(out);
}

} // namespace ps1::cdrom
