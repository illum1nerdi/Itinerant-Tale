// PSP "EBOOT.PBP" PlayStation images (made by popstation and similar
// tools; Sony's encrypted PSN eboots are refused).
//
// Layout, from the public descriptions of the format:
//   PBP header: "\0PBP", version, then 8 offsets; the last is DATA.PSAR.
//   DATA.PSAR is "PSISOIMG0000" (one disc) or "PSTITLEIMG000000" (several;
//   disc offsets, relative to the PSAR, at +0x200).
//   PSISOIMG + 0x400: disc id ("_SLUS_01040"),
//            + 0x800: TOC, 10-byte Q-style entries (A0, A1, A2, tracks),
//            + 0x4000: block index, 32 bytes per block (u32 offset, u32 size,
//                      ...), offsets relative to PSISOIMG + 0x100000.
//   Each block is 16 raw sectors (0x9300 bytes), raw-deflated unless its
//   size is exactly 0x9300.

#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/image_stream.h"
#include "runtime/cdrom/disc_image.h"

#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <vector>

#include "miniz.h"

namespace fs = std::filesystem;

namespace ps1::cdrom::detail {

namespace {

constexpr uint32_t kBlockSectors = 16;
constexpr uint32_t kBlockBytes = kBlockSectors * 2352; // 0x9300
// Deflate's worst case adds 5 bytes per stored 64 KiB block plus a header.
constexpr uint32_t kDeflateSlack = 1024;

uint32_t le32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

uint32_t msfToLba(const uint8_t *bcd) {
  using sector::fromBcd;
  const uint32_t a = fromBcd(bcd[0]) * 60 * 75 + fromBcd(bcd[1]) * 75 + fromBcd(bcd[2]);
  return a >= 150 ? a - 150 : 0;
}

class PbpImage : public DiscImage {
public:
  bool open(const fs::path &path, std::string *error) {
    name_ = path.filename().string();
    file_.open(path, std::ios::binary | std::ios::ate);
    if (!file_.is_open())
      return fail(error, fmt::format("can't open {}", path.string()));
    fileSize_ = uint64_t(file_.tellg());
    uint8_t hdr[0x28];
    if (!rd(0, hdr, sizeof hdr) || std::memcmp(hdr, "\0PBP", 4) != 0)
      return fail(error, fmt::format("{}: not a PBP file", name_));
    const uint64_t psar = le32(hdr + 0x24);
    uint8_t magic[16];
    if (!rd(psar, magic, 16))
      return fail(error, fmt::format("{}: DATA.PSAR out of range", name_));
    uint64_t iso = psar;
    uint32_t discs = 1;
    if (std::memcmp(magic, "PSTITLEIMG000000", 16) == 0) {
      uint8_t offs[4 * 5];
      if (!rd(psar + 0x200, offs, sizeof offs))
        return fail(error, fmt::format("{}: bad multi-disc table", name_));
      iso = psar + le32(offs);
      discs = 0;
      for (int i = 0; i < 5; ++i)
        if (le32(offs + 4 * i))
          ++discs;
      if (!rd(iso, magic, 12))
        return fail(error, fmt::format("{}: bad multi-disc table", name_));
    }
    if (std::memcmp(magic, "PSISOIMG0000", 12) != 0)
      return fail(error, fmt::format("{}: DATA.PSAR is not a PlayStation disc image "
                                     "(a PSP game?)",
                                     name_));
    uint8_t id[16] = {};
    rd(iso + 0x400, id, sizeof id);
    for (int i = 1; i < 11; ++i)
      if (id[i] < 0x20 || id[i] > 0x7E)
        return fail(error, fmt::format("{}: encrypted (PSN) eboot; only unencrypted "
                                       "PBPs (popstation and similar) can be read",
                                       name_));
    // TOC.
    uint8_t toc[0x400];
    if (!rd(iso + 0x800, toc, sizeof toc))
      return fail(error, fmt::format("{}: TOC out of range", name_));
    uint32_t leadout = 0;
    for (int e = 0; e < 102; ++e) {
      const uint8_t *t = toc + e * 10;
      const uint8_t point = t[2];
      if (point == 0xA2) {
        leadout = msfToLba(t + 7);
      } else if (point >= 1 && point <= 0x99) {
        DiscTrack dt;
        dt.number = sector::fromBcd(point);
        dt.kind = (t[0] & 0x40) ? TrackKind::Mode2 : TrackKind::Audio;
        dt.start = msfToLba(t + 7);
        dt.file = name_;
        tracks_.push_back(dt);
      }
    }
    if (tracks_.empty() || leadout == 0)
      return fail(error, fmt::format("{}: no TOC in the disc image", name_));
    if (leadout > kMaxDiscSectors)
      return fail(error, fmt::format("{}: TOC lead-out past the end of a CD (damaged?)", name_));
    totalSectors_ = leadout;
    for (size_t i = 0; i < tracks_.size(); ++i) {
      const uint32_t end = i + 1 < tracks_.size() ? tracks_[i + 1].start : leadout;
      tracks_[i].length = end > tracks_[i].start ? end - tracks_[i].start : 0;
    }
    // Block index.
    base_ = iso + 0x100000;
    const uint32_t blocks = (leadout + kBlockSectors - 1) / kBlockSectors;
    std::vector<uint8_t> idx(size_t(blocks) * 32);
    if (!rd(iso + 0x4000, idx.data(), idx.size()))
      return fail(error, fmt::format("{}: block index out of range", name_));
    for (uint32_t b = 0; b < blocks; ++b) {
      const uint8_t *e = &idx[size_t(b) * 32];
      index_.push_back({le32(e), le32(e + 4)});
    }
    format_ = discs > 1 ? fmt::format("PBP (disc 1 of {})", discs) : "PBP";
    files_.push_back(name_);
    if (discs > 1)
      warnings_.push_back(fmt::format("{}: multi-disc PBP; disc 1 is used", name_));
    block_.resize(kBlockBytes);
    return true;
  }

  std::optional<Sector> readSector(uint32_t lba) override {
    if (lba >= totalSectors_)
      return std::nullopt;
    const uint32_t b = lba / kBlockSectors;
    if (b != cachedBlock_) {
      if (b >= index_.size())
        return std::nullopt;
      const auto &e = index_[b];
      // Check the entry before allocating: a block never compresses to
      // more than a few bytes over its raw size, and must lie in the file.
      if (e.size == 0 || e.size > kBlockBytes + kDeflateSlack ||
          base_ + e.offset + e.size > fileSize_)
        return std::nullopt;
      std::vector<uint8_t> comp(e.size);
      if (!rd(base_ + e.offset, comp.data(), comp.size()))
        return std::nullopt;
      if (e.size == kBlockBytes) {
        std::memcpy(block_.data(), comp.data(), kBlockBytes);
      } else {
        const size_t n = tinfl_decompress_mem_to_mem(block_.data(), kBlockBytes, comp.data(),
                                                     comp.size(), 0);
        if (n == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED)
          return std::nullopt;
        if (n < kBlockBytes)
          std::memset(block_.data() + n, 0, kBlockBytes - n);
      }
      cachedBlock_ = b;
    }
    Sector s;
    std::memcpy(s.raw, block_.data() + size_t(lba % kBlockSectors) * 2352, 2352);
    return s;
  }

private:
  struct Entry {
    uint32_t offset, size;
  };

  bool rd(uint64_t at, void *dst, size_t n) {
    if (at + n > fileSize_)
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
  uint64_t fileSize_ = 0;
  uint64_t base_ = 0;
  std::vector<Entry> index_;
  std::vector<uint8_t> block_;
  uint32_t cachedBlock_ = ~0u;
};

} // namespace

std::unique_ptr<DiscImage> openPbp(const fs::path &path, std::string *error) {
  auto img = std::make_unique<PbpImage>();
  if (!img->open(path, error))
    return nullptr;
  return img;
}

} // namespace ps1::cdrom::detail
