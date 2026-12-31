// ps1Runtime -- texture dumping and replacement; see runtime/gpu/texture_replace.h.

#include <runtime/gpu/texture_replace.h>
#include <runtime/gpu/model_replace.h>

#include <SDL.h>
#include <fmt/format.h>
#include <miniz.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace fs = std::filesystem;

namespace ps1::gpu::texrep {

namespace {

uint32_t be32(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

uint64_t mix64(uint64_t h) {
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

std::vector<uint8_t> readFile(const fs::path &path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// The folders packs live in: PS1_TEXTURE_PACKS_DIR, then texture_packs/ and
// assets/texture_packs/ beside the executable or a few levels up (a build
// tree), then in the working directory.
std::vector<fs::path> packRoots() {
  std::vector<fs::path> roots;
  if (const char *e = std::getenv("PS1_TEXTURE_PACKS_DIR"); e && *e)
    roots.emplace_back(e);
  std::string base;
  if (char *b = SDL_GetBasePath()) {
    base = b;
    SDL_free(b);
  }
  for (const char *up : {"", "../", "../../", "../../../", "../../../../"}) {
    roots.emplace_back(base + up + "texture_packs");
    roots.emplace_back(base + up + "assets/texture_packs");
    roots.emplace_back(base + up + "game_assets/texture_packs");
  }
  roots.emplace_back("texture_packs");
  roots.emplace_back("assets/texture_packs");
  roots.emplace_back("game_assets/texture_packs");
  return roots;
}

} // namespace

// --- PNG ---------------------------------------------------------------------

bool decodePng(std::span<const uint8_t> file, RgbaImage &out, std::string &err) {
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (file.size() < 8 || !std::equal(sig, sig + 8, file.begin())) {
    err = "not a PNG";
    return false;
  }
  std::vector<uint8_t> z, plte, trns;
  int w = 0, h = 0, depth = 0, type = -1, interlace = 0;
  for (size_t p = 8; p + 12 <= file.size();) {
    const uint32_t len = be32(&file[p]);
    if (p + 12 + len > file.size()) {
      err = "truncated chunk";
      return false;
    }
    const std::string t(reinterpret_cast<const char *>(&file[p + 4]), 4);
    const uint8_t *d = &file[p + 8];
    if (t == "IHDR" && len >= 13) {
      w = static_cast<int>(be32(d));
      h = static_cast<int>(be32(d + 4));
      depth = d[8];
      type = d[9];
      interlace = d[12];
    } else if (t == "PLTE") {
      plte.assign(d, d + len);
    } else if (t == "tRNS") {
      trns.assign(d, d + len);
    } else if (t == "IDAT") {
      z.insert(z.end(), d, d + len);
    } else if (t == "IEND") {
      break;
    }
    p += 12 + len;
  }
  if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
    err = "bad size";
    return false;
  }
  if (depth != 8 || interlace != 0) {
    err = "only 8-bit, non-interlaced PNGs";
    return false;
  }
  int ch = 0;
  switch (type) {
  case 0: ch = 1; break;
  case 2: ch = 3; break;
  case 3: ch = 1; break;
  case 4: ch = 2; break;
  case 6: ch = 4; break;
  default: err = "unknown colour type"; return false;
  }
  const size_t stride = static_cast<size_t>(w) * ch;
  std::vector<uint8_t> raw((stride + 1) * h);
  mz_ulong rawLen = static_cast<mz_ulong>(raw.size());
  if (mz_uncompress(raw.data(), &rawLen, z.data(), static_cast<mz_ulong>(z.size())) != MZ_OK ||
      rawLen != raw.size()) {
    err = "bad image data";
    return false;
  }
  // Undo the PNG spec's five row filters.
  std::vector<uint8_t> px(stride * h);
  for (int y = 0; y < h; ++y) {
    const uint8_t f = raw[y * (stride + 1)];
    const uint8_t *src = &raw[y * (stride + 1) + 1];
    uint8_t *row = &px[y * stride];
    const uint8_t *up = y ? &px[(y - 1) * stride] : nullptr;
    for (size_t i = 0; i < stride; ++i) {
      const int a = i >= static_cast<size_t>(ch) ? row[i - ch] : 0;
      const int b = up ? up[i] : 0;
      const int c = (up && i >= static_cast<size_t>(ch)) ? up[i - ch] : 0;
      int v = src[i];
      switch (f) {
      case 0: break;
      case 1: v += a; break;
      case 2: v += b; break;
      case 3: v += (a + b) / 2; break;
      case 4: {
        const int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b),
                  pc = std::abs(pp - c);
        v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
        break;
      }
      default: err = "bad filter"; return false;
      }
      row[i] = static_cast<uint8_t>(v);
    }
  }
  out.w = w;
  out.h = h;
  out.rgba.resize(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
    uint8_t *o = &out.rgba[i * 4];
    const uint8_t *s = &px[i * ch];
    switch (type) {
    case 0: o[0] = o[1] = o[2] = s[0]; o[3] = 255; break;
    case 4: o[0] = o[1] = o[2] = s[0]; o[3] = s[1]; break;
    case 2: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 255; break;
    case 6: std::memcpy(o, s, 4); break;
    case 3: {
      const size_t k = s[0];
      if (k * 3 + 2 >= plte.size()) {
        err = "palette index out of range";
        return false;
      }
      o[0] = plte[k * 3];
      o[1] = plte[k * 3 + 1];
      o[2] = plte[k * 3 + 2];
      o[3] = k < trns.size() ? trns[k] : 255;
      break;
    }
    }
  }
  return true;
}

std::vector<uint8_t> encodePng(const RgbaImage &img) {
  size_t len = 0;
  void *png = tdefl_write_image_to_png_file_in_memory_ex(img.rgba.data(), img.w, img.h, 4, &len,
                                                         6, 0);
  if (!png)
    return {};
  std::vector<uint8_t> out(static_cast<uint8_t *>(png), static_cast<uint8_t *>(png) + len);
  mz_free(png);
  return out;
}

// --- keys --------------------------------------------------------------------

uint64_t hashWords(const uint16_t *p, size_t n, uint64_t seed) {
  uint64_t h = mix64(seed ^ 0x9E3779B97F4A7C15ull ^ n);
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    const uint64_t w = uint64_t(p[i]) | uint64_t(p[i + 1]) << 16 | uint64_t(p[i + 2]) << 32 |
                       uint64_t(p[i + 3]) << 48;
    h = (h ^ mix64(w + i)) * 0x100000001B3ull;
  }
  for (; i < n; ++i)
    h = (h ^ (p[i] + 0x10000ull * i)) * 0x100000001B3ull;
  return mix64(h);
}

uint64_t texKey(uint64_t sourceHash, int depth) {
  return mix64(sourceHash + 0x51ED270B27ull * static_cast<uint64_t>(depth + 1));
}

std::string keyName(const Key &k) { return fmt::format("{:016x}_{:08x}", k.tex, k.clut); }

bool parseKeyName(const std::string &stem, Key &k, bool &anyClut) {
  auto hex = [](const std::string &s, uint64_t &v) {
    if (s.empty() || s.size() > 16)
      return false;
    v = 0;
    for (char c : s) {
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                             : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0)
        return false;
      v = v << 4 | static_cast<uint64_t>(d);
    }
    return true;
  };
  uint64_t t = 0, c = 0;
  if (stem.size() == 16 && hex(stem, t)) {
    k = {t, 0};
    anyClut = true;
    return true;
  }
  if (stem.size() == 25 && stem[16] == '_' && hex(stem.substr(0, 16), t) &&
      hex(stem.substr(17), c)) {
    k = {t, static_cast<uint32_t>(c)};
    anyClut = false;
    return true;
  }
  return false;
}

// --- sources -----------------------------------------------------------------

void Tracker::reset() {
  src_.clear();
  ++gen_;
}

void Tracker::restore(std::vector<Source> list) {
  std::erase_if(list, [](const Source &s) {
    return s.w <= 0 || s.h <= 0 || s.x < 0 || s.y < 0 || s.w > 1024 - s.x || s.h > 512 - s.y;
  });
  if (list.size() > 2048)
    list.erase(list.begin(), list.end() - 2048);
  src_ = std::move(list);
  ++gen_;
}

void Tracker::add(const uint16_t *vram, int x, int y, int w, int h) {
  if (w <= 0 || h <= 0)
    return;
  // A rect that wraps around VRAM's edge is no source (none seen), but it
  // still overwrote what was under it.
  if (x < 0 || y < 0 || x + w > 1024 || y + h > 512) {
    invalidate(x, y, w, h);
    invalidate(x - 1024, y, w, h);
    invalidate(x, y - 512, w, h);
    invalidate(x - 1024, y - 512, w, h);
    return;
  }
  addHashed(x, y, w, h, hashRect(vram + static_cast<size_t>(y) * 1024 + x, 1024, w, h));
}

uint64_t Tracker::hashRect(const uint16_t *p, size_t stride, int w, int h) {
  uint64_t hv = hashWords(nullptr, 0, static_cast<uint64_t>(w) << 32 | static_cast<uint64_t>(h));
  for (int j = 0; j < h; ++j)
    hv = hashWords(p + static_cast<size_t>(j) * stride, static_cast<size_t>(w), hv);
  return hv;
}

void Tracker::addHashed(int x, int y, int w, int h, uint64_t hv) {
  if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > 1024 || y + h > 512)
    return;
  std::erase_if(src_, [&](const Source &s) {
    return s.x >= x && s.y >= y && s.x + s.w <= x + w && s.y + s.h <= y + h;
  });
  // Bounded: the oldest go first (a long session of per-frame uploads to
  // ever-new places).
  if (src_.size() >= 2048)
    src_.erase(src_.begin(), src_.begin() + 256);
  src_.push_back({x, y, w, h, hv});
  ++gen_;
}

void Tracker::invalidate(int x, int y, int w, int h) {
  const size_t before = src_.size();
  std::erase_if(src_, [&](const Source &s) {
    return s.x < x + w && x < s.x + s.w && s.y < y + h && y < s.y + s.h;
  });
  if (src_.size() != before)
    ++gen_;
}

bool Tracker::overwritten(const Source *s) const {
  for (size_t i = static_cast<size_t>(s - src_.data()) + 1; i < src_.size(); ++i) {
    const Source &n = src_[i];
    if (n.x < s->x + s->w && s->x < n.x + n.w && n.y < s->y + s->h && s->y < n.y + n.h)
      return true;
  }
  return false;
}

bool Tracker::overlaps(int x, int y, int w, int h) const {
  for (const Source &s : src_)
    if (s.x < x + w && x < s.x + s.w && s.y < y + h && y < s.y + s.h)
      return true;
  return false;
}

const Tracker::Source *Tracker::find(int x0, int y0, int x1, int y1) const {
  for (auto it = src_.rbegin(); it != src_.rend(); ++it) {
    const Source &s = *it;
    if (s.x > x1 || s.x + s.w <= x0 || s.y > y1 || s.y + s.h <= y0)
      continue; // apart
    if (s.x <= x0 && s.y <= y0 && s.x + s.w > x1 && s.y + s.h > y1)
      return &s;
    return nullptr; // a newer source covers part of the region
  }
  return nullptr;
}

// --- the controller ------------------------------------------------------------

struct Controller::Worker {
  std::mutex mu;
  std::condition_variable cv, idle;
  std::deque<std::pair<fs::path, RgbaImage>> jobs;
  bool stop = false, busy = false;
  std::thread th;
  Worker() {
    th = std::thread([this] {
      for (;;) {
        std::pair<fs::path, RgbaImage> job;
        {
          std::unique_lock<std::mutex> lk(mu);
          cv.wait(lk, [&] { return stop || !jobs.empty(); });
          if (jobs.empty()) {
            idle.notify_all();
            return;
          }
          job = std::move(jobs.front());
          jobs.pop_front();
          busy = true;
        }
        const std::vector<uint8_t> png = encodePng(job.second);
        std::error_code ec;
        fs::create_directories(job.first.parent_path(), ec);
        const fs::path tmp = fs::path(job.first).concat(".tmp");
        {
          std::ofstream f(tmp, std::ios::binary);
          f.write(reinterpret_cast<const char *>(png.data()),
                  static_cast<std::streamsize>(png.size()));
        }
        fs::rename(tmp, job.first, ec);
        std::lock_guard<std::mutex> lk(mu);
        busy = false;
        if (jobs.empty())
          idle.notify_all();
      }
    });
  }
  ~Worker() {
    {
      std::lock_guard<std::mutex> lk(mu);
      stop = true;
    }
    cv.notify_all();
    th.join();
  }
};

// Pack decoding: a few worker threads running queued jobs (an index, a PNG).
struct Controller::Decoder {
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::function<void()>> jobs;
  bool held = false; // under mu
  std::vector<std::thread> th;
  Decoder() {
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    const unsigned n = std::clamp(hw / 4, 1u, 4u);
    for (unsigned i = 0; i < n; ++i)
      th.emplace_back([this] {
        for (;;) {
          std::function<void()> job;
          {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return !held && !jobs.empty(); });
            job = std::move(jobs.front());
            jobs.pop_front();
          }
          job();
        }
      });
  }
  void hold(bool on) {
    {
      std::lock_guard<std::mutex> lk(mu);
      held = on;
    }
    cv.notify_all();
  }
  void push(std::function<void()> f) {
    {
      std::lock_guard<std::mutex> lk(mu);
      jobs.push_back(std::move(f));
    }
    cv.notify_one();
  }
};

// The writer and the decoders start with the controller, so the game thread
// (queueDump, find) and the main thread (flush) never race to create them.
Controller::Controller()
    : worker_(std::make_unique<Worker>()), decoder_(std::make_unique<Decoder>()) {
  if (const char *e = std::getenv("PS1_TEXTURE_PACK_SYNC"); e && *e && std::strcmp(e, "0") != 0)
    async_.store(false);
}
Controller::~Controller() {
  // The process-wide controller outlives main: its threads are left running
  // (joining a thread during static destruction can hang); main_host
  // flushes the dump queue before it returns.
  (void)worker_.release();
  (void)decoder_.release();
}

Controller &controller() {
  // Never destroyed: decoder threads may still finish jobs (which use the
  // controller) while static destructors run at exit.
  static Controller &c = *new Controller;
  return c;
}

void Controller::setDump(bool on) {
  if (on && !dump_.load())
    dumpScan_.store(true);
  dump_.store(on);
}

void Controller::setDumpDir(const std::string &dir) {
  std::lock_guard<std::mutex> lk(mu_);
  dumpDir_ = dir;
  dumpScan_.store(true);
}

void Controller::setPack(const std::string &name) {
  setPacks(name.empty() || name == "none" ? std::vector<std::string>{}
                                          : std::vector<std::string>{name});
}

void Controller::setPacks(const std::vector<std::string> &names) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    packs_.clear();
    for (const std::string &n : names)
      if (!n.empty() && n != "none" && std::find(packs_.begin(), packs_.end(), n) == packs_.end())
        packs_.push_back(n);
    packOn_.store(!packs_.empty());
  }
  packDirty_.store(true);
}

std::vector<std::string> Controller::packs() const {
  std::lock_guard<std::mutex> lk(mu_);
  return packs_;
}

std::string Controller::pack() const {
  std::lock_guard<std::mutex> lk(mu_);
  return packs_.empty() ? std::string() : packs_.front();
}

void Controller::mergeIndex(Index &lo, Index &&hi) {
  for (const auto &[tex, paths] : hi.byTex) {
    (void)paths;
    for (auto it = lo.files.lower_bound(Key{tex, 0}); it != lo.files.end() && it->first.tex == tex;)
      it = lo.files.erase(it);
    lo.anyClut.erase(tex);
    lo.byTex.erase(tex);
  }
  for (auto &kv : hi.files)
    lo.files[kv.first] = std::move(kv.second);
  for (auto &kv : hi.anyClut)
    lo.anyClut[kv.first] = std::move(kv.second);
  for (auto &kv : hi.byTex)
    lo.byTex[kv.first] = std::move(kv.second);
  for (auto &kv : hi.models)
    lo.models[kv.first] = std::move(kv.second);
  for (auto &kv : hi.rooms)
    lo.rooms[kv.first] = std::move(kv.second);
}

std::unique_ptr<Controller::Index> Controller::indexPacks(const std::vector<std::string> &names) {
  std::unique_ptr<Index> out;
  for (size_t i = names.size(); i-- > 0;) { // lowest priority first
    auto ix = indexPack(names[i]);
    if (!ix)
      continue;
    if (!out)
      out = std::move(ix);
    else
      mergeIndex(*out, std::move(*ix));
  }
  if (out && names.size() > 1)
    fmt::print(stderr, "[texpack] {} packs merged: {} textures, {} for any CLUT\n", names.size(),
               out->files.size(), out->anyClut.size());
  return out;
}

std::vector<std::string> Controller::listPacks() {
  std::vector<std::string> out;
  for (const fs::path &root : packRoots()) {
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(root, ec))
      if (e.is_directory(ec))
        out.push_back(e.path().filename().string());
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::unique_ptr<Controller::Index> Controller::indexPack(const std::string &name) {
  fs::path dir;
  std::error_code ec;
  if (fs::is_directory(name, ec) && name.find_first_of("/\\") != std::string::npos) {
    dir = name;
  } else {
    for (const fs::path &root : packRoots())
      if (fs::is_directory(root / name, ec)) {
        dir = root / name;
        break;
      }
  }
  if (dir.empty()) {
    fmt::print(stderr, "[texpack] pack '{}' not found\n", name);
    return nullptr;
  }
  auto ix = std::make_unique<Index>();
  for (const auto &e : fs::recursive_directory_iterator(dir, ec)) {
    if (!e.is_regular_file(ec))
      continue;
    // models/<tex>.gltf (model_replace.h); a model's own textures (in a
    // models folder) are not texture replacements.
    bool inModels = false;
    for (const fs::path &part : fs::relative(e.path(), dir, ec).parent_path())
      inModels = inModels || part == "models";
    const fs::path ext = e.path().extension();
    if (inModels && (ext == ".gltf" || ext == ".glb")) {
      const std::string stem = e.path().stem().string();
      if (stem.size() == 21 && stem.compare(0, 5, "room_") == 0) {
        char *end = nullptr;
        const uint64_t rk = std::strtoull(stem.c_str() + 5, &end, 16);
        if (end && !*end)
          ix->rooms[rk] = e.path().string();
        continue;
      }
      Key k;
      bool any = false;
      if (parseKeyName(e.path().stem().string(), k, any) && any)
        ix->models[k.tex] = e.path().string();
      continue;
    }
    if (inModels || ext != ".png")
      continue;
    Key k;
    bool any = false;
    if (!parseKeyName(e.path().stem().string(), k, any))
      continue;
    const std::string path = e.path().string();
    if (any)
      ix->anyClut[k.tex] = path;
    else
      ix->files[k] = path;
    ix->byTex[k.tex].push_back(path);
  }
  fmt::print(stderr, "[texpack] pack '{}' ({}): {} textures, {} for any CLUT, {} models\n", name,
             dir.string(), ix->files.size(), ix->anyClut.size(), ix->models.size());
  return ix;
}

namespace {

// Reads and checks one pack file: null (and a log line) if it is unusable.
std::unique_ptr<Replacement> loadReplacement(const std::string &path, int texW, int texH) {
  RgbaImage img;
  std::string err;
  const std::vector<uint8_t> bytes = readFile(path);
  if (!decodePng(bytes, img, err)) {
    fmt::print(stderr, "[texpack] {}: {}\n", path, err);
    return nullptr;
  }
  if (img.w % texW || img.h % texH || img.w / texW != img.h / texH || img.w / texW < 1 ||
      img.w / texW > 8) {
    fmt::print(stderr, "[texpack] {}: {}x{} is not 1x-8x of the texture's {}x{}\n", path, img.w,
               img.h, texW, texH);
    return nullptr;
  }
  auto rep = std::make_unique<Replacement>();
  rep->scale = img.w / texW;
  rep->img = std::move(img);
  return rep;
}

// Adds the time from construction to destruction to `acc`.
struct NsTimer {
  std::atomic<uint64_t> &acc;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  ~NsTimer() {
    const auto d = std::chrono::steady_clock::now() - t0;
    acc.fetch_add(
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()),
        std::memory_order_relaxed);
  }
};

} // namespace

void Controller::reindex() {
  NsTimer t{packNs_};
  packDirty_.store(false);
  ++packGen_;
  curGen_.store(packGen_);
  index_.reset();
  loaded_.clear();
  byPath_.clear();
  pending_.clear();
  models_.clear();
  modelPending_.clear();
  modelsChanged();
  const std::vector<std::string> name = packs();
  if (name.empty())
    return;
  if (!async()) {
    index_ = indexPacks(name);
    if (!index_)
      index_ = std::make_unique<Index>();
    modelsChanged();
    return;
  }
  // Indexing walks the pack folder: a worker does it, and lookups find
  // nothing until it is done (the original textures draw).
  const uint64_t gen = packGen_;
  inFlight_.fetch_add(1);
  decoder_->push([this, gen, name] {
    if (gen != curGen_.load()) { // switched away before it started
      inFlight_.fetch_sub(1);
      return;
    }
    Result r;
    r.gen = gen;
    r.index = indexPacks(name);
    if (!r.index)
      r.index = std::make_unique<Index>(); // not found: an empty pack
    if (gen == curGen_.load()) {
      std::lock_guard<std::mutex> lk(resMu_);
      results_.push_back(std::move(r));
      resReady_.store(true);
    }
    inFlight_.fetch_sub(1);
  });
}

void Controller::takeResults() {
  NsTimer t{packNs_};
  std::vector<Result> rs;
  {
    std::lock_guard<std::mutex> lk(resMu_);
    rs.swap(results_);
    resReady_.store(false);
  }
  for (Result &r : rs) {
    if (r.gen != packGen_)
      continue; // for a pack since switched away from
    if (r.index) {
      index_ = std::move(r.index);
      modelsChanged();
      continue;
    }
    if (r.modelKey) {
      modelPending_.erase(r.modelKey);
      models_[r.modelKey] = std::move(r.model);
      continue;
    }
    pending_.erase(r.path);
    if (r.rep)
      fmt::print(stderr, "[texpack] ready {} ({}x)\n", fs::path(r.path).filename().string(),
                 r.rep->scale);
    byPath_[r.path] = std::move(r.rep);
  }
}

void Controller::request(const std::string &path, int texW, int texH) {
  if (byPath_.count(path) || pending_.count(path))
    return;
  if (!async()) {
    NsTimer t{packNs_};
    std::unique_ptr<Replacement> rep = loadReplacement(path, texW, texH);
    if (rep)
      fmt::print(stderr, "[texpack] replacing {} ({}x)\n", fs::path(path).filename().string(),
                 rep->scale);
    byPath_[path] = std::move(rep);
    return;
  }
  pending_.insert(path);
  const uint64_t gen = packGen_;
  inFlight_.fetch_add(1);
  decoder_->push([this, gen, path, texW, texH] {
    if (gen != curGen_.load()) { // switched away before it started
      inFlight_.fetch_sub(1);
      return;
    }
    Result r;
    r.gen = gen;
    r.path = path;
    r.rep = loadReplacement(path, texW, texH);
    if (gen == curGen_.load()) {
      std::lock_guard<std::mutex> lk(resMu_);
      results_.push_back(std::move(r));
      resReady_.store(true);
    }
    inFlight_.fetch_sub(1);
  });
}

void Controller::prefetch(uint64_t sourceHash, int w, int h) {
  if (packDirty_.load(std::memory_order_relaxed))
    reindex();
  if (resReady_.load(std::memory_order_relaxed))
    takeResults(); // (with the pack off: drops what is left)
  if (!packOn_.load(std::memory_order_relaxed) || !async())
    return; // sync mode decodes at first use
  if (!index_)
    return;
  for (int depth = 0; depth < 3; ++depth) {
    const auto it = index_->byTex.find(texKey(sourceHash, depth));
    if (it == index_->byTex.end())
      continue;
    const int ppw = depth == 0 ? 4 : depth == 1 ? 2 : 1;
    for (const std::string &path : it->second)
      request(path, w * ppw, h);
  }
}

const Replacement *Controller::find(const Key &k, int texW, int texH, bool *covered) {
  if (covered)
    *covered = false;
  if (packDirty_.load(std::memory_order_relaxed))
    reindex();
  if (resReady_.load(std::memory_order_relaxed))
    takeResults(); // (with the pack off: drops what is left)
  if (!packOn_.load(std::memory_order_relaxed))
    return nullptr;
  if (!index_)
    return nullptr; // still indexing
  if (auto it = loaded_.find(k); it != loaded_.end()) {
    if (covered)
      *covered = true;
    return it->second;
  }
  std::string path;
  if (auto f = index_->files.find(k); f != index_->files.end())
    path = f->second;
  else if (auto a = index_->anyClut.find(k.tex); a != index_->anyClut.end())
    path = a->second;
  if (path.empty())
    return nullptr; // not in the pack (a set lookup each time: cheap)
  if (covered)
    *covered = true;
  // One decode per file: an any-CLUT file serves every palette of its
  // texture (an animated CLUT is a new key each frame).
  request(path, texW, texH);
  const auto it = byPath_.find(path);
  if (it == byPath_.end())
    return nullptr; // decoding: the original draws until it is ready
  return loaded_[k] = it->second.get(); // null: failed (logged once)
}

void Controller::modelsChanged() { modelrep::gtecap::g_on = hasModels(); }

namespace {
std::unique_ptr<modelrep::Model> loadModelFile(const std::string &path) {
  auto m = std::make_unique<modelrep::Model>();
  std::string err;
  if (!modelrep::loadModel(path, *m, err)) {
    fmt::print(stderr, "[modelpack] {}: {}\n", path, err);
    return nullptr;
  }
  fmt::print(stderr, "[modelpack] ready {} ({} triangles, {} textures){}{}\n",
             fs::path(path).filename().string(), m->triangles, m->images.size(),
             err.empty() ? "" : "; ", err);
  return m;
}
} // namespace

std::vector<uint64_t> Controller::roomKeys() const {
  std::vector<uint64_t> out;
  if (packOn_.load(std::memory_order_relaxed) && index_)
    for (const auto &r : index_->rooms)
      out.push_back(r.first);
  return out;
}

const modelrep::Model *Controller::findRoom(uint64_t key) {
  if (!packOn_.load(std::memory_order_relaxed) || !index_)
    return nullptr;
  const auto f = index_->rooms.find(key);
  if (f == index_->rooms.end())
    return nullptr;
  return loadIndexed(key ^ 0x524F4F4D00000000ull, f->second);
}

const modelrep::Model *Controller::findModel(uint64_t tex) {
  // No reindex()/takeResults() here: the caller's find() for this primitive
  // just did both, and a reindex now would free the Replacement it returned.
  if (!packOn_.load(std::memory_order_relaxed) || !index_)
    return nullptr;
  const auto f = index_->models.find(tex);
  if (f == index_->models.end())
    return nullptr;
  return loadIndexed(tex, f->second);
}

const modelrep::Model *Controller::loadIndexed(uint64_t tex, const std::string &path0) {
  if (const auto it = models_.find(tex); it != models_.end())
    return it->second.get(); // null: failed (logged once)
  if (modelPending_.count(tex))
    return nullptr;
  const std::string path = path0;
  if (!async()) {
    NsTimer t{packNs_};
    return (models_[tex] = loadModelFile(path)).get();
  }
  modelPending_.insert(tex);
  const uint64_t gen = packGen_;
  inFlight_.fetch_add(1);
  decoder_->push([this, gen, path, tex] {
    if (gen != curGen_.load()) {
      inFlight_.fetch_sub(1);
      return;
    }
    Result r;
    r.gen = gen;
    r.path = path;
    r.modelKey = tex;
    r.model = loadModelFile(path);
    if (gen == curGen_.load()) {
      std::lock_guard<std::mutex> lk(resMu_);
      results_.push_back(std::move(r));
      resReady_.store(true);
    }
    inFlight_.fetch_sub(1);
  });
  return nullptr;
}

void Controller::holdDecodes(bool on) { decoder_->hold(on); }

void Controller::waitDecoded(int timeoutMs) {
  const auto t0 = std::chrono::steady_clock::now();
  while (inFlight_.load() > 0) {
    if (timeoutMs >= 0 &&
        std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs))
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Controller::loadDumped() {
  dumpScan_.store(false);
  fs::path dir;
  {
    std::lock_guard<std::mutex> lk(mu_);
    dir = dumpDir_;
  }
  dumped_.clear(); // what this folder holds (and this run queues)
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(dir, ec)) {
    Key k;
    bool any = false;
    if (e.path().extension() == ".png" && parseKeyName(e.path().stem().string(), k, any) && !any)
      dumped_.insert(k);
  }
  fmt::print(stderr, "[texdump] dumping to {} ({} already there)\n", dir.string(), dumped_.size());
}

void Controller::queueDump(const Key &k, RgbaImage img) {
  fs::path dir;
  {
    std::lock_guard<std::mutex> lk(mu_);
    dir = dumpDir_;
  }
  const uint64_t n = dumpedRun_.fetch_add(1, std::memory_order_relaxed) + 1;
  fmt::print(stderr, "[texdump] #{} {} ({}x{})\n", n, keyName(k), img.w, img.h);
  {
    std::lock_guard<std::mutex> lk(worker_->mu);
    worker_->jobs.emplace_back(dir / (keyName(k) + ".png"), std::move(img));
  }
  worker_->cv.notify_one();
}

void Controller::flush(int timeoutMs) {
  std::unique_lock<std::mutex> lk(worker_->mu);
  auto done = [&] { return worker_->jobs.empty() && !worker_->busy; };
  if (timeoutMs < 0)
    worker_->idle.wait(lk, done);
  else
    worker_->idle.wait_for(lk, std::chrono::milliseconds(timeoutMs), done);
}

} // namespace ps1::gpu::texrep
