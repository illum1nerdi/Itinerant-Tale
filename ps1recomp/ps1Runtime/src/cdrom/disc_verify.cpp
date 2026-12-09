#include "runtime/cdrom/disc_verify.h"
#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/exe_extractor.h"
#include "runtime/cdrom/iso9660.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <set>
#include <sstream>
#include <toml.hpp>

namespace fs = std::filesystem;

namespace ps1::cdrom {

// --- hashes -------------------------------------------------------------------

uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len) {
  static const auto table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c >> 1) ^ ((c & 1) ? 0xEDB88320u : 0);
      t[i] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (size_t i = 0; i < len; ++i)
    crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xFF];
  return ~crc;
}

// SHA-1 per FIPS 180-4.
Sha1::Sha1() : h_{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0} {}

static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void Sha1::block(const uint8_t *p) {
  uint32_t w[80];
  for (int i = 0; i < 16; ++i)
    w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 |
           uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
  for (int i = 16; i < 80; ++i)
    w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
  for (int i = 0; i < 80; ++i) {
    uint32_t f, k;
    if (i < 20)
      f = (b & c) | (~b & d), k = 0x5A827999;
    else if (i < 40)
      f = b ^ c ^ d, k = 0x6ED9EBA1;
    else if (i < 60)
      f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
    else
      f = b ^ c ^ d, k = 0xCA62C1D6;
    const uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d, d = c, c = rol(b, 30), b = a, a = t;
  }
  h_[0] += a, h_[1] += b, h_[2] += c, h_[3] += d, h_[4] += e;
}

void Sha1::update(const uint8_t *data, size_t len) {
  total_ += len;
  if (bufLen_) {
    const size_t n = std::min(len, 64 - bufLen_);
    std::memcpy(buf_ + bufLen_, data, n);
    bufLen_ += n, data += n, len -= n;
    if (bufLen_ == 64)
      block(buf_), bufLen_ = 0;
  }
  if (bufLen_)
    return; // still filling the partial block
  while (len >= 64)
    block(data), data += 64, len -= 64;
  std::memcpy(buf_, data, len);
  bufLen_ = len;
}

std::string Sha1::hexDigest() {
  const uint64_t bits = total_ * 8;
  const uint8_t one = 0x80, zero = 0;
  update(&one, 1);
  while (bufLen_ != 56)
    update(&zero, 1);
  uint8_t len[8];
  for (int i = 0; i < 8; ++i)
    len[i] = uint8_t(bits >> (56 - 8 * i));
  update(len, 8);
  std::string out;
  for (uint32_t v : h_)
    out += fmt::format("{:08x}", v);
  return out;
}

// --- known dumps ----------------------------------------------------------------

namespace {

std::string upper(std::string s) {
  for (auto &c : s)
    c = char(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

uint32_t parseHex32(const std::string &s) { return uint32_t(std::stoul(s, nullptr, 16)); }

} // namespace

std::optional<DumpDb> DumpDb::load(const fs::path &path, std::string *error) {
  try {
    const auto t = toml::parse(path);
    DumpDb db;
    db.game = toml::find_or<std::string>(t, "game", "");
    if (t.contains("dump")) {
      for (const auto &d : toml::find(t, "dump").as_array()) {
        KnownDump k;
        k.name = toml::find<std::string>(d, "name");
        k.serial = upper(toml::find<std::string>(d, "serial"));
        if (d.contains("other_serials"))
          for (const auto &s : toml::find<std::vector<std::string>>(d, "other_serials"))
            k.otherSerials.push_back(upper(s));
        k.sectors = toml::find<uint32_t>(d, "sectors");
        k.crc32 = parseHex32(toml::find<std::string>(d, "crc32"));
        k.sha1 = toml::find<std::string>(d, "sha1");
        k.libcrypt = toml::find_or<bool>(d, "libcrypt", false);
        db.dumps.push_back(std::move(k));
      }
    }
    if (t.contains("areas"))
      for (const auto &[k, v] : toml::find(t, "areas").as_table())
        db.areas[upper(k)] = v.as_string();
    if (t.contains("files"))
      for (const auto &[serial, tbl] : toml::find(t, "files").as_table())
        for (const auto &[file, crc] : tbl.as_table())
          db.files[upper(serial)][file] = parseHex32(crc.as_string());
    return db;
  } catch (const std::exception &e) {
    if (error)
      *error = fmt::format("{}: {}", path.string(), e.what());
    return std::nullopt;
  }
}

bool DumpDb::knowsSerial(const std::string &serial) const {
  for (const auto &d : dumps) {
    if (d.serial == serial)
      return true;
    for (const auto &s : d.otherSerials)
      if (s == serial)
        return true;
  }
  return false;
}

std::string DumpDb::serialList() const {
  std::set<std::string> s;
  for (const auto &d : dumps)
    s.insert(d.serial);
  std::string out;
  for (const auto &x : s)
    out += (out.empty() ? "" : ", ") + x;
  return out;
}

// --- identification -------------------------------------------------------------

std::string serialFromBootPath(const std::string &boot) {
  // "cdrom:\SLUS_010.40;1" or "SLUS_010.40" -> "SLUS-01040"
  std::string b = boot;
  if (auto p = b.find_last_of("\\/:"); p != std::string::npos)
    b = b.substr(p + 1);
  if (auto p = b.find(';'); p != std::string::npos)
    b = b.substr(0, p);
  std::string letters, digits;
  for (char c : b) {
    if (std::isalpha(static_cast<unsigned char>(c)) && digits.empty())
      letters += char(std::toupper(static_cast<unsigned char>(c)));
    else if (std::isdigit(static_cast<unsigned char>(c)))
      digits += c;
  }
  if (letters.empty() || digits.empty())
    return upper(b);
  return letters + "-" + digits;
}

DiscIdentity identify(SectorReader &disc) {
  DiscIdentity id;
  Iso9660Parser iso(disc);
  if (!iso.initialize())
    return id;
  id.filesystem = true;
  ExeExtractor exe(disc, iso);
  if (auto boot = exe.getBootExecutablePath()) {
    id.bootPath = *boot;
    id.serial = serialFromBootPath(*boot);
  }
  return id;
}

std::vector<DiscFile> listFiles(SectorReader &disc) {
  std::vector<DiscFile> out;
  Iso9660Parser iso(disc);
  if (!iso.initialize())
    return out;
  std::set<uint32_t> seen;
  std::function<void(uint32_t, uint32_t, const std::string &, int)> walk =
      [&](uint32_t lba, uint32_t len, const std::string &prefix, int depth) {
        if (depth > 16 || !seen.insert(lba).second)
          return;
        for (const auto &e : iso.readDirectory(lba, len)) {
          if (e.name == "." || e.name == "..")
            continue;
          const std::string p = prefix.empty() ? e.name : prefix + "/" + e.name;
          if (e.is_directory)
            walk(e.extent_lba, e.data_length, p, depth + 1);
          else
            out.push_back({p, e.extent_lba, (e.data_length + 2047) / 2048});
        }
      };
  walk(iso.getRootLba(), iso.getRootLength(), "", 0);
  return out;
}

const char *verdictName(Verdict v) {
  switch (v) {
  case Verdict::Good: return "good";
  case Verdict::BadDump: return "bad dump";
  case Verdict::UnknownRelease: return "unknown release";
  case Verdict::WrongDisc: return "wrong disc";
  case Verdict::NotPlayable: return "not playable";
  }
  return "?";
}

std::optional<Verdict> verdictFromName(const std::string &name) {
  for (Verdict v : {Verdict::Good, Verdict::BadDump, Verdict::UnknownRelease,
                    Verdict::WrongDisc, Verdict::NotPlayable})
    if (name == verdictName(v))
      return v;
  return std::nullopt;
}

std::string imageCacheKey(const DiscImage &disc, const fs::path &image) {
  auto stamp = [](const fs::path &p) {
    std::error_code e1, e2, e3;
    const auto abs = fs::absolute(p, e1);
    const auto size = fs::file_size(p, e2);
    const auto mtime = fs::last_write_time(p, e3).time_since_epoch().count();
    return fmt::format("{}|{}|{}", e1 ? p.generic_string() : abs.generic_string(),
                       e2 ? 0 : uint64_t(size), e3 ? 0 : int64_t(mtime));
  };
  // files() are names in the image's directory (cue/ccd/mds sheets only
  // resolve files there); the image itself is always the first.
  std::string key = stamp(image);
  for (const auto &name : disc.files()) {
    const fs::path p = image.parent_path() / detail::utf8Path(name);
    if (p.filename() != image.filename())
      key += "|" + stamp(p);
  }
  return key;
}

bool hasSubchannelSidecar(const fs::path &image) {
  std::error_code ec;
  for (const char *ext : {".sbi", ".SBI", ".sub", ".SUB"}) {
    fs::path p = image;
    p.replace_extension(ext);
    if (fs::is_regular_file(p, ec))
      return true;
  }
  return false;
}

// --- verification ---------------------------------------------------------------

namespace {

std::string joinNames(const std::vector<std::string> &names, size_t max) {
  std::string out;
  for (size_t i = 0; i < names.size() && i < max; ++i)
    out += (i ? ", " : "") + names[i];
  if (names.size() > max)
    out += fmt::format(" and {} more", names.size() - max);
  return out;
}

std::string areasOf(const std::vector<std::string> &files, const DumpDb &db) {
  std::set<std::string> areas;
  for (const auto &f : files) {
    const auto slash = f.find('/');
    const std::string top = upper(slash == std::string::npos ? "" : f.substr(0, slash));
    if (!f.empty() && f[0] == '(')
      areas.insert("data outside the file system");
    else if (auto it = db.areas.find(top.empty() ? upper(f) : top); it != db.areas.end())
      areas.insert(it->second);
    else if (top.empty())
      areas.insert("boot files");
  }
  std::string out;
  for (const auto &a : areas)
    out += (out.empty() ? "" : ", ") + a;
  return out;
}

} // namespace

VerifyReport verifyDisc(DiscImage &disc, const DumpDb &db, const VerifyOptions &opt) {
  VerifyReport r;
  const std::string game = db.game.empty() ? "the game" : db.game;
  r.id = identify(disc);
  if (!r.id.filesystem) {
    r.verdict = Verdict::WrongDisc;
    r.summary = "not a PlayStation data disc (no ISO 9660 file system)";
    return r;
  }
  if (r.id.serial.empty()) {
    r.verdict = Verdict::WrongDisc;
    r.summary = "no SYSTEM.CNF boot executable: not a PlayStation game disc";
    return r;
  }
  if (!db.dumps.empty() && !db.knowsSerial(r.id.serial)) {
    r.verdict = Verdict::WrongDisc;
    r.summary = fmt::format("this disc is {} ({}), not {} (expected {})", r.id.serial,
                            r.id.bootPath, game, db.serialList());
    return r;
  }
  for (const auto &d : db.dumps)
    if (d.serial == r.id.serial ||
        std::find(d.otherSerials.begin(), d.otherSerials.end(), r.id.serial) !=
            d.otherSerials.end()) {
      r.match = &d;
      break;
    }
  if (disc.cooked()) {
    r.verdict = Verdict::NotPlayable;
    r.summary = fmt::format("{} is a 2048-byte-per-sector image: the XA audio and "
                            "movie sectors {} needs are not in it; use a raw "
                            "BIN/CUE (2352 bytes per sector) or a CHD made from one",
                            disc.files().empty() ? "the image" : disc.files().front(),
                            game);
    return r;
  }

  // Data track: everything up to the end of track 1, and never more than a
  // CD holds (the owner table below is sized by it).
  uint32_t end = std::min({disc.getTotalSectors(), kMaxDiscSectors, opt.maxSectors});
  if (!disc.tracks().empty()) {
    const auto &t1 = disc.tracks().front();
    end = uint32_t(std::min<uint64_t>(end, uint64_t(t1.start) + t1.length));
  }
  auto files = listFiles(disc);
  std::vector<int32_t> owner(end, -1);
  for (size_t i = 0; i < files.size(); ++i)
    for (uint64_t l = files[i].lba; l < uint64_t(files[i].lba) + files[i].sectors && l < end;
         ++l)
      if (owner[l] < 0)
        owner[l] = int32_t(i);
  // Sectors outside every file (system area, directories, data the game
  // reads by sector number) are checked as ranges.
  for (uint32_t lba = 0; lba < end;) {
    if (owner[lba] >= 0) {
      ++lba;
      continue;
    }
    uint32_t last = lba;
    while (last + 1 < end && owner[last + 1] < 0)
      ++last;
    const int32_t idx = int32_t(files.size());
    files.push_back({fmt::format("(sectors {}-{})", lba, last), lba, last - lba + 1});
    for (uint32_t l = lba; l <= last; ++l)
      owner[l] = idx;
    lba = last + 1;
  }
  const std::map<std::string, uint32_t> *known = nullptr;
  if (r.match)
    if (auto it = db.files.find(r.match->serial); it != db.files.end())
      known = &it->second;
  std::vector<uint32_t> fileCrc(files.size(), 0);
  std::vector<uint8_t> fileBad(files.size(), 0);
  uint32_t crc = 0;
  Sha1 sha;
  std::set<std::string> badOutside;
  for (uint32_t lba = 0; lba < end; ++lba) {
    if (opt.progress && (lba & 0x3FFF) == 0 && !opt.progress(lba, end)) {
      r.verdict = Verdict::UnknownRelease;
      r.summary = "verification stopped";
      return r;
    }
    auto s = disc.readSector(lba);
    const int32_t o = owner[lba];
    if (!s) {
      ++r.unreadable;
      if (o >= 0)
        fileBad[size_t(o)] = 1;
      Sector zero{};
      crc = crc32Update(crc, zero.raw, 2352);
      sha.update(zero.raw, 2352);
      continue;
    }
    crc = crc32Update(crc, s->raw, 2352);
    sha.update(s->raw, 2352);
    if (o >= 0)
      fileCrc[size_t(o)] = crc32Update(fileCrc[size_t(o)], s->raw, 2352);
    if (sector::checkEdc(s->raw) == sector::EdcCheck::Bad) {
      ++r.edcErrors;
      if (o >= 0)
        fileBad[size_t(o)] = 1;
      else
        badOutside.insert(lba < 16 ? "system area" : "directory/unused sectors");
    }
  }
  r.sectors = end;
  r.crc32 = crc;
  r.sha1 = sha.hexDigest();
  if (opt.wantFileCrcs)
    for (size_t i = 0; i < files.size(); ++i)
      r.fileCrcs[files[i].path] = fileCrc[i];

  for (const auto &d : db.dumps)
    if (d.sha1 == r.sha1 && d.crc32 == r.crc32 && d.sectors == r.sectors) {
      r.match = &d;
      r.verdict = Verdict::Good;
      r.summary = fmt::format("verified good dump: {} ({}), CRC-32 {:08x}", d.name, d.serial,
                              r.crc32);
      break;
    }

  // Which files differ.
  for (size_t i = 0; i < files.size(); ++i) {
    bool bad = fileBad[i] != 0;
    if (known && r.verdict != Verdict::Good) {
      auto it = known->find(files[i].path);
      if (it == known->end() || it->second != fileCrc[i])
        bad = true;
    }
    if (bad)
      r.badFiles.push_back(files[i].path);
  }
  if (known && r.verdict != Verdict::Good) {
    std::set<std::string> present;
    for (const auto &f : files)
      present.insert(f.path);
    for (const auto &[path, c] : *known)
      if (!present.count(path))
        r.badFiles.push_back(path + " (missing)");
  }

  if (r.verdict == Verdict::Good) {
    if (r.match->libcrypt)
      r.details.push_back(fmt::format(
          "this PAL disc is LibCrypt-protected; LibCrypt (.sbi files and "
          "subchannel data) isn't supported yet, so the game may hang or "
          "misbehave where it checks the protection{}",
          disc.hasSubchannel() || opt.sidecarSubchannel
              ? " (the subchannel data found with the image isn't used yet)"
              : ""));
    return r;
  }

  if (r.match && r.sectors != r.match->sectors)
    r.details.push_back(fmt::format("the image has {} data sectors; {} has {} ({})",
                                    r.sectors, r.match->name, r.match->sectors,
                                    r.sectors < r.match->sectors ? "truncated image"
                                                                 : "extra data"));
  if (r.unreadable)
    r.details.push_back(fmt::format("{} sectors could not be read (damaged file or "
                                    "compressed block)",
                                    r.unreadable));
  if (r.edcErrors)
    r.details.push_back(fmt::format("{} sectors fail their error check (EDC)", r.edcErrors));
  for (const auto &b : badOutside)
    r.details.push_back(fmt::format("errors outside files: {}", b));

  const bool damaged = r.edcErrors || r.unreadable || !r.badFiles.empty() ||
                       (r.match && r.sectors != r.match->sectors);
  if (damaged) {
    r.verdict = Verdict::BadDump;
    if (!r.badFiles.empty())
      r.summary = fmt::format("bad or modified dump{}: differs in {} file{}: {}{}",
                              r.match ? " of " + r.match->name : "", r.badFiles.size(),
                              r.badFiles.size() == 1 ? "" : "s", joinNames(r.badFiles, 8),
                              [&] {
                                const auto a = areasOf(r.badFiles, db);
                                return a.empty() ? std::string()
                                                 : " (likely problems in " + a + ")";
                              }());
    else
      r.summary = fmt::format("bad dump{}: CRC-32 {:08x} doesn't match",
                              r.match ? " of " + r.match->name : "", r.crc32);
  } else {
    r.verdict = Verdict::UnknownRelease;
    r.summary = fmt::format("unknown release of {} ({}): CRC-32 {:08x} SHA-1 {} is not "
                            "in the table, but no sector errors were found",
                            game, r.id.serial, r.crc32, r.sha1);
  }
  return r;
}

// --- background verification ----------------------------------------------------

namespace {

void printReport(const VerifyReport &r, bool cached) {
  const bool good = r.verdict == Verdict::Good;
  std::FILE *out = good ? stdout : stderr;
  fmt::print(out, "[disc] {}{}: {}\n", good ? "" : "WARNING: ",
             cached ? "verification (cached)" : "verification", r.summary);
  for (const auto &d : r.details)
    fmt::print(out, "[disc]   {}\n", d);
}

} // namespace

namespace {

std::optional<VerifyReport> readCachedVerdict(const fs::path &cacheFile, const std::string &key) {
  std::ifstream in(cacheFile);
  std::string line;
  while (std::getline(in, line)) {
    auto tab = line.find('\t');
    if (tab == std::string::npos || line.substr(0, tab) != key)
      continue;
    VerifyReport r;
    std::istringstream fields(line.substr(tab + 1));
    std::string verdict;
    std::getline(fields, verdict, '\t');
    const auto v = verdictFromName(verdict);
    if (!v)
      continue; // an older or damaged entry: verify again
    r.verdict = *v;
    std::getline(fields, r.summary, '\t');
    for (std::string d; std::getline(fields, d, '\t');)
      r.details.push_back(d);
    return r;
  }
  return std::nullopt;
}

void writeCachedVerdict(const fs::path &cacheFile, const std::string &key, const VerifyReport &r) {
  std::error_code ec;
  if (!cacheFile.parent_path().empty())
    fs::create_directories(cacheFile.parent_path(), ec);
  std::ofstream out(cacheFile, std::ios::app);
  if (out) {
    out << key << '\t' << verdictName(r.verdict) << '\t' << r.summary;
    for (const auto &d : r.details)
      out << '\t' << d;
    out << '\n';
  }
}

} // namespace

std::optional<VerifyReport> verifyImageNow(const fs::path &image, const DumpDb &db,
                                           const fs::path &cacheFile,
                                           const VerifyOptions &options) {
  try {
    std::string err;
    auto disc = DiscImage::open(image, &err);
    if (!disc)
      return std::nullopt;
    const std::string key = imageCacheKey(*disc, image);
    if (auto cached = readCachedVerdict(cacheFile, key))
      return cached;
    VerifyOptions opt = options;
    opt.sidecarSubchannel = hasSubchannelSidecar(image);
    auto r = verifyDisc(*disc, db, opt);
    writeCachedVerdict(cacheFile, key, r);
    return r;
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

bool noticeDismissed(const fs::path &noticeFile, const std::string &key) {
  std::ifstream in(noticeFile);
  for (std::string line; std::getline(in, line);)
    if (line == key)
      return true;
  return false;
}

void dismissNotice(const fs::path &noticeFile, const std::string &key) {
  if (noticeDismissed(noticeFile, key))
    return;
  std::error_code ec;
  if (!noticeFile.parent_path().empty())
    fs::create_directories(noticeFile.parent_path(), ec);
  std::ofstream out(noticeFile, std::ios::app);
  if (out)
    out << key << '\n';
}

std::optional<BackgroundVerifier::Outcome> BackgroundVerifier::takeOutcome() {
  std::lock_guard<std::mutex> lock(outMu_);
  auto o = std::move(outcome_);
  outcome_.reset();
  return o;
}

BackgroundVerifier::~BackgroundVerifier() {
  stop_ = true;
  if (thread_.joinable())
    thread_.join();
}

void BackgroundVerifier::start(const fs::path &image, DumpDb db, const fs::path &cacheFile) {
  if (thread_.joinable())
    return;
  thread_ = std::thread([this, image, db = std::move(db), cacheFile] {
    // Verification is advisory: nothing it meets (a damaged image, a full
    // disk, bad_alloc) may take the game down with std::terminate.
    try {
      run(image, db, cacheFile);
    } catch (const std::exception &e) {
      fmt::print(stderr, "[disc] verification stopped: {}\n", e.what());
    } catch (...) {
      fmt::print(stderr, "[disc] verification stopped: unknown error\n");
    }
    done_ = true;
  });
}

void BackgroundVerifier::run(const fs::path &image, const DumpDb &db,
                             const fs::path &cacheFile) {
  {
    std::string err;
    auto disc = DiscImage::open(image, &err);
    if (!disc) {
      fmt::print(stderr, "[disc] verification: {}\n", err);
      return;
    }
    const std::string key = imageCacheKey(*disc, image);
    if (auto cached = readCachedVerdict(cacheFile, key)) {
      printReport(*cached, true);
      std::lock_guard<std::mutex> lock(outMu_);
      outcome_ = Outcome{cached->verdict, cached->summary, key};
      return;
    }
    VerifyOptions opt;
    opt.sidecarSubchannel = hasSubchannelSidecar(image);
    opt.progress = [this](uint32_t, uint32_t) { return !stop_.load(); };
    const auto r = verifyDisc(*disc, db, opt);
    if (stop_)
      return;
    printReport(r, false);
    writeCachedVerdict(cacheFile, key, r);
    std::lock_guard<std::mutex> lock(outMu_);
    outcome_ = Outcome{r.verdict, r.summary, key};
  }
}

} // namespace ps1::cdrom
