// MAME CHD images, read with libchdr (BSD-3-Clause, third_party/libchdr).
//
// A CD in a CHD is a run of 2448-byte frames (2352 sector + 96 subchannel),
// hunkbytes/2448 frames per hunk.  Each track's frames are padded to a
// multiple of 4 (CD_TRACK_PADDING).  "CHT2" metadata describes the tracks:
//   TRACK:%d TYPE:%s SUBTYPE:%s FRAMES:%d PREGAP:%d PGTYPE:%s PGSUB:%s POSTGAP:%d
// FRAMES counts the stored pregap when PGTYPE starts with 'V'.  Audio is
// stored big-endian.  Cooked track types (MODE1, MODE2_FORM1, ...) hold
// only the user data at the start of the frame.

#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/image_stream.h"
#include "runtime/cdrom/disc_image.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libchdr/cdrom.h>
#include <libchdr/chd.h>
}

namespace fs = std::filesystem;

namespace ps1::cdrom::detail {

namespace {

enum class ChdType { Mode1, Mode1Raw, Mode2, Mode2Form1, Mode2Form2, Mode2Mix, Mode2Raw, Audio };

struct ChdTrack {
  uint32_t lba;        // first stored frame's disc LBA
  uint32_t frames;     // stored frames
  uint32_t chdFrame;   // first frame inside the CHD
  ChdType type;
  bool sub;            // subchannel stored
};

bool parseType(const char *s, ChdType &t) {
  static const struct {
    const char *name;
    ChdType type;
  } names[] = {
      {"MODE1_RAW", ChdType::Mode1Raw},     {"MODE1", ChdType::Mode1},
      {"MODE2_RAW", ChdType::Mode2Raw},     {"MODE2_FORM1", ChdType::Mode2Form1},
      {"MODE2_FORM2", ChdType::Mode2Form2}, {"MODE2_FORM_MIX", ChdType::Mode2Mix},
      {"MODE2", ChdType::Mode2},            {"AUDIO", ChdType::Audio},
  };
  for (const auto &n : names)
    if (std::strcmp(s, n.name) == 0) {
      t = n.type;
      return true;
    }
  return false;
}

class ChdImage : public DiscImage {
public:
  ~ChdImage() override {
    stopWorker();
    if (chd_)
      chd_close(chd_);
    if (fp_)
      std::fclose(fp_);
  }

  bool open(const fs::path &path, std::string *error) {
    const std::string name = path.filename().string();
    fp_ = openImageFile(path);
    if (!fp_) {
      if (error)
        *error = fmt::format("can't open {}", path.string());
      return false;
    }
    chd_error err = chd_open_file(fp_, CHD_OPEN_READ, nullptr, &chd_);
    if (err != CHDERR_NONE) {
      chd_ = nullptr;
      if (error) {
        if (err == CHDERR_REQUIRES_PARENT)
          *error = fmt::format("{}: this CHD is a diff that needs its parent CHD; "
                               "merge it with chdman first", name);
        else
          *error = fmt::format("{}: not a readable CHD ({})", name, chd_error_string(err));
      }
      return false;
    }
    const chd_header *h = chd_get_header(chd_);
    hunkBytes_ = h->hunkbytes;
    if (hunkBytes_ == 0 || hunkBytes_ % CD_FRAME_SIZE != 0) {
      if (error)
        *error = fmt::format("{}: not a CD-ROM CHD (hunk size {})", name, hunkBytes_);
      return false;
    }
    framesPerHunk_ = hunkBytes_ / CD_FRAME_SIZE;
    totalHunks_ = h->totalhunks;
    {
      // PS1_CD_THREAD=0 keeps every chd_read inline on the calling thread
      // and, with PS1_CD_SLOTS=1, the one-hunk cache this reader used to have
      // (both for A/B runs).
      const char *e = std::getenv("PS1_CD_THREAD");
      threaded_ = !(e && e[0] == '0');
      uint32_t n = kSlots;
      if (const char *sl = std::getenv("PS1_CD_SLOTS"))
        n = std::clamp<uint32_t>(uint32_t(std::atoi(sl)), 1, 16);
      slots_.resize(n);
      for (auto &s : slots_)
        s.data.resize(hunkBytes_);
    }

    uint32_t lba = 0, chdFrame = 0;
    for (uint32_t i = 0; i < 99; ++i) {
      char meta[256] = {};
      uint32_t len = 0, tag = 0;
      uint8_t flags = 0;
      int track = 0, frames = 0, pregap = 0, postgap = 0;
      // As large as the metadata itself, so no %s field can overflow.
      char type[sizeof meta] = {}, subtype[sizeof meta] = {}, pgtype[sizeof meta] = {},
           pgsub[sizeof meta] = {};
      if (chd_get_metadata(chd_, CDROM_TRACK_METADATA2_TAG, i, meta, sizeof meta - 1,
                           &len, &tag, &flags) == CHDERR_NONE) {
        if (std::sscanf(meta, CDROM_TRACK_METADATA2_FORMAT, &track, type, subtype,
                        &frames, &pregap, pgtype, pgsub, &postgap) != 8)
          return badMeta(name, meta, error);
      } else if (chd_get_metadata(chd_, CDROM_TRACK_METADATA_TAG, i, meta,
                                  sizeof meta - 1, &len, &tag, &flags) == CHDERR_NONE) {
        if (std::sscanf(meta, CDROM_TRACK_METADATA_FORMAT, &track, type, subtype,
                        &frames) != 4)
          return badMeta(name, meta, error);
      } else {
        break;
      }
      ChdType t;
      const bool knownSub = subtype[0] == 0 || std::strcmp(subtype, "NONE") == 0 ||
                            std::strcmp(subtype, "RW") == 0 ||
                            std::strcmp(subtype, "RW_RAW") == 0;
      if (!parseType(type, t) || !knownSub || track < 1 || track > 99 || frames <= 0 ||
          uint32_t(frames) > kMaxDiscSectors || pregap < 0 ||
          uint32_t(pregap) > kMaxDiscSectors || postgap < 0 ||
          uint32_t(postgap) > kMaxDiscSectors ||
          uint64_t(lba) + uint64_t(pregap) + uint64_t(frames) + uint64_t(postgap) >
              kMaxDiscSectors)
        return badMeta(name, meta, error);
      const bool pregapStored = pgtype[0] == 'V';
      DiscTrack dt;
      dt.number = uint8_t(track);
      dt.kind = t == ChdType::Audio ? TrackKind::Audio
                : (t == ChdType::Mode1 || t == ChdType::Mode1Raw) ? TrackKind::Mode1
                                                                  : TrackKind::Mode2;
      dt.file = name;
      dt.pregap = uint32_t(pregap);
      if (pregap && !pregapStored && track != 1)
        lba += uint32_t(pregap); // silence, not stored
      ChdTrack ct;
      ct.lba = lba;
      ct.frames = uint32_t(frames);
      ct.chdFrame = chdFrame;
      ct.type = t;
      ct.sub = std::strcmp(subtype, "NONE") != 0 && subtype[0] != 0;
      if (ct.sub)
        hasSub_ = true;
      dt.start = lba + (pregapStored ? uint32_t(pregap) : 0);
      if (track == 1 && pregapStored) {
        // Track 1's stored pregap lies before LBA 0.
        ct.lba = 0;
        ct.chdFrame += uint32_t(pregap);
        ct.frames -= std::min<uint32_t>(ct.frames, uint32_t(pregap));
        dt.start = 0;
        dt.pregap = 0;
        lba = 0;
        lba += ct.frames;
      } else {
        lba += uint32_t(frames);
      }
      dt.length = ct.frames;
      chdTracks_.push_back(ct);
      tracks_.push_back(dt);
      lba += uint32_t(postgap);
      chdFrame += (uint32_t(frames) + CD_TRACK_PADDING - 1) / CD_TRACK_PADDING * CD_TRACK_PADDING;
    }
    if (chdTracks_.empty()) {
      if (error)
        *error = fmt::format("{}: no CD track metadata (a hard-disk or DVD CHD?)", name);
      return false;
    }
    for (size_t i = 0; i < tracks_.size(); ++i) {
      const uint32_t end = i + 1 < tracks_.size()
                               ? tracks_[i + 1].start - tracks_[i + 1].pregap
                               : chdTracks_[i].lba + chdTracks_[i].frames;
      tracks_[i].length = end > tracks_[i].start ? end - tracks_[i].start : 0;
    }
    totalSectors_ = lba;
    format_ = "CHD";
    if (threaded_)
      startWorker();
    files_.push_back(name);
    for (const auto &t : chdTracks_)
      if (t.type == ChdType::Mode1 || t.type == ChdType::Mode2Form1) {
        cooked_ = true;
        warnings_.push_back(
            fmt::format("{}: data track stored as 2048-byte user data only; "
                        "XA audio and movie sectors are missing (recreate the "
                        "CHD from a raw BIN/CUE with chdman createcd)",
                        name));
        break;
      }
    return true;
  }

  std::optional<Sector> readSector(uint32_t lba) override {
    const uint8_t *frame;
    const ChdTrack *t = locate(lba, frame);
    if (!t) {
      // Unstored pregap between tracks reads as silence; a hunk that fails
      // to decompress (or its CRC) is unreadable.
      if (lba < totalSectors_ && !readFailed_)
        return Sector{};
      return std::nullopt;
    }
    Sector s;
    switch (t->type) {
    case ChdType::Audio:
      for (size_t i = 0; i < 2352; i += 2) {
        s.raw[i] = frame[i + 1];
        s.raw[i + 1] = frame[i];
      }
      break;
    case ChdType::Mode1Raw:
    case ChdType::Mode2Raw:
      std::memcpy(s.raw, frame, 2352);
      break;
    case ChdType::Mode1:
      sector::buildMode1(s.raw, lba, frame);
      break;
    case ChdType::Mode2Form1:
      sector::buildMode2Form1(s.raw, lba, frame);
      break;
    case ChdType::Mode2:
    case ChdType::Mode2Mix:
      sector::buildFromMode2_2336(s.raw, lba, frame);
      break;
    case ChdType::Mode2Form2: {
      static const uint8_t sh[4] = {0, 0, 0x20, 0};
      sector::writeHeader(s.raw, lba, 2);
      std::memcpy(s.raw + 16, sh, 4);
      std::memcpy(s.raw + 20, sh, 4);
      std::memcpy(s.raw + 24, frame, 2324);
      sector::finishMode2Form2(s.raw);
      break;
    }
    }
    return s;
  }

  bool hasSubchannel() const override { return hasSub_; }

  ReadAheadStats readAheadStats() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
  }

  bool readSubchannel(uint32_t lba, uint8_t *out) override {
    const uint8_t *frame;
    const ChdTrack *t = locate(lba, frame);
    if (!t || !t->sub)
      return false;
    // Assumes SUBTYPE RW_RAW: raw interleaved subchannel (one byte per
    // bit-column), converted to CloneCD's deinterleaved P..W order.
    // TODO: SUBTYPE RW is stored cooked (already deinterleaved by
    // chdman) and would need a plain copy instead; tell the two apart by
    // the metadata before anything (LibCrypt) relies on this.  Nothing
    // reads the subchannel yet.
    std::memset(out, 0, 96);
    const uint8_t *sub = frame + 2352;
    for (int i = 0; i < 96; ++i)
      for (int ch = 0; ch < 8; ++ch)
        if (sub[i] & (0x80 >> ch))
          out[ch * 12 + i / 8] |= uint8_t(0x80 >> (i % 8));
    return true;
  }

private:
  bool badMeta(const std::string &name, const char *meta, std::string *error) {
    if (error)
      *error = fmt::format("{}: unrecognised track metadata '{}'", name, meta);
    return false;
  }

  const ChdTrack *locate(uint32_t lba, const uint8_t *&frame) {
    readFailed_ = false;
    for (const auto &t : chdTracks_) {
      if (lba < t.lba || lba >= t.lba + t.frames)
        continue;
      const uint32_t f = t.chdFrame + (lba - t.lba);
      const uint32_t hunk = f / framesPerHunk_;
      if (hunk >= totalHunks_) {
        readFailed_ = true;
        return nullptr;
      }
      const uint8_t *data = loadHunk(hunk);
      if (!data) {
        readFailed_ = true;
        return nullptr;
      }
      frame = data + size_t(f % framesPerHunk_) * CD_FRAME_SIZE;
      return &t;
    }
    return nullptr;
  }

  // The decoded bytes of `hunk`, or nullptr if it can't be read.  Game
  // thread only (slots_, tick_ and the slot bookkeeping belong to it).
  //
  // A small LRU of decoded hunks (kSlots; one in the legacy inline mode):
  // the guest alternates between two streams a couple of hunks apart (the
  // data read and a second stream), which thrashes a one-hunk cache.
  //
  // Threaded mode: a worker decodes the hunk after each newly loaded one
  // into pre_ while the game consumes the current ones.  chd_read (libchdr is
  // not thread-safe) is only ever called holding chdMu_, by the worker or,
  // on a miss, by the game thread itself once the worker's in-flight decode
  // (if any) has finished.  The bytes are the same whichever thread decoded
  // them, and nothing about guest timing depends on when the decode ran.
  const uint8_t *loadHunk(uint32_t hunk) {
    ++tick_;
    for (auto &sl : slots_)
      if (sl.id == hunk) {
        sl.used = tick_;
        return sl.data.data();
      }
    // A hunk just after one we hold is a stream continuing; a seek is not.
    bool stream = true;
    if (threaded_) {
      stream = false;
      bool any = false;
      for (const auto &sl : slots_) {
        any = any || sl.id != ~0u;
        stream = stream || (sl.id != ~0u && sl.id + 1 == hunk);
      }
      stream = stream || !any;
    }
    Slot *victim = &slots_[0];
    for (auto &sl : slots_)
      if (sl.used < victim->used)
        victim = &sl;
    victim->id = ~0u; // invalid until it is decoded
    if (!threaded_) {
      if (chd_read(chd_, hunk, victim->data.data()) != CHDERR_NONE)
        return nullptr;
    } else {
      bool have = false, ok = true;
      {
        std::unique_lock<std::mutex> lk(mu_);
        if (preHunk_ == hunk && preState_ != PreState::None) {
          cv_.wait(lk, [&] { return preState_ != PreState::Pending; });
          if (preState_ == PreState::Ready) {
            victim->data.swap(pre_);
            have = true;
            ++stats_.hits;
          } else {
            ok = false; // the decode failed; it would fail again
          }
          preState_ = PreState::None;
          preHunk_ = ~0u;
        } else {
          ++stats_.misses;
        }
      }
      if (!ok)
        return nullptr;
      if (!have) {
        std::lock_guard<std::mutex> io(chdMu_);
        if (chd_read(chd_, hunk, victim->data.data()) != CHDERR_NONE)
          return nullptr;
      }
    }
    victim->id = hunk;
    victim->used = tick_;
    if (stream && threaded_ && hunk + 1 < totalHunks_) {
      bool held = false;
      for (const auto &sl : slots_)
        held = held || sl.id == hunk + 1;
      std::lock_guard<std::mutex> lk(mu_);
      // A stale Ready result is overwritten; a Pending one (the worker is
      // still writing pre_) is left alone and this hunk is not prefetched.
      if (!held && preState_ != PreState::Pending) {
        preState_ = PreState::Pending;
        preHunk_ = hunk + 1;
        ++stats_.prefetched;
        cv_.notify_all();
      }
    }
    return victim->data.data();
  }

  void startWorker() {
    pre_.resize(hunkBytes_);
    worker_ = std::thread([this] { workerMain(); });
  }

  void stopWorker() {
    if (!worker_.joinable())
      return;
    {
      std::lock_guard<std::mutex> lk(mu_);
      quit_ = true;
    }
    cv_.notify_all();
    worker_.join();
  }

  void workerMain() {
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
      cv_.wait(lk, [&] { return quit_ || (preState_ == PreState::Pending && !decoding_); });
      if (quit_)
        return;
      const uint32_t hunk = preHunk_;
      uint8_t *dst = pre_.data();
      decoding_ = true;
      lk.unlock();
      chd_error err;
      {
        std::lock_guard<std::mutex> io(chdMu_);
        err = chd_read(chd_, hunk, dst);
      }
      lk.lock();
      decoding_ = false;
      preState_ = err == CHDERR_NONE ? PreState::Ready : PreState::Failed;
      cv_.notify_all();
    }
  }

  enum class PreState { None, Pending, Ready, Failed };

  std::FILE *fp_ = nullptr;
  chd_file *chd_ = nullptr;
  uint32_t hunkBytes_ = 0, framesPerHunk_ = 0, totalHunks_ = 0;
  bool readFailed_ = false;
  struct Slot {
    uint32_t id = ~0u;
    uint64_t used = 0;
    std::vector<uint8_t> data;
  };
  static constexpr uint32_t kSlots = 4;
  std::vector<Slot> slots_;
  uint64_t tick_ = 0;
  // Read-ahead (threaded_ only).  mu_ guards preState_, preHunk_, decoding_,
  // quit_, stats_ and the swap of pre_; chdMu_ serialises chd_read.
  bool threaded_ = false;
  mutable std::mutex mu_;
  std::mutex chdMu_;
  std::condition_variable cv_;
  std::thread worker_;
  std::vector<uint8_t> pre_;
  PreState preState_ = PreState::None;
  uint32_t preHunk_ = ~0u;
  bool decoding_ = false, quit_ = false;
  ReadAheadStats stats_;
  std::vector<ChdTrack> chdTracks_;
  bool hasSub_ = false;
};

} // namespace

std::unique_ptr<DiscImage> openChd(const fs::path &path, std::string *error) {
  auto img = std::make_unique<ChdImage>();
  if (!img->open(path, error))
    return nullptr;
  return img;
}

} // namespace ps1::cdrom::detail
