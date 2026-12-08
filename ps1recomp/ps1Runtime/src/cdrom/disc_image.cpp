// Disc images: the format dispatcher, plain files, and the formats that are
// a list of byte ranges in files (BIN/CUE, raw BIN/IMG/ISO, CloneCD, MDS).
// Format facts follow the public descriptions of each format (the CUE
// sheet syntax, CloneCD's INI, Alcohol's MDS layout as documented by the
// cdemu project); no emulator code was copied.

#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/image_stream.h"
#include "runtime/cdrom/cd_sector.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace fs = std::filesystem;

namespace ps1::cdrom {

namespace detail {

std::string lower(std::string s) {
  for (auto &c : s)
    c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

namespace {

class FileSource : public ByteSource {
public:
  bool open(const fs::path &p) {
    file_.open(p, std::ios::binary | std::ios::ate);
    if (!file_.is_open())
      return false;
    size_ = uint64_t(file_.tellg());
    name_ = p.filename().string();
    return true;
  }
  bool read(uint64_t offset, void *dst, size_t len) override {
    if (offset + len > size_)
      return false;
    file_.clear();
    file_.seekg(std::streamoff(offset), std::ios::beg);
    return bool(file_.read(static_cast<char *>(dst), std::streamsize(len)));
  }
  uint64_t size() const override { return size_; }
  std::string name() const override { return name_; }

private:
  ImageStream file_;
  uint64_t size_ = 0;
  std::string name_;
};

std::string fileName(const std::string &name) {
  std::string n = name;
  std::replace(n.begin(), n.end(), '\\', '/');
  auto slash = n.find_last_of('/');
  return slash == std::string::npos ? n : n.substr(slash + 1);
}

// Case-insensitive lookup of `leaf` in `dir`.
std::optional<fs::path> findInDir(const fs::path &dir, const std::string &leaf) {
  std::error_code ec;
  const fs::path direct = dir / detail::utf8Path(leaf);
  if (fs::is_regular_file(direct, ec))
    return direct;
  const std::string want = lower(leaf);
  for (const auto &e : fs::directory_iterator(dir.empty() ? "." : dir, ec)) {
    if (lower(e.path().filename().string()) == want &&
        fs::is_regular_file(e.path(), ec))
      return e.path();
  }
  return std::nullopt;
}

} // namespace

std::unique_ptr<ByteSource> openFile(const fs::path &path, std::string *error) {
  auto f = std::make_unique<FileSource>();
  if (!f->open(path)) {
    if (error)
      *error = fmt::format("can't open {}", path.string());
    return nullptr;
  }
  return f;
}

std::optional<fs::path> resolveFile(const fs::path &dir, const std::string &name) {
  std::string n = name;
  std::replace(n.begin(), n.end(), '\\', '/');
  std::error_code ec;
  const fs::path asGiven = detail::utf8Path(n);
  if (asGiven.is_absolute() && fs::is_regular_file(asGiven, ec))
    return asGiven;
  if (fs::is_regular_file(dir / asGiven, ec))
    return dir / asGiven;
  // Relative path with sub-directories, letter case differing per part.
  {
    fs::path cur = dir;
    bool ok = true;
    for (const auto &part : asGiven.relative_path()) {
      auto next = findInDir(cur, part.string());
      if (!next) {
        // Directories need their own lookup.
        ok = false;
        for (const auto &e : fs::directory_iterator(cur.empty() ? "." : cur, ec))
          if (lower(e.path().filename().string()) == lower(part.string())) {
            next = e.path();
            ok = true;
            break;
          }
        if (!ok)
          break;
      }
      cur = *next;
    }
    if (ok && fs::is_regular_file(cur, ec))
      return cur;
  }
  // Another machine's directory: just the file name, beside the sheet.
  const std::string leaf = fileName(n);
  if (auto p = findInDir(dir, leaf))
    return p;
  // Compressed with ECM and the sheet not updated.
  if (auto p = findInDir(dir, leaf + ".ecm"))
    return p;
  return std::nullopt;
}

} // namespace detail

// Waits for a source that indexes itself in the background (ECM) and reports
// the damage it found; true when the file is usable.
static bool sourceOk(ByteSource &src, std::string *error, bool needSize = false) {
  if (src.lazySize() && !needSize)
    return true; // damage is reported by DiscImage::error() instead
  src.size();
  const std::string e = src.error();
  if (e.empty())
    return true;
  if (error)
    *error = e;
  return false;
}

std::unique_ptr<ByteSource> openByteSource(const fs::path &path, std::string *error) {
  auto f = detail::openFile(path, error);
  if (!f)
    return nullptr;
  char magic[4] = {};
  if (f->size() >= 4 && f->read(0, magic, 4) && std::memcmp(magic, "ECM\0", 4) == 0)
    return detail::openEcm(path, error);
  if (f->size() >= 4 && f->read(0, magic, 4) && std::memcmp(magic, "CISO", 4) == 0)
    return detail::openCso(path, error);
  return f;
}

namespace {

using detail::lower;

// How a range of sectors is stored.
enum class Storage {
  Raw,         // 2352 bytes per sector (+ optional subchannel after each)
  Mode1Cooked, // 2048 bytes of Mode 1 user data
  Mode2Cooked, // 2048 bytes of Mode 2 Form 1 user data (subheader lost)
  Mode2_2336,  // everything after the header
  Zero,        // not stored (generated pregap)
};

struct Segment {
  uint32_t lba = 0;
  uint32_t count = 0;
  ByteSource *src = nullptr;
  uint64_t offset = 0;
  uint32_t stride = 2352;
  Storage storage = Storage::Raw;
  bool audio = false;
  // Subchannel: interleaved after each sector (stride 2448), or a separate
  // source with 96 bytes per sector.
  bool subInterleaved = false;
  ByteSource *subSrc = nullptr;
  uint64_t subOffset = 0;
  // The stored sectors run to the end of `src`, whose size is not known yet
  // (ECM indexing in the background).  `count` is then only an upper bound;
  // the source ends reads at the real end.  resolve() finds the real count:
  // size / stride - startFrame.
  bool lazy = false;
  uint32_t startFrame = 0;
  std::string leftoverNote; // appended to "N bytes left over after the last whole sector"
};

class SegmentedImage : public DiscImage {
public:
  std::optional<Sector> readSector(uint32_t lba) override {
    const Segment *seg = find(lba);
    if (!seg)
      return std::nullopt;
    Sector s;
    const uint32_t k = lba - seg->lba;
    const uint64_t off = seg->offset + uint64_t(k) * seg->stride;
    switch (seg->storage) {
    case Storage::Raw:
      if (!seg->src->read(off, s.raw, 2352))
        return std::nullopt;
      break;
    case Storage::Mode1Cooked: {
      uint8_t d[2048];
      if (!seg->src->read(off, d, 2048))
        return std::nullopt;
      sector::buildMode1(s.raw, lba, d);
      break;
    }
    case Storage::Mode2Cooked: {
      uint8_t d[2048];
      if (!seg->src->read(off, d, 2048))
        return std::nullopt;
      sector::buildMode2Form1(s.raw, lba, d);
      break;
    }
    case Storage::Mode2_2336: {
      uint8_t d[2336];
      if (!seg->src->read(off, d, 2336))
        return std::nullopt;
      sector::buildFromMode2_2336(s.raw, lba, d);
      break;
    }
    case Storage::Zero:
      std::memset(s.raw, 0, sizeof s.raw);
      if (!seg->audio) {
        static const uint8_t zeros[2048] = {};
        sector::buildMode2Form1(s.raw, lba, zeros);
      }
      break;
    }
    return s;
  }

  bool hasSubchannel() const override { return hasSub_; }

  bool readSubchannel(uint32_t lba, uint8_t *out) override {
    const Segment *seg = find(lba);
    if (!seg)
      return false;
    const uint32_t k = lba - seg->lba;
    if (seg->subInterleaved)
      return seg->src->read(seg->offset + uint64_t(k) * seg->stride + 2352, out, 96);
    if (seg->subSrc)
      return seg->subSrc->read(seg->subOffset + uint64_t(k) * 96, out, 96);
    return false;
  }

  // Building.
  ByteSource *own(std::unique_ptr<ByteSource> s) {
    sources_.push_back(std::move(s));
    return sources_.back().get();
  }
  // Nothing past kMaxDiscSectors: a crafted or non-CD image can't make
  // lba + count wrap.
  void add(Segment s) {
    if (s.lba >= kMaxDiscSectors || s.count == 0)
      return;
    if (uint64_t(s.lba) + s.count > kMaxDiscSectors) {
      warn(fmt::format("the image is larger than a CD; sectors past {} are ignored",
                       kMaxDiscSectors));
      s.count = kMaxDiscSectors - s.lba;
    }
    segments_.push_back(s);
  }
  // A segment running to the end of a source whose size is not known yet.
  void addLazy(Segment s, uint32_t startFrame, std::string note) {
    s.lazy = true;
    s.startFrame = startFrame;
    s.leftoverNote = std::move(note);
    s.count = s.lba < kMaxDiscSectors ? kMaxDiscSectors - s.lba : 0;
    pending_ = true;
    add(s);
  }
  void finish() {
    std::sort(segments_.begin(), segments_.end(),
              [](const Segment &a, const Segment &b) { return a.lba < b.lba; });
    for (const auto &s : segments_)
      if (s.subInterleaved || s.subSrc)
        hasSub_ = true;
    if (!pending_)
      layoutTracks(nullptr);
  }
  bool resolved() const override { return !pending_ || resolvedFlag_.load(); }
  std::string error() const override {
    resolve();
    return error_;
  }
  void setFormat(std::string f) { format_ = std::move(f); }
  std::vector<DiscTrack> &tracks() { return tracks_; }
  void warn(std::string w) { warnings_.push_back(std::move(w)); }
  void addFile(const std::string &f) { files_.push_back(f); }
  void setCooked() { cooked_ = true; }

protected:
  // Waits for the lazy sources' sizes (once) and finishes the layout.
  void resolve() const override {
    if (!pending_)
      return;
    std::call_once(once_, [this] {
      const_cast<SegmentedImage *>(this)->layoutTracks(this);
      resolvedFlag_ = true;
    });
  }

private:
  // Total sectors, track lengths and size-dependent warnings.  `lazy` is
  // non-null when segments_ holds lazy segments to be sized.
  void layoutTracks(const SegmentedImage *lazy) {
    totalSectors_ = 0;
    for (const auto &s : segments_) {
      uint32_t count = s.count;
      if (lazy && s.lazy) {
        const uint64_t bytes = s.src->size();
        if (const std::string e = s.src->error(); !e.empty() && error_.empty())
          error_ = e;
        if (bytes % s.stride)
          warnings_.push_back(fmt::format("{}: {} bytes left over after the last whole sector ({})",
                                          s.src->name(), bytes % s.stride, s.leftoverNote));
        const uint64_t frames = bytes / s.stride;
        const uint64_t room = s.lba < kMaxDiscSectors ? kMaxDiscSectors - s.lba : 0;
        const uint64_t have = frames > s.startFrame ? frames - s.startFrame : 0;
        if (have > room)
          warnings_.push_back(fmt::format("the image is larger than a CD; sectors past {} are ignored",
                                          kMaxDiscSectors));
        count = uint32_t(std::min(have, room));
      }
      totalSectors_ = std::max(totalSectors_, s.lba + count);
    }
    // Track lengths run to the next track's pregap (or the disc end).
    for (size_t i = 0; i < tracks_.size(); ++i) {
      const auto &n = tracks_[std::min(i + 1, tracks_.size() - 1)];
      const uint32_t end = i + 1 < tracks_.size()
                               ? (n.start > n.pregap ? n.start - n.pregap : 0)
                               : totalSectors_;
      tracks_[i].length = end > tracks_[i].start ? end - tracks_[i].start : 0;
    }
  }

  const Segment *find(uint32_t lba) {
    if (last_ < segments_.size()) {
      const auto &s = segments_[last_];
      if (lba >= s.lba && lba < s.lba + s.count)
        return &s;
    }
    for (size_t i = 0; i < segments_.size(); ++i) {
      const auto &s = segments_[i];
      if (lba >= s.lba && lba < s.lba + s.count) {
        last_ = i;
        return &s;
      }
    }
    return nullptr;
  }

  std::vector<std::unique_ptr<ByteSource>> sources_;
  std::vector<Segment> segments_;
  size_t last_ = 0;
  bool hasSub_ = false;
  bool pending_ = false; // has lazy segments; layoutTracks() runs in resolve()
  mutable std::once_flag once_;
  mutable std::atomic<bool> resolvedFlag_{false};
  std::string error_;
};

const std::string kCookedWarning =
    "2048-byte ISO image: sector headers, XA subheaders and Form 2 sectors "
    "(XA audio, STR movie audio) are not in this format. Vagrant Story needs "
    "them: dump the disc as BIN/CUE (raw 2352-byte sectors) or CHD";

// --- raw images without a descriptor ----------------------------------------

struct RawLayout {
  uint32_t stride;
  Storage storage;
};

// Finds "CD001" at sector 16 for each candidate layout.
std::optional<RawLayout> probeRaw(ByteSource &src) {
  struct Cand {
    uint32_t stride;
    uint32_t dataOff;
    Storage storage;
  };
  static const Cand cands[] = {
      {2352, 24, Storage::Raw},        // Mode 2 raw
      {2352, 16, Storage::Raw},        // Mode 1 raw
      {2048, 0, Storage::Mode2Cooked}, // cooked
      {2336, 8, Storage::Mode2_2336},  // Mode 2, no sync/header
  };
  for (const auto &c : cands) {
    char id[6] = {};
    if (src.read(uint64_t(16) * c.stride + c.dataOff, id, 6) &&
        std::memcmp(id + 1, "CD001", 5) == 0)
      return RawLayout{c.stride, c.storage};
  }
  return std::nullopt;
}

std::unique_ptr<DiscImage> openRaw(const fs::path &path, std::string *error) {
  auto src = openByteSource(path, error);
  if (!src || !sourceOk(*src, error))
    return nullptr;
  const bool lazy = src->lazySize();
  auto img = std::make_unique<SegmentedImage>();
  bool ecm = false, cso = false;
  {
    ImageStream in(path, std::ios::binary);
    char m[4] = {};
    ecm = in.read(m, 4) && std::memcmp(m, "ECM\0", 4) == 0;
    cso = !ecm && std::memcmp(m, "CISO", 4) == 0;
  }
  RawLayout layout{2352, Storage::Raw};
  if (auto l = probeRaw(*src)) {
    layout = *l;
  } else if (src->size() % 2352 != 0 && src->size() % 2048 == 0) {
    layout = {2048, Storage::Mode2Cooked};
  }
  std::string fmtName = ecm ? "ECM" : cso ? "CSO" : "raw";
  if (layout.storage == Storage::Mode2Cooked) {
    fmtName += " ISO (2048 bytes/sector)";
    img->setCooked();
    img->warn(kCookedWarning);
  } else if (layout.storage == Storage::Mode2_2336) {
    fmtName += " (2336 bytes/sector)";
  } else {
    fmtName += " BIN (2352 bytes/sector)";
  }
  img->setFormat(fmtName);
  Segment s;
  s.lba = 0;
  s.stride = layout.stride;
  s.storage = layout.storage;
  if (lazy) {
    // Do not wait for the whole ECM index; the size is found on demand.
    s.src = img->own(std::move(src));
    img->addLazy(s, 0, "truncated or padded image?");
  } else {
    const uint64_t size = src->size();
    if (size % layout.stride)
      img->warn(fmt::format("{}: {} bytes left over after the last whole sector "
                            "(truncated or padded image?)",
                            path.filename().string(), size % layout.stride));
    s.count = uint32_t(size / layout.stride);
    s.src = img->own(std::move(src));
    img->add(s);
  }
  DiscTrack t;
  t.number = 1;
  t.kind = TrackKind::Mode2;
  t.file = path.filename().string();
  img->tracks().push_back(t);
  img->addFile(path.filename().string());
  img->finish();
  return img;
}

// --- CUE sheets ---------------------------------------------------------------

// Splits a cue line into tokens; quoted strings are one token.
std::vector<std::string> tokenize(const std::string &line) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < line.size()) {
    while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
      ++i;
    if (i >= line.size())
      break;
    if (line[i] == '"') {
      const size_t end = line.find('"', i + 1);
      out.push_back(line.substr(i + 1, end == std::string::npos ? std::string::npos
                                                                : end - i - 1));
      i = end == std::string::npos ? line.size() : end + 1;
    } else {
      size_t j = i;
      while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j])))
        ++j;
      out.push_back(line.substr(i, j - i));
      i = j;
    }
  }
  return out;
}

std::optional<uint32_t> parseMsf(const std::string &s) {
  unsigned m = 0, sec = 0, f = 0;
  char c1 = 0, c2 = 0;
  std::istringstream in(s);
  // Minutes stop at 99 (a CD's MSF range), so the product can't overflow;
  // "-1" reads as a huge unsigned and fails the same check.
  if (!(in >> m >> c1 >> sec >> c2 >> f) || c1 != ':' || c2 != ':' || m > 99 || sec >= 60 ||
      f >= 75)
    return std::nullopt;
  return uint32_t(m) * 60 * 75 + sec * 75 + f;
}

struct CueTrack {
  int number = 0;
  std::string mode; // upper-case, as written
  int fileIndex = -1;
  std::map<int, uint32_t> index; // index number -> frame within the file
  uint32_t pregap = 0;           // PREGAP (not stored in the file)
  uint32_t postgap = 0;
};

struct CueFile {
  std::string name;
  std::string type;
};

bool modeInfo(const std::string &mode, uint32_t &stride, Storage &storage, TrackKind &kind) {
  kind = TrackKind::Mode2;
  if (mode == "AUDIO") {
    stride = 2352, storage = Storage::Raw, kind = TrackKind::Audio;
  } else if (mode == "MODE1/2352") {
    stride = 2352, storage = Storage::Raw, kind = TrackKind::Mode1;
  } else if (mode == "MODE1/2048") {
    stride = 2048, storage = Storage::Mode1Cooked, kind = TrackKind::Mode1;
  } else if (mode == "MODE2/2352" || mode == "CDI/2352") {
    stride = 2352, storage = Storage::Raw;
  } else if (mode == "MODE2/2336" || mode == "CDI/2336") {
    stride = 2336, storage = Storage::Mode2_2336;
  } else if (mode == "MODE2/2048") {
    stride = 2048, storage = Storage::Mode2Cooked;
  } else if (mode == "CDG") {
    stride = 2448, storage = Storage::Raw, kind = TrackKind::Audio;
  } else {
    return false;
  }
  return true;
}

std::unique_ptr<DiscImage> openCue(const fs::path &cuePath, std::string *error) {
  std::ifstream in(cuePath, std::ios::binary);
  if (!in.is_open()) {
    if (error)
      *error = fmt::format("can't open {}", cuePath.string());
    return nullptr;
  }
  const std::string cueName = cuePath.filename().string();
  std::vector<CueFile> files;
  std::vector<CueTrack> tracks;
  std::string line;
  int lineNo = 0;
  auto fail = [&](const std::string &msg) -> std::unique_ptr<DiscImage> {
    if (error)
      *error = fmt::format("{} line {}: {}", cueName, lineNo, msg);
    return nullptr;
  };
  while (std::getline(in, line)) {
    ++lineNo;
    if (lineNo == 1 && line.size() >= 3 && uint8_t(line[0]) == 0xEF &&
        uint8_t(line[1]) == 0xBB && uint8_t(line[2]) == 0xBF)
      line.erase(0, 3); // UTF-8 BOM
    auto tok = tokenize(line);
    if (tok.empty())
      continue;
    const std::string kw = [&] {
      std::string k = tok[0];
      for (auto &c : k)
        c = char(std::toupper(static_cast<unsigned char>(c)));
      return k;
    }();
    auto upper = [](std::string s) {
      for (auto &c : s)
        c = char(std::toupper(static_cast<unsigned char>(c)));
      return s;
    };
    if (kw == "FILE") {
      if (tok.size() < 2)
        return fail("FILE without a file name");
      CueFile f;
      if (tok.size() >= 3) {
        // Unquoted names with spaces: everything up to the type.
        f.type = upper(tok.back());
        std::string name = tok[1];
        for (size_t i = 2; i + 1 < tok.size(); ++i)
          name += " " + tok[i];
        f.name = name;
      } else {
        f.name = tok[1];
        f.type = "BINARY";
      }
      files.push_back(f);
    } else if (kw == "TRACK") {
      if (tok.size() < 3)
        return fail("TRACK needs a number and a mode");
      if (files.empty())
        return fail("TRACK before any FILE");
      CueTrack t;
      t.number = std::atoi(tok[1].c_str());
      t.mode = upper(tok[2]);
      t.fileIndex = int(files.size()) - 1;
      uint32_t stride;
      Storage st;
      TrackKind kind;
      if (!modeInfo(t.mode, stride, st, kind))
        return fail(fmt::format("unsupported track mode '{}'", tok[2]));
      tracks.push_back(t);
    } else if (kw == "INDEX") {
      if (tracks.empty() || tok.size() < 3)
        continue;
      auto msf = parseMsf(tok[2]);
      if (!msf)
        return fail(fmt::format("bad INDEX time '{}'", tok[2]));
      tracks.back().index[std::atoi(tok[1].c_str())] = *msf;
    } else if (kw == "PREGAP") {
      if (!tracks.empty() && tok.size() >= 2)
        if (auto msf = parseMsf(tok[1]))
          tracks.back().pregap = *msf;
    } else if (kw == "POSTGAP") {
      if (!tracks.empty() && tok.size() >= 2)
        if (auto msf = parseMsf(tok[1]))
          tracks.back().postgap = *msf;
    }
    // REM, CATALOG, FLAGS, ISRC, TITLE, PERFORMER, SONGWRITER, CDTEXTFILE:
    // nothing the drive needs.
  }
  if (tracks.empty()) {
    if (error)
      *error = fmt::format("{}: no TRACK entries (not a cue sheet?)", cueName);
    return nullptr;
  }

  auto img = std::make_unique<SegmentedImage>();
  img->setFormat(files.size() > 1 ? fmt::format("BIN/CUE ({} files)", files.size())
                                  : "BIN/CUE");
  img->addFile(cueName);
  const fs::path dir = cuePath.parent_path();

  // Open each file.
  std::vector<ByteSource *> sources(files.size(), nullptr);
  bool ecm = false;
  for (size_t i = 0; i < files.size(); ++i) {
    const auto &f = files[i];
    auto resolved = detail::resolveFile(dir, f.name);
    if (!resolved && files.size() == 1) {
      // A renamed image: the only .bin (or .bin.ecm) with the cue's name.
      for (const char *ext : {".bin", ".img", ".bin.ecm"})
        if (!resolved)
          resolved = detail::resolveFile(dir, cuePath.stem().string() + ext);
    }
    if (!resolved) {
      if (error)
        *error = fmt::format("{}: can't find \"{}\" (named by its FILE line) in {}",
                             cueName, f.name, dir.empty() ? "." : dir.string());
      return nullptr;
    }
    if (resolved->filename().string() != detail::utf8Path(f.name).filename().string())
      img->warn(fmt::format("{}: FILE \"{}\" resolved to {}", cueName, f.name,
                            resolved->filename().string()));
    if (f.type != "BINARY" && f.type != "MOTOROLA")
      return fail(fmt::format("\"{}\" is a {} file; only BINARY track files "
                              "are supported (convert the image to BIN/CUE or CHD)",
                              f.name, f.type));
    auto src = openByteSource(*resolved, error);
    if (!src || !sourceOk(*src, error))
      return nullptr;
    if (src->lazySize() || src->size() != fs::file_size(*resolved))
      ecm = true; // decoded (ECM) stream
    img->addFile(resolved->filename().string());
    sources[i] = img->own(std::move(src));
  }
  if (ecm)
    img->setFormat(img->format() + " (ECM)");

  // Lay the files out on the disc one after another.  Within a file, track
  // starts are the INDEX times; PREGAP adds unstored sectors.
  size_t lastFile = 0;
  for (size_t ti = 0; ti < tracks.size(); ++ti)
    if (tracks[ti].fileIndex >= 0)
      lastFile = std::max(lastFile, size_t(tracks[ti].fileIndex));
  int64_t fileBase = 0; // disc LBA of the file's first byte
  int64_t shift = 0;    // PREGAP sectors inserted so far in this file
  for (size_t fi = 0; fi < files.size(); ++fi) {
    std::vector<size_t> inFile;
    for (size_t ti = 0; ti < tracks.size(); ++ti)
      if (tracks[ti].fileIndex == int(fi))
        inFile.push_back(ti);
    if (inFile.empty())
      continue;
    uint32_t stride0, strideI;
    Storage st;
    TrackKind kind;
    modeInfo(tracks[inFile[0]].mode, stride0, st, kind);
    // The last file's size can stay unknown while an ECM is still being
    // indexed; nothing is laid out after it.
    const bool lazyFile = fi == lastFile && sources[fi]->lazySize();
    if (!lazyFile && !sourceOk(*sources[fi], error, true))
      return nullptr; // an ECM file whose size is needed here and is damaged
    const uint64_t bytes = lazyFile ? 0 : sources[fi]->size();
    const uint32_t fileFrames = lazyFile ? kMaxDiscSectors : uint32_t(bytes / stride0);
    if (!lazyFile && bytes % stride0)
      img->warn(fmt::format("{}: {} bytes left over after the last whole sector "
                            "(truncated or padded file?)",
                            sources[fi]->name(), bytes % stride0));
    // Track 1 starting part-way into its file: what comes before is the
    // lead-in pregap, before LBA 0.
    if (fi == 0) {
      const auto &t1 = tracks[inFile[0]];
      auto it = t1.index.find(1);
      fileBase = it != t1.index.end() ? -int64_t(it->second) : 0;
    }
    shift = 0;
    for (size_t k = 0; k < inFile.size(); ++k) {
      const CueTrack &t = tracks[inFile[k]];
      modeInfo(t.mode, strideI, st, kind);
      if (strideI != stride0)
        return fail(fmt::format("track {} mixes sector sizes inside \"{}\"; "
                                "not supported",
                                t.number, files[fi].name));
      const uint32_t idx1 = t.index.count(1) ? t.index.at(1)
                            : t.index.count(0) ? t.index.at(0)
                                               : 0;
      const uint32_t idx0 = t.index.count(0) ? t.index.at(0) : idx1;
      uint32_t endFrame = fileFrames;
      if (k + 1 < inFile.size()) {
        const CueTrack &n = tracks[inFile[k + 1]];
        endFrame = n.index.count(0) ? n.index.at(0)
                   : n.index.count(1) ? n.index.at(1)
                                      : fileFrames;
      }
      endFrame = std::min(endFrame, fileFrames);
      DiscTrack dt;
      dt.number = uint8_t(t.number);
      dt.kind = kind;
      dt.file = sources[fi]->name();
      // Unstored pregap.
      if (t.pregap) {
        Segment z;
        z.lba = uint32_t(std::max<int64_t>(0, fileBase + shift + idx0));
        z.count = t.pregap;
        z.storage = Storage::Zero;
        z.audio = kind == TrackKind::Audio;
        img->add(z);
        shift += t.pregap;
      }
      dt.start = uint32_t(std::max<int64_t>(0, fileBase + shift + idx1));
      dt.pregap = t.pregap + (idx1 - std::min(idx0, idx1));
      // Stored sectors of this track (from INDEX 00 when present).
      int64_t first = fileBase + shift + idx0;
      int64_t skip = first < 0 ? -first : 0;
      if (endFrame > idx0 + skip) {
        Segment s;
        s.lba = uint32_t(first + skip);
        s.count = uint32_t(endFrame - idx0 - skip);
        s.src = sources[fi];
        s.offset = uint64_t(idx0 + skip) * stride0;
        s.stride = stride0;
        s.storage = st;
        s.audio = kind == TrackKind::Audio;
        if (stride0 == 2448)
          s.stride = 2448; // CDG: subchannel after each sector
        if (lazyFile && k + 1 == inFile.size())
          img->addLazy(s, uint32_t(idx0 + skip), "truncated or padded file?");
        else
          img->add(s);
      }
      if (st == Storage::Mode2Cooked || st == Storage::Mode1Cooked) {
        img->setCooked();
      }
      img->tracks().push_back(dt);
    }
    fileBase += shift + fileFrames;
  }
  if (img->cooked())
    img->warn(kCookedWarning);
  img->finish();
  return img;
}

// --- CloneCD ------------------------------------------------------------------

std::unique_ptr<DiscImage> openCcd(const fs::path &ccdPath, std::string *error) {
  std::ifstream in(ccdPath, std::ios::binary);
  if (!in.is_open()) {
    if (error)
      *error = fmt::format("can't open {}", ccdPath.string());
    return nullptr;
  }
  struct T {
    int mode = 2;
    std::optional<uint32_t> idx0, idx1;
  };
  std::map<int, T> tracks;
  std::string section, line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    if (line.empty())
      continue;
    if (line[0] == '[') {
      section = lower(line);
      continue;
    }
    auto eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string key = lower(line.substr(0, eq));
    const std::string val = line.substr(eq + 1);
    if (section.rfind("[track ", 0) == 0) {
      const int n = std::atoi(section.c_str() + 7);
      auto &t = tracks[n];
      const long v = std::strtol(val.c_str(), nullptr, 0);
      if (key == "mode")
        t.mode = int(v);
      else if (key == "index 0")
        t.idx0 = uint32_t(v);
      else if (key == "index 1")
        t.idx1 = uint32_t(v);
    }
  }
  const std::string stem = ccdPath.stem().string();
  const fs::path dir = ccdPath.parent_path();
  auto imgPath = detail::resolveFile(dir, stem + ".img");
  if (!imgPath) {
    if (error)
      *error = fmt::format("{}: can't find its image file {}.img", ccdPath.filename().string(), stem);
    return nullptr;
  }
  auto src = openByteSource(*imgPath, error);
  if (!src || !sourceOk(*src, error))
    return nullptr;
  auto img = std::make_unique<SegmentedImage>();
  img->setFormat("CloneCD (CCD/IMG)");
  img->addFile(ccdPath.filename().string());
  img->addFile(imgPath->filename().string());
  Segment s;
  const auto subPath = detail::resolveFile(dir, stem + ".sub");
  // A .sub is checked against the image length, which needs the size now.
  const bool lazy = src->lazySize() && !subPath;
  if (!lazy) {
    if (!sourceOk(*src, error, true))
      return nullptr;
    s.count = uint32_t(src->size() / 2352);
    if (src->size() % 2352)
      img->warn(fmt::format("{}: {} bytes left over after the last whole sector",
                            imgPath->filename().string(), src->size() % 2352));
  }
  s.src = img->own(std::move(src));
  if (subPath) {
    std::string err;
    if (auto sub = openByteSource(*subPath, &err)) {
      if (sub->size() < uint64_t(s.count) * 96)
        img->warn(fmt::format("{} is shorter than the image; subchannel ignored",
                              subPath->filename().string()));
      else {
        s.subSrc = img->own(std::move(sub));
        img->setFormat("CloneCD (CCD/IMG/SUB)");
        img->addFile(subPath->filename().string());
      }
    }
  }
  if (lazy)
    img->addLazy(s, 0, "image");
  else
    img->add(s);
  for (const auto &[n, t] : tracks) {
    DiscTrack dt;
    dt.number = uint8_t(n);
    dt.kind = t.mode == 0 ? TrackKind::Audio : t.mode == 1 ? TrackKind::Mode1 : TrackKind::Mode2;
    dt.start = t.idx1.value_or(t.idx0.value_or(0));
    dt.pregap = t.idx0 && *t.idx0 < dt.start ? dt.start - *t.idx0 : 0;
    dt.file = img->files()[1];
    img->tracks().push_back(dt);
  }
  if (img->tracks().empty()) {
    DiscTrack dt;
    dt.number = 1;
    dt.file = img->files()[1];
    img->tracks().push_back(dt);
    img->warn(fmt::format("{}: no [TRACK] sections; assuming one data track",
                          ccdPath.filename().string()));
  }
  img->finish();
  return img;
}

// --- Alcohol 120% MDS/MDF -----------------------------------------------------

uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t le64(const uint8_t *p) { return uint64_t(le32(p)) | uint64_t(le32(p + 4)) << 32; }

std::unique_ptr<DiscImage> openMds(const fs::path &mdsPath, std::string *error) {
  const std::string mdsName = mdsPath.filename().string();
  std::vector<uint8_t> d;
  {
    std::ifstream in(mdsPath, std::ios::binary);
    if (!in.is_open()) {
      if (error)
        *error = fmt::format("can't open {}", mdsPath.string());
      return nullptr;
    }
    d.assign(std::istreambuf_iterator<char>(in), {});
  }
  auto bad = [&](const char *what) -> std::unique_ptr<DiscImage> {
    if (error)
      *error = fmt::format("{}: {} (not an Alcohol MDS file, or damaged)", mdsName, what);
    return nullptr;
  };
  if (d.size() < 0x58 || std::memcmp(d.data(), "MEDIA DESCRIPTOR", 16) != 0)
    return bad("no MEDIA DESCRIPTOR signature");
  if (d[0x10] >= 2)
    return bad("MDS version 2 (MDX/encrypted) isn't supported");
  const uint16_t sessions = le16(&d[0x14]);
  const uint32_t sessOff = le32(&d[0x50]);
  // Offsets are compared as 64-bit: a crafted 0xFFFFFFF0 must not wrap.
  if (uint64_t(sessOff) + 24 > d.size() || sessions == 0)
    return bad("session block out of range");

  auto img = std::make_unique<SegmentedImage>();
  img->setFormat("Alcohol (MDS/MDF)");
  img->addFile(mdsName);
  if (sessions > 1)
    img->warn(fmt::format("{}: {} sessions; only the first is used", mdsName, sessions));
  const uint8_t *sess = &d[sessOff];
  const uint8_t numBlocks = sess[10];
  const uint32_t trackOff = le32(sess + 20);
  std::map<std::string, ByteSource *> opened;
  for (uint32_t b = 0; b < numBlocks; ++b) {
    const size_t o = size_t(trackOff) + size_t(b) * 80;
    if (o + 80 > d.size())
      return bad("track block out of range");
    const uint8_t *t = &d[o];
    const uint8_t point = t[4];
    if (point == 0 || point > 99)
      continue; // A0/A1/A2 lead-in entries
    const uint8_t mode = t[0];
    const uint8_t subMode = t[1];
    const uint32_t extraOff = le32(t + 0x0C);
    const uint16_t sectorSize = le16(t + 0x10);
    const uint32_t startSector = le32(t + 0x24);
    const uint64_t startOffset = le64(t + 0x28);
    const uint32_t numFiles = le32(t + 0x30);
    const uint32_t fileOff = le32(t + 0x34);
    uint32_t pregap = 0, length = 0;
    if (extraOff && uint64_t(extraOff) + 8 <= d.size()) {
      pregap = le32(&d[extraOff]);
      length = le32(&d[extraOff + 4]);
    }
    if (numFiles == 0 || uint64_t(fileOff) + 16 > d.size())
      return bad("track without a data file");
    if (startSector > kMaxDiscSectors || length > kMaxDiscSectors ||
        uint64_t(startSector) + length > kMaxDiscSectors)
      return bad("track larger than a CD");
    const uint32_t nameOff = le32(&d[fileOff]);
    const bool wide = d[fileOff + 4] != 0;
    std::string name;
    for (size_t p = nameOff; p < d.size();) {
      const uint16_t c = wide ? (p + 1 < d.size() ? le16(&d[p]) : 0) : d[p];
      if (!c)
        break;
      name += c < 0x80 ? char(c) : '_';
      p += wide ? 2 : 1;
    }
    if (name.empty() || name == "*.mdf" || name == "*.MDF")
      name = mdsPath.stem().string() + ".mdf";
    ByteSource *src = nullptr;
    if (auto it = opened.find(name); it != opened.end()) {
      src = it->second;
    } else {
      auto p = detail::resolveFile(mdsPath.parent_path(), name);
      if (!p) {
        if (error)
          *error = fmt::format("{}: can't find its data file {}", mdsName, name);
        return nullptr;
      }
      auto s = openByteSource(*p, error);
      if (!s || !sourceOk(*s, error, true))
        return nullptr;
      img->addFile(p->filename().string());
      src = img->own(std::move(s));
      opened[name] = src;
    }
    TrackKind kind = TrackKind::Mode2;
    Storage st = Storage::Raw;
    switch (mode & 0x0F) {
    case 0x09: kind = TrackKind::Audio; break; // 0xA9
    case 0x0A: kind = TrackKind::Mode1; break; // 0xAA
    default: break;                            // 0xAB..0xAD: Mode 2
    }
    if (sectorSize == 2048) {
      st = kind == TrackKind::Mode1 ? Storage::Mode1Cooked : Storage::Mode2Cooked;
      img->setCooked();
    } else if (sectorSize == 2336) {
      st = Storage::Mode2_2336;
    } else if (sectorSize != 2352 && sectorSize != 2448) {
      return bad("unsupported sector size");
    }
    if (length == 0 && sectorSize)
      length = uint32_t(std::min<uint64_t>(
          (src->size() - std::min<uint64_t>(src->size(), startOffset)) / sectorSize,
          kMaxDiscSectors - startSector));
    Segment s;
    s.lba = startSector;
    s.count = length;
    s.src = src;
    s.offset = startOffset;
    s.stride = sectorSize;
    s.storage = st;
    s.audio = kind == TrackKind::Audio;
    s.subInterleaved = sectorSize == 2448 && subMode != 0;
    // Clip to what the file holds.
    const uint64_t avail = src->size() > startOffset ? (src->size() - startOffset) / sectorSize : 0;
    if (avail < s.count) {
      img->warn(fmt::format("{}: track {} is {} sectors short", src->name(), point,
                            s.count - avail));
      s.count = uint32_t(avail);
    }
    img->add(s);
    DiscTrack dt;
    dt.number = point;
    dt.kind = kind;
    dt.start = startSector;
    dt.pregap = point == 1 ? 0 : pregap; // track 1's 150-sector lead-in is before LBA 0
    dt.file = src->name();
    img->tracks().push_back(dt);
  }
  if (img->tracks().empty())
    return bad("no tracks");
  if (img->cooked())
    img->warn(kCookedWarning);
  img->finish();
  return img;
}

// --- DiscJuggler CDI ------------------------------------------------------------

// Layout, from the public descriptions of the format (the cdirip / cdi2iso
// write-ups; no code copied from any GPL implementation):
//   The file is the track data, back to back, then a descriptor.  The last
//   8 bytes are u32 version (0x80000004 = v2, 0x80000005 = v3,
//   0x80000006 = v3.5/v4) and u32 descriptor position (absolute; for
//   v3.5/v4 it is the distance from the end of the file).
//   Descriptor: u16 sessions; per session u16 tracks, the tracks, then
//   12 bytes (+1 after v2) of session trailer.  Per track: (v3+: u32, and 8
//   more bytes if it is non-zero), two identical 10-byte start marks,
//   4 bytes, u8 name length + name, 19 bytes, (u32 0x80000000 -> 8 more),
//   2 bytes, u32 pregap, u32 length, 6 bytes, u32 mode (0 audio, 1 Mode 1,
//   2 Mode 2), 12 bytes, u32 start LBA, u32 total length (pregap included),
//   16 bytes, u32 sector size code (0 = 2048, 1 = 2336, 2 = 2352, 3 = 2368,
//   4 = 2448), 29 bytes, then (v3+) 5 bytes and a u32 that, when it is
//   0xFFFFFFFF, is followed by 78 more.
// Every track's data (pregap first) follows the previous track's.  The first
// track's pregap is stored but is the lead-in gap (LBA -150 ..), so it is
// skipped; later pregaps stay in the disc.

struct CdiReader {
  ByteSource &src;
  uint64_t pos;
  uint64_t end; // end of the readable descriptor
  bool ok = true;
  bool skip(uint64_t n) {
    if (!ok || n > end - pos)
      return ok = false;
    pos += n;
    return true;
  }
  bool bytes(void *dst, size_t n) {
    if (!ok || n > end - pos || !src.read(pos, dst, n))
      return ok = false;
    pos += n;
    return true;
  }
  uint32_t num(size_t n) {
    uint8_t b[4] = {};
    if (!bytes(b, n))
      return 0;
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  }
  uint32_t u32() { return num(4); }
  uint32_t u16() { return num(2); }
  uint32_t u8() { return num(1); }
};

std::unique_ptr<DiscImage> openCdi(const fs::path &path, std::string *error) {
  const std::string name = path.filename().string();
  auto bad = [&](const std::string &why) -> std::unique_ptr<DiscImage> {
    if (error)
      *error = fmt::format("{}: {}", name, why);
    return nullptr;
  };
  auto srcp = detail::openFile(path, error);
  if (!srcp)
    return nullptr;
  const uint64_t fsize = srcp->size();
  uint8_t tail[8];
  if (fsize < 16 || !srcp->read(fsize - 8, tail, 8))
    return bad("not a CDI file (too small)");
  auto rd32 = [](const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
  };
  const uint32_t version = rd32(tail);
  const uint32_t hdrPos = rd32(tail + 4);
  if (version != 0x80000004 && version != 0x80000005 && version != 0x80000006)
    return bad("not a DiscJuggler CDI image (unknown version code)");
  const bool v2 = version == 0x80000004;
  uint64_t descPos = hdrPos;
  if (version == 0x80000006) {
    if (hdrPos > fsize)
      return bad("CDI descriptor offset is outside the file");
    descPos = fsize - hdrPos;
  }
  if (hdrPos == 0 || descPos + 2 > fsize - 8)
    return bad("CDI descriptor offset is outside the file");

  CdiReader r{*srcp, descPos, fsize - 8};
  struct T {
    uint32_t pregap, total, mode, sizeCode;
  };
  std::vector<T> trk;
  const uint32_t sessions = r.u16();
  if (!r.ok || sessions == 0 || sessions > 99)
    return bad("CDI descriptor lists no usable sessions");
  for (uint32_t s = 0; s < sessions && r.ok; ++s) {
    const uint32_t n = r.u16();
    if (!r.ok || n > 99)
      return bad("CDI session claims more than 99 tracks (damaged?)");
    for (uint32_t i = 0; i < n && r.ok; ++i) {
      if (!v2) {
        if (r.u32() != 0)
          r.skip(8);
      }
      uint8_t m1[10] = {}, m2[10] = {};
      r.bytes(m1, 10);
      r.bytes(m2, 10);
      if (!r.ok || std::memcmp(m1, m2, 10) != 0)
        return bad("CDI track header is damaged (start marks differ)");
      r.skip(4);
      r.skip(r.u8());
      r.skip(19);
      if (r.u32() == 0x80000000u)
        r.skip(8);
      r.skip(2);
      T t{};
      t.pregap = r.u32();
      r.u32(); // length
      r.skip(6);
      t.mode = r.u32();
      r.skip(12);
      r.u32(); // start LBA
      t.total = r.u32();
      r.skip(16);
      t.sizeCode = r.u32();
      r.skip(29);
      if (!v2) {
        r.skip(5);
        if (r.u32() == 0xFFFFFFFFu)
          r.skip(78);
      }
      if (r.ok)
        trk.push_back(t);
    }
    if (s + 1 < sessions)
      r.skip(v2 ? 12 : 13);
  }
  if (!r.ok)
    return bad("CDI descriptor is truncated");
  if (trk.empty())
    return bad("CDI descriptor is damaged or has no tracks");
  if (sessions > 1)
    return bad("multi-session CDI images aren't supported (PlayStation discs are "
               "single-session)");

  auto img = std::make_unique<SegmentedImage>();
  img->setFormat(fmt::format("CDI v{}", version == 0x80000004   ? "2"
                                        : version == 0x80000005 ? "3"
                                                                : "3.5/4"));
  static const uint32_t strides[] = {2048, 2336, 2352, 2368, 2448};
  uint64_t file = 0; // byte position of the next track's data
  uint64_t lba = 0;  // disc position of the next stored sector
  bool first = true;
  uint8_t number = 0;
  ByteSource *src = img->own(std::move(srcp));
  for (const T &t : trk) {
    if (t.sizeCode > 4 || t.mode > 2)
      return bad(fmt::format("CDI track {} has an unknown mode or sector size", number + 1));
    const uint32_t stride = strides[t.sizeCode];
    if (t.total < t.pregap || t.total > kMaxDiscSectors)
      return bad(fmt::format("CDI track {} has an impossible length", number + 1));
    const bool audio = t.mode == 0;
    if (audio && t.sizeCode < 2)
      return bad(fmt::format("CDI audio track {} has a data sector size", number + 1));
    if (file + uint64_t(t.total) * stride > descPos)
      return bad(fmt::format("CDI track {} runs past the end of the data "
                             "(truncated?)",
                             number + 1));
    DiscTrack dt;
    dt.number = ++number;
    dt.kind = audio ? TrackKind::Audio : t.mode == 1 ? TrackKind::Mode1 : TrackKind::Mode2;
    dt.file = name;
    Segment s;
    s.src = src;
    s.stride = stride;
    s.audio = audio;
    s.storage = audio || stride >= 2352 ? Storage::Raw
                : stride == 2336        ? Storage::Mode2_2336
                : t.mode == 1           ? Storage::Mode1Cooked
                                        : Storage::Mode2Cooked;
    uint64_t skipSectors = 0;
    if (first) {
      skipSectors = t.pregap; // lead-in gap: not part of the addressable disc
      dt.start = 0;
      dt.pregap = 0;
    } else {
      dt.start = uint32_t(std::min<uint64_t>(lba + t.pregap, kMaxDiscSectors));
      dt.pregap = t.pregap;
    }
    s.lba = uint32_t(std::min<uint64_t>(lba, kMaxDiscSectors));
    s.offset = file + skipSectors * stride;
    s.count = uint32_t(t.total - skipSectors);
    img->add(s);
    if (s.storage == Storage::Mode1Cooked || s.storage == Storage::Mode2Cooked)
      img->setCooked();
    lba += t.total - skipSectors;
    file += uint64_t(t.total) * stride;
    first = false;
    img->tracks().push_back(dt);
  }
  img->addFile(name);
  if (img->cooked())
    img->warn(kCookedWarning);
  img->finish();
  if (img->getTotalSectors() == 0)
    return bad("CDI image holds no sectors");
  return img;
}

bool hasMagic(const fs::path &p, const char *magic, size_t n) {
  ImageStream in(p, std::ios::binary);
  std::vector<char> buf(n);
  return in.read(buf.data(), std::streamsize(n)) && std::memcmp(buf.data(), magic, n) == 0;
}

std::optional<fs::path> sibling(const fs::path &p, const char *ext) {
  return detail::resolveFile(p.parent_path(), p.stem().string() + ext);
}

} // namespace

std::unique_ptr<DiscImage> DiscImage::open(const fs::path &path, std::string *error) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    if (error)
      *error = fmt::format("{}: no such file", path.string());
    return nullptr;
  }
  const std::string ext = lower(path.extension().string());
  if (ext == ".cue")
    return openCue(path, error);
  if (ext == ".ccd")
    return openCcd(path, error);
  if (ext == ".mds")
    return openMds(path, error);
  if (ext == ".chd" || hasMagic(path, "MComprHD", 8))
    return detail::openChd(path, error);
  if (ext == ".pbp" || hasMagic(path, "\0PBP", 4))
    return detail::openPbp(path, error);
  if ((ext == ".cso" || ext == ".ciso") && !hasMagic(path, "CISO", 4)) {
    if (error)
      *error = fmt::format("{}: not a CSO file (no CISO signature)", path.filename().string());
    return nullptr;
  }
  if (ext == ".cdi")
    return openCdi(path, error);
  if (ext == ".img")
    if (auto ccd = sibling(path, ".ccd"))
      return openCcd(*ccd, error);
  if (ext == ".mdf")
    if (auto mds = sibling(path, ".mds"))
      return openMds(*mds, error);
  static const std::map<std::string, const char *> later = {
      {".nrg", "Nero NRG"},        {".zso", "ZSO"},
      {".zip", "ZIP archive"},     {".7z", "7-Zip archive"},
      {".rar", "RAR archive"},     {".m3u", "M3U playlist"},
      {".mdx", "Alcohol MDX"},     {".toc", "cdrdao TOC"},
  };
  if (auto it = later.find(ext); it != later.end()) {
    if (error)
      *error = fmt::format("{}: {} images aren't supported yet; use BIN/CUE, CHD, "
                           "CCD, MDS, ECM, PBP, CSO, CDI or ISO (extract archives first)",
                           path.filename().string(), it->second);
    return nullptr;
  }
  return openRaw(path, error);
}

} // namespace ps1::cdrom
