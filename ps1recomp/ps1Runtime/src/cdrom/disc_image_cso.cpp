// CSO / CISO compressed ISO images, decoded on the fly.
//
// Layout, from the public descriptions of the format (the PSP "CISO" files
// and maxcso's CSO v2 notes); no code copied:
//   0x00  "CISO"
//   0x04  u32 header size (0x18)
//   0x08  u64 uncompressed size
//   0x10  u32 block size (2048 for most files)
//   0x14  u8 version (0 or 1 = CSO v1, 2 = CSO v2), u8 index shift, 2 pad
//   0x18  u32 index[blocks + 1]: bit 31 = block stored uncompressed, low 31
//         bits << shift = file offset of the block.  A block runs to the
//         next entry's offset.  Compressed blocks are raw deflate.
// CSO v2 may also compress a block with LZ4.  There is no LZ4 in this
// build, so such a block fails to inflate and that read fails (the sector
// reads as missing); v2 files that use only deflate and stored blocks read
// fine.  The decoded stream is a 2048-byte ISO (cooked) or, rarely, raw
// 2352-byte sectors; the caller (DiscImage) detects which.

#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/image_stream.h"

#include <algorithm>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <vector>

#include "miniz.h"

namespace fs = std::filesystem;

namespace ps1::cdrom::detail {

namespace {

constexpr uint64_t kMaxCsoBytes = uint64_t(kMaxDiscSectors) * 2352;
// Deflate's worst case adds a few bytes per stored block plus a header.
constexpr uint32_t kDeflateSlack = 1024;

uint32_t le32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t le64(const uint8_t *p) { return uint64_t(le32(p)) | uint64_t(le32(p + 4)) << 32; }

class CsoSource : public ByteSource {
public:
  bool open(const fs::path &p, std::string *error) {
    name_ = p.filename().string();
    file_.open(p, std::ios::binary | std::ios::ate);
    if (!file_.is_open())
      return fail(error, fmt::format("can't open {}", p.string()));
    fileSize_ = uint64_t(file_.tellg());
    uint8_t h[0x18];
    if (!rd(0, h, sizeof h) || std::memcmp(h, "CISO", 4) != 0)
      return fail(error, fmt::format("{}: not a CSO file", name_));
    const uint32_t hdrSize = le32(h + 4);
    total_ = le64(h + 8);
    blockSize_ = le32(h + 0x10);
    version_ = h[0x14];
    shift_ = h[0x15];
    if (hdrSize < 0x18 || hdrSize > 0x1000)
      return fail(error, fmt::format("{}: bad CSO header size {}", name_, hdrSize));
    if (version_ > 2)
      return fail(error, fmt::format("{}: unknown CSO version {}", name_, version_));
    if (blockSize_ < 512 || blockSize_ > (1u << 20) || (blockSize_ & (blockSize_ - 1)))
      return fail(error, fmt::format("{}: bad CSO block size {}", name_, blockSize_));
    if (shift_ > 16)
      return fail(error, fmt::format("{}: bad CSO index shift {}", name_, shift_));
    if (total_ == 0 || total_ > kMaxCsoBytes)
      return fail(error, fmt::format("{}: CSO size {} is not a CD image", name_, total_));
    const uint64_t blocks = (total_ + blockSize_ - 1) / blockSize_;
    // The index must lie inside the file before anything is sized by it.
    if (uint64_t(hdrSize) + (blocks + 1) * 4 > fileSize_)
      return fail(error, fmt::format("{}: CSO index runs past the end of the file "
                                     "(truncated?)",
                                     name_));
    std::vector<uint8_t> raw(static_cast<size_t>((blocks + 1) * 4));
    if (!rd(hdrSize, raw.data(), raw.size()))
      return fail(error, fmt::format("{}: can't read the CSO index", name_));
    index_.resize(size_t(blocks) + 1);
    for (size_t i = 0; i < index_.size(); ++i)
      index_[i] = le32(&raw[i * 4]);
    // Offsets must rise and stay inside the file.
    uint64_t prev = 0;
    for (size_t i = 0; i < index_.size(); ++i) {
      const uint64_t off = offsetOf(i);
      if (off < prev || off > fileSize_)
        return fail(error, fmt::format("{}: CSO index entry {} is out of range "
                                       "(damaged?)",
                                       name_, i));
      prev = off;
      // CSO v2: bit 31 marks an LZ4 block (v1: a stored block).
      if (version_ == 2 && i < blocks && (index_[i] & 0x80000000u))
        return fail(error, fmt::format("{}: CSO v2 with LZ4 blocks isn't supported; "
                                       "recompress with deflate",
                                       name_));
    }
    block_.resize(blockSize_);
    return true;
  }

  bool read(uint64_t offset, void *dst, size_t len) override {
    if (offset > total_ || len > total_ - offset)
      return false;
    auto *out = static_cast<uint8_t *>(dst);
    while (len) {
      if (!load(offset / blockSize_))
        return false;
      const size_t in = size_t(offset % blockSize_);
      const size_t n = std::min<size_t>(len, blockSize_ - in);
      std::memcpy(out, block_.data() + in, n);
      out += n;
      offset += n;
      len -= n;
    }
    return true;
  }
  uint64_t size() const override { return total_; }
  std::string name() const override { return name_; }

private:
  uint64_t offsetOf(size_t i) const { return uint64_t(index_[i] & 0x7FFFFFFFu) << shift_; }

  bool load(uint64_t b) {
    if (b == cached_)
      return true;
    if (b + 1 >= index_.size())
      return false;
    const uint64_t off = offsetOf(size_t(b)), end = offsetOf(size_t(b) + 1);
    const uint64_t csize = end - off;
    const uint64_t want = std::min<uint64_t>(blockSize_, total_ - b * blockSize_);
    // v1: bit 31 = stored.  v2: stored when the block is not smaller than
    // its data (bit 31 means LZ4 there and is refused at open).
    const bool plain = version_ == 2 ? csize >= want : (index_[size_t(b)] & 0x80000000u) != 0;
    // Check the entry before allocating (alignment padding can follow a block).
    if (csize > uint64_t(blockSize_) + (1u << shift_) + kDeflateSlack || off + csize > fileSize_)
      return false;
    cached_ = ~0ull;
    if (plain) {
      if (csize < want || !rd(off, block_.data(), size_t(want)))
        return false;
    } else {
      if (csize == 0)
        return false;
      std::vector<uint8_t> comp(static_cast<size_t>(csize));
      if (!rd(off, comp.data(), comp.size()))
        return false;
      const size_t n =
          tinfl_decompress_mem_to_mem(block_.data(), blockSize_, comp.data(), comp.size(), 0);
      // CSO v2 blocks made with LZ4 end up here.
      if (n == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED || n < want)
        return false;
    }
    cached_ = b;
    return true;
  }

  bool rd(uint64_t at, void *dst, size_t n) {
    if (at > fileSize_ || n > fileSize_ - at)
      return false;
    file_.clear();
    file_.seekg(std::streamoff(at));
    return bool(file_.read(static_cast<char *>(dst), std::streamsize(n)));
  }
  static bool fail(std::string *error, std::string msg) {
    if (error)
      *error = std::move(msg);
    return false;
  }

  std::string name_;
  ImageStream file_;
  uint64_t fileSize_ = 0, total_ = 0;
  uint32_t blockSize_ = 0;
  uint8_t version_ = 0, shift_ = 0;
  std::vector<uint32_t> index_;
  std::vector<uint8_t> block_;
  uint64_t cached_ = ~0ull;
};

} // namespace

std::unique_ptr<ByteSource> openCso(const fs::path &path, std::string *error) {
  auto src = std::make_unique<CsoSource>();
  if (!src->open(path, error))
    return nullptr;
  return src;
}

} // namespace ps1::cdrom::detail
