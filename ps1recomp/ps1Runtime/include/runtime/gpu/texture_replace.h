#pragma once

// ps1Runtime -- texture dumping and replacement (docs/notes/texture-replacement.md).
//
// A "texture" is what the game loaded into VRAM in one piece: the rectangle
// of one CPU-to-VRAM upload (or the destination of one VRAM-to-VRAM copy), a
// *source*. Its key is a hash of the source's texel words (never its VRAM
// position), the colour mode it is sampled in and, for 4- and 8-bit modes,
// the contents of the CLUT it is sampled with. So the same texture keeps its
// key across runs, rooms and VRAM placement.
//
// - Dump (PS1_TEXTURE_DUMP=1 or the debug menu): the first time a primitive
//   samples a key, the whole source is decoded through that CLUT to an RGBA
//   PNG in game_assets/texture_dump/<key>.png (an ignored folder; never
//   committed), on a worker thread.
// - Replace: a pack folder holds <key>.png at any integer scale (1x-8x of the
//   source's texel size), or <tex>.png (any CLUT). The N x shadow raster
//   and the wide buffers (polygons and sprites) sample it instead of VRAM;
//   1x VRAM never changes. PNGs are decoded on worker threads.
//
// Alpha follows the PS1's texel rules: a 0x0000 texel (transparent) is
// alpha 0, a texel with bit 15 set (semi-transparent where the primitive
// blends) is alpha 128, every other texel is alpha 255. A replacement pixel
// with alpha < 64 is transparent, < 192 semi-transparent, else opaque.

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps1::gpu::modelrep {
struct Model;
}

namespace ps1::gpu::texrep {

struct RgbaImage {
  int w = 0, h = 0;
  std::vector<uint8_t> rgba; // w * h * 4
};

/// Decodes an 8-bit, non-interlaced PNG (grey, grey+alpha, RGB, RGBA or
/// palette with tRNS) to RGBA.
bool decodePng(std::span<const uint8_t> file, RgbaImage &out, std::string &err);
/// Encodes RGBA as a PNG (deflated).
std::vector<uint8_t> encodePng(const RgbaImage &img);

/// A stable 64-bit hash of 16-bit words (no per-run seed).
uint64_t hashWords(const uint16_t *p, size_t n, uint64_t seed);

/// A texture's identity: `tex` (source texels, size and colour mode) and
/// `clut` (the CLUT's contents; 0 for 15-bit).
struct Key {
  uint64_t tex = 0;
  uint32_t clut = 0;
  bool operator<(const Key &o) const { return tex != o.tex ? tex < o.tex : clut < o.clut; }
  bool operator==(const Key &o) const { return tex == o.tex && clut == o.clut; }
};
/// "<tex 16 hex>_<clut 8 hex>", the file name without ".png".
std::string keyName(const Key &k);
/// Parses "<tex>_<clut>" or "<tex>" (anyClut). False if neither.
bool parseKeyName(const std::string &stem, Key &k, bool &anyClut);

/// The texture key from a source's data hash and the colour mode (0/1/2).
uint64_t texKey(uint64_t sourceHash, int depth);

/// The sources: VRAM rectangles the game uploaded or copied, newest last.
class Tracker {
public:
  struct Source {
    int x, y, w, h; // VRAM words
    uint64_t hash;  // of the words, with the size
  };
  static_assert(sizeof(Source) == 24, "Source is saved in states as raw bytes");
  void reset();
  /// A new source (an upload or a copy destination) over `vram`.
  /// Sources it covers entirely are dropped; ones it overlaps stay (their
  /// other texels are unchanged) but no longer answer for the overlap.
  void add(const uint16_t *vram, int x, int y, int w, int h);
  /// The same with the hash of the words as the game sent them
  /// (hashRect), before VRAM's mask bits changed any: a source's key never
  /// depends on the GP0(E6) state it was uploaded under.
  void addHashed(int x, int y, int w, int h, uint64_t hash);
  /// A source's hash: the size, then each row of `w` words (`stride` apart).
  static uint64_t hashRect(const uint16_t *p, size_t stride, int w, int h);
  /// A write that is not a texture (a fill, a draw): sources it touches go.
  void invalidate(int x, int y, int w, int h);
  bool overlaps(int x, int y, int w, int h) const;
  /// The source holding the VRAM word rect [x0,x1] x [y0,y1] (inclusive),
  /// or null: none does, or a newer source covers part of it.
  const Source *find(int x0, int y0, int x1, int y1) const;
  /// Whether a source newer than `s` (from find) overwrote part of it: its
  /// key still names what was uploaded, but VRAM no longer holds all of it.
  bool overwritten(const Source *s) const;
  /// Bumps whenever the list changes.
  uint32_t generation() const { return gen_; }
  size_t size() const { return src_.size(); }
  /// The list, oldest first (save states).
  const std::vector<Source> &sources() const { return src_; }
  /// Replaces the list with a saved one (a state load). Entries that are not
  /// inside VRAM are dropped; the list is capped as addHashed caps it.
  void restore(std::vector<Source> list);

private:
  std::vector<Source> src_;
  uint32_t gen_ = 1;
};

/// A loaded replacement: `rgba` is (texW * scale) x (texH * scale).
struct Replacement {
  int scale = 1;
  RgbaImage img;
};

/// Process-wide settings and state: the dump switch, the pack, the dump
/// worker. The GPU (game thread) asks; the menus (main thread) set.
class Controller {
public:
  Controller();
  ~Controller();

  void setDump(bool on);
  bool dump() const { return dump_.load(std::memory_order_relaxed); }
  /// "" or "none": no pack. A name is looked up in the pack roots; a path
  /// to a folder is used as it is.
  void setPack(const std::string &name);
  /// Several packs, highest priority first: where two packs replace the same
  /// texture (a `<tex>` in either form), the earlier one wins it whole; a
  /// model or room it has also beats a later pack's. Live, like setPack.
  void setPacks(const std::vector<std::string> &names);
  /// The packs in force, highest priority first (empty: none).
  std::vector<std::string> packs() const;
  /// The first of packs() ("" if none).
  std::string pack() const;
  /// Pack folders found in the pack roots (names, sorted).
  static std::vector<std::string> listPacks();
  /// Where dumps go (default game_assets/texture_dump).
  void setDumpDir(const std::string &dir);

  /// Whether lookups are needed at all (dump or a pack is on).
  bool active() const { return dump() || packOn_.load(std::memory_order_relaxed); }

  /// Game thread: the replacement for `k` whose source is texW x texH
  /// texels, or null. `covered` (if given): whether the pack has a file for
  /// `k` (ready or not). With async decoding (the default) a file not yet
  /// decoded is queued on a worker and null returned until it is ready, so
  /// the original texture draws meanwhile and the game thread never waits
  /// on a PNG.
  const Replacement *find(const Key &k, int texW, int texH, bool *covered = nullptr);
  /// Game thread: a source of `w` x `h` VRAM words with hash `sourceHash`
  /// was uploaded. Pack files for its texture in any colour mode start
  /// decoding now, so a room's replacements are usually ready by the time
  /// it is first drawn (rooms upload their textures while loading).
  void prefetch(uint64_t sourceHash, int w, int h);
  /// Decode on worker threads (default), or on the game thread inside find
  /// (tests; PS1_TEXTURE_PACK_SYNC=1 for comparisons).
  void setAsync(bool on) { async_.store(on); }
  bool async() const { return async_.load(std::memory_order_relaxed); }
  /// Waits until the pack index and every queued decode are done and their
  /// results are taken by the next find (tests, measurements); at most
  /// `timeoutMs` if >= 0.
  void waitDecoded(int timeoutMs = -1);
  /// Tests: queued index and decode jobs don't start until released.
  void holdDecodes(bool on);
  /// Game-thread nanoseconds spent on pack work since the last call:
  /// indexing, decoding (sync mode) and taking finished decodes.
  uint64_t takePackNs() { return packNs_.exchange(0, std::memory_order_relaxed); }
  /// Game thread: a key was sampled. With dumping on and the key not yet
  /// dumped, `decode` fills the RGBA picture to write.
  template <class F> void sampled(const Key &k, F &&decode) {
    if (!dump())
      return;
    if (dumpScan_.load(std::memory_order_relaxed))
      loadDumped();
    if (!dumped_.insert(k).second)
      return;
    RgbaImage img;
    decode(img);
    queueDump(k, std::move(img));
  }
  /// Keys first seen and dumped by this run (diagnostics).
  uint64_t dumpedThisRun() const { return dumpedRun_.load(std::memory_order_relaxed); }
  /// Waits for queued dumps (tests, exit); at most `timeoutMs` if >= 0.
  void flush(int timeoutMs = -1);

  /// The pack's files by key (what indexing a pack folder finds).
  struct Index {
    std::map<Key, std::string> files;          // exact keys
    std::map<uint64_t, std::string> anyClut;   // <tex>.png
    std::unordered_map<uint64_t, std::vector<std::string>> byTex; // both, by tex
    std::map<uint64_t, std::string> models; // models/<tex>.gltf (model_replace.h)
    std::map<uint64_t, std::string> rooms;  // models/room_<key>.gltf (a room's geometry key)
  };
  /// Game thread: the replacement model for the texture key `tex` (a
  /// weapon's), or null: none in the pack, or still loading (queued on a
  /// worker the first time it is asked for).
  const modelrep::Model *findModel(uint64_t tex);
  /// The same for a room (MPD) by its geometry key (`models/room_<key>.gltf`).
  const modelrep::Model *findRoom(uint64_t key);
  /// The room keys the pack has a model for (empty if none or no pack).
  std::vector<uint64_t> roomKeys() const;
  bool hasRooms() const { return index_ && !index_->rooms.empty(); }
  /// Whether the pack's index lists any model.
  bool hasModels() const { return index_ && (!index_->models.empty() || !index_->rooms.empty()); }
  /// Indexes a pack folder (or a pack name in the pack roots); null if not found.
  static std::unique_ptr<Index> indexPack(const std::string &name);
  /// Indexes several packs, highest priority first, into one; null if none
  /// was found.
  static std::unique_ptr<Index> indexPacks(const std::vector<std::string> &names);
  /// Adds `hi` over `lo`: every texture `hi` has replaces `lo`'s entries for
  /// it (exact and any-CLUT); models and rooms are replaced by key.
  static void mergeIndex(Index &lo, Index &&hi);

private:
  const modelrep::Model *loadIndexed(uint64_t tex, const std::string &path);
  void queueDump(const Key &k, RgbaImage img);
  void reindex();      // game thread, when the pack changed
  void loadDumped();   // game thread, when dumping starts
  void takeResults();  // game thread: finished index / decodes
  void request(const std::string &path, int texW, int texH); // game thread
  std::atomic<bool> dump_{false}, packOn_{false}, packDirty_{false}, dumpScan_{false};
  std::atomic<bool> async_{true};
  std::atomic<uint64_t> packNs_{0};
  mutable std::mutex mu_; // pack_, dumpDir_
  std::vector<std::string> packs_;
  std::string dumpDir_ = "game_assets/texture_dump";
  // Game thread only.
  uint64_t packGen_ = 0;                // bumps on every reindex
  std::unique_ptr<Index> index_;        // null: none, or still indexing
  std::map<Key, const Replacement *> loaded_;                   // null: none / failed
  std::map<std::string, std::unique_ptr<Replacement>> byPath_; // decoded files (null: failed)
  std::set<std::string> pending_;       // queued decodes
  // Decode workers and their finished work (any thread -> game thread).
  struct Decoder;
  std::unique_ptr<Decoder> decoder_;
  struct Result {
    uint64_t gen = 0;
    std::string path;                 // empty: an index
    std::unique_ptr<Replacement> rep; // null: failed
    std::unique_ptr<Index> index;
    uint64_t modelKey = 0; // a model's result (path is its file)
    std::unique_ptr<modelrep::Model> model; // null: failed
  };
  std::map<uint64_t, std::unique_ptr<modelrep::Model>> models_; // loaded (null: failed)
  std::set<uint64_t> modelPending_;
  void modelsChanged(); // gtecap on while the index has models
  std::mutex resMu_;
  std::vector<Result> results_;
  std::atomic<bool> resReady_{false};
  std::atomic<int> inFlight_{0};
  std::atomic<uint64_t> curGen_{0}; // packGen_, for the workers: stale jobs stop
  std::set<Key> dumped_; // on disk or queued
  // The writer thread.
  struct Worker;
  std::unique_ptr<Worker> worker_;
  std::atomic<uint64_t> dumpedRun_{0};
};

Controller &controller();

} // namespace ps1::gpu::texrep
