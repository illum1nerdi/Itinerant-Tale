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
//   (polygons, sprites) and the wide buffers (polygons) sample it instead of
//   VRAM; 1x VRAM never changes.
//
// Alpha follows the PS1's texel rules: a 0x0000 texel (transparent) is
// alpha 0, a texel with bit 15 set (semi-transparent where the primitive
// blends) is alpha 128, every other texel is alpha 255. A replacement pixel
// with alpha < 64 is transparent, < 192 semi-transparent, else opaque.

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <vector>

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
  void reset();
  /// A new source (an upload or a copy destination) over `vram`.
  /// Sources it covers entirely are dropped; ones it overlaps stay (their
  /// other texels are unchanged) but no longer answer for the overlap.
  void add(const uint16_t *vram, int x, int y, int w, int h);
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
  std::string pack() const;
  /// Pack folders found in the pack roots (names, sorted).
  static std::vector<std::string> listPacks();
  /// Where dumps go (default game_assets/texture_dump).
  void setDumpDir(const std::string &dir);

  /// Whether lookups are needed at all (dump or a pack is on).
  bool active() const { return dump() || packOn_.load(std::memory_order_relaxed); }

  /// Game thread: the replacement for `k` whose source is texW x texH
  /// texels, or null. Loads it on first use.
  const Replacement *find(const Key &k, int texW, int texH);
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

private:
  void queueDump(const Key &k, RgbaImage img);
  void reindex();      // game thread, when the pack changed
  void loadDumped();   // game thread, when dumping starts
  std::atomic<bool> dump_{false}, packOn_{false}, packDirty_{false}, dumpScan_{false};
  mutable std::mutex mu_; // pack_, dumpDir_
  std::string pack_, dumpDir_ = "game_assets/texture_dump";
  // Game thread only.
  std::map<Key, std::string> files_;      // exact keys
  std::map<uint64_t, std::string> anyClut_; // <tex>.png
  std::map<Key, const Replacement *> loaded_;                   // null: none / failed
  std::map<std::string, std::unique_ptr<Replacement>> byPath_; // decoded files
  std::set<Key> dumped_; // on disk or queued
  // The writer thread.
  struct Worker;
  std::unique_ptr<Worker> worker_;
  std::atomic<uint64_t> dumpedRun_{0};
};

Controller &controller();

} // namespace ps1::gpu::texrep
