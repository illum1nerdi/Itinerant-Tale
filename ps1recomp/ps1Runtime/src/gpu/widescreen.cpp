// Widescreen setting and GTE output tags (see widescreen.h).
#include "runtime/gpu/widescreen.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <atomic>
#include <cctype>
#include <string>

namespace ps1::gpu {

namespace {
std::atomic<int> g_aspect{static_cast<int>(AspectRatio::R4_3)};
} // namespace

const char *aspectName(AspectRatio a) {
  switch (a) {
  case AspectRatio::R16_9: return "16:9";
  case AspectRatio::R16_10: return "16:10";
  case AspectRatio::R21_9: return "21:9";
  default: return "4:3";
  }
}

bool parseAspect(std::string_view name, AspectRatio &out) {
  std::string s;
  for (char c : name)
    if (!std::isspace(static_cast<unsigned char>(c)))
      s += static_cast<char>(c == 'x' || c == 'X' || c == '/' ? ':' : std::tolower(c));
  if (s == "4:3" || s == "off" || s == "standard") {
    out = AspectRatio::R4_3;
  } else if (s == "16:9" || s == "wide") {
    out = AspectRatio::R16_9;
  } else if (s == "16:10") {
    out = AspectRatio::R16_10;
  } else if (s == "21:9" || s == "ultrawide") {
    out = AspectRatio::R21_9;
  } else {
    return false;
  }
  return true;
}

int aspectWideWidth(AspectRatio a) {
  // 320 * (aspect / (4/3)), rounded to an even width.
  switch (a) {
  case AspectRatio::R16_9: return 428;  // 426.7
  case AspectRatio::R16_10: return 384; // exact
  case AspectRatio::R21_9: return 568;  // 568.9 (64:27)
  default: return 320;
  }
}

void setWidescreen(AspectRatio a) {
  if (static_cast<int>(a) < 0 || a >= AspectRatio::Count)
    a = AspectRatio::R4_3;
  g_aspect.store(static_cast<int>(a), std::memory_order_relaxed);
}

AspectRatio widescreen() {
  return static_cast<AspectRatio>(g_aspect.load(std::memory_order_relaxed));
}

int wideWidth() { return aspectWideWidth(widescreen()); }

namespace gtetag {

bool g_on = false;
int32_t g_squeezeNum = 1, g_squeezeDen = 1;
int32_t g_lastOfx = 160;

namespace {
// Open addressing, a few probes; an entry matches while it is at most
// kMaxAge VBlanks old: the game builds a frame's ordering table during one
// frame and the GPU draws it in the next (6 VBlanks at 20 fps). Longer ages
// let a 3D scene cover most screen positions within seconds, and HUD
// polygons then match by chance (they would be unsqueezed: a stretch).
constexpr uint32_t kBits = 17, kSize = 1u << kBits, kProbes = 8, kMaxAge = 8;
struct Entry {
  uint32_t key = 0;
  int32_t orig = 0;
  uint32_t stamp = 0; // generation; 0 never matches
  bool squeezed = false; // projected with the squeeze on (setSqueeze)
  bool hasP = false;     // `p` is valid
  bool amb = false;      // different points this VBlank (no `p`)
  Precise p;
  // A second point on the same whole pixel this VBlank at a clearly
  // different depth (amb set): lookupCandidates offers both, and the GPU
  // picks by the polygon's other vertices. A third gives up (has2 off).
  bool has2 = false;
  Precise p2;
  int32_t origP = 0, orig2 = 0; // each point's unsqueezed X (`orig`: the latest)
};
std::array<Entry, kSize> g_table{};
std::atomic<uint32_t> g_gen{kMaxAge + 1};

// The GPU reads 11 bits of each coordinate: words that differ above them
// (sign extension, masking) are the same vertex.
inline uint32_t norm(uint32_t w) { return w & 0x07FF07FFu; }
inline uint32_t slotOf(uint32_t key) { return (key * 0x9E3779B1u) >> (32 - kBits); }
inline bool fresh(uint32_t stamp, uint32_t gen) { return stamp != 0 && gen - stamp <= kMaxAge; }
} // namespace

void setOn(bool on) { g_on = on; }

void setSqueeze(int32_t num, int32_t den) {
  if (num <= 0 || den <= 0)
    num = den = 1;
  g_squeezeNum = num;
  g_squeezeDen = den;
}

void record(uint32_t sxyWord, int32_t origX, const Precise *p) {
  const bool squeezed = g_squeezeNum != g_squeezeDen;
  sxyWord = norm(sxyWord);
  const uint32_t gen = g_gen.load(std::memory_order_relaxed);
  const uint32_t h = slotOf(sxyWord);
  Entry *victim = nullptr;
  for (uint32_t i = 0; i < kProbes; ++i) {
    Entry &e = g_table[(h + i) & (kSize - 1)];
    if (e.key == sxyWord && e.stamp != 0) { // the same word again: latest wins
      // ... except for the sub-pixel data within one VBlank: a far and a
      // near point on the same whole pixel (depths more than 1/16 apart)
      // are ambiguous, and their polygons fall back to whole pixels. (The
      // position can only be off by under a pixel; the depth would warp
      // the texture. Closer depths are the same surface: latest wins, as
      // exact matching dropped a quarter of the Wine Cellar's polygons.)
      auto farApart = [](uint16_t a, uint16_t b) {
        return std::abs(static_cast<int>(a) - static_cast<int>(b)) * 16 > std::max(a, b);
      };
      e.orig = origX;
      e.squeezed = squeezed;
      if (e.stamp != gen) { // a new VBlank: this point alone
        e.stamp = gen;
        e.amb = e.has2 = false;
        e.hasP = p != nullptr;
        e.p = p ? *p : Precise{};
        e.origP = origX;
        return;
      }
      if (e.amb && !e.has2) // already given up this VBlank
        return;
      if (!p || (!e.amb && !e.hasP)) { // with and without sub-pixel data
        e.amb = true;
        e.hasP = e.has2 = false;
        return;
      }
      // Two candidates or one: the same surface again replaces its own.
      if (!e.amb) {
        if (farApart(e.p.z, p->z)) {
          e.amb = e.has2 = true;
          e.hasP = false;
          e.p2 = *p;
          e.orig2 = origX;
        } else {
          e.p = *p;
          e.origP = origX;
        }
      } else if (!farApart(e.p.z, p->z)) {
        e.p = *p;
        e.origP = origX;
      } else if (!farApart(e.p2.z, p->z)) {
        e.p2 = *p;
        e.orig2 = origX;
      } else {
        e.has2 = false;
      }
      return;
    }
    if (!victim && !fresh(e.stamp, gen))
      victim = &e;
  }
  if (!victim) // all fresh: replace the oldest
    for (uint32_t i = 0; i < kProbes; ++i) {
      Entry &e = g_table[(h + i) & (kSize - 1)];
      if (!victim || gen - e.stamp > gen - victim->stamp)
        victim = &e;
    }
  victim->key = sxyWord;
  victim->orig = origX;
  victim->stamp = gen;
  victim->squeezed = squeezed;
  victim->hasP = p != nullptr;
  victim->amb = victim->has2 = false;
  victim->p = p ? *p : Precise{};
  victim->origP = origX;
}

bool lookup(uint32_t word, int32_t &origX, bool *squeezed) {
  word = norm(word);
  const uint32_t gen = g_gen.load(std::memory_order_relaxed);
  const uint32_t h = slotOf(word);
  for (uint32_t i = 0; i < kProbes; ++i) {
    const Entry &e = g_table[(h + i) & (kSize - 1)];
    if (e.key == word && fresh(e.stamp, gen)) {
      origX = e.orig;
      if (squeezed)
        *squeezed = e.squeezed;
      return true;
    }
  }
  return false;
}

bool lookupPrecise(uint32_t word, int32_t &origX, Precise &p) {
  word = norm(word);
  const uint32_t gen = g_gen.load(std::memory_order_relaxed);
  const uint32_t h = slotOf(word);
  for (uint32_t i = 0; i < kProbes; ++i) {
    const Entry &e = g_table[(h + i) & (kSize - 1)];
    if (e.key == word && fresh(e.stamp, gen)) {
      if (!e.hasP)
        return false;
      origX = e.orig;
      p = e.p;
      return true;
    }
  }
  return false;
}

char state(uint32_t word) {
  word = norm(word);
  const uint32_t gen = g_gen.load(std::memory_order_relaxed);
  const uint32_t h = slotOf(word);
  for (uint32_t i = 0; i < kProbes; ++i) {
    const Entry &e = g_table[(h + i) & (kSize - 1)];
    if (e.key == word && fresh(e.stamp, gen))
      return e.hasP ? 'P' : e.has2 ? '2' : e.amb ? 'A' : 'N';
  }
  return '-';
}

int lookupCandidates(uint32_t word, int32_t origX[2], Precise out[2]) {
  word = norm(word);
  const uint32_t gen = g_gen.load(std::memory_order_relaxed);
  const uint32_t h = slotOf(word);
  for (uint32_t i = 0; i < kProbes; ++i) {
    const Entry &e = g_table[(h + i) & (kSize - 1)];
    if (e.key == word && fresh(e.stamp, gen)) {
      if (e.hasP) {
        out[0] = e.p;
        origX[0] = e.origP;
        return 1;
      }
      if (e.has2) {
        out[0] = e.p;
        out[1] = e.p2;
        origX[0] = e.origP;
        origX[1] = e.orig2;
        return 2;
      }
      return 0;
    }
  }
  return 0;
}

void tick() { g_gen.fetch_add(1, std::memory_order_relaxed); }

void clear() {
  g_table.fill(Entry{});
  g_gen.store(kMaxAge + 1, std::memory_order_relaxed);
}

} // namespace gtetag
} // namespace ps1::gpu
