// Vagrant Story translation packs (ROADMAP "Text dumper/rebuilder and
// translations", increment 1).
//
// A pack is a folder of text files in tools/dump_text.py's format
// (translations/<pack>/**.txt): "@<id> fnv=<key> [sp=N]" then ">text". The
// key is FNV-1a 64 of the original string's encoded bytes, so the runtime
// matches strings by content when the game hands them to its text code and
// never needs the disc's own text.
//
// Where the game reads text (rood-reverse names, CC0):
//   * BATTLE vs_battle_setTextBox(boxId, str) 0x800C6BF0: every dialogue
//     balloon (script op show_text_box passes a pointer into the MPD/EVT
//     string table), the room name on the map screen and other boxes. The
//     box keeps the pointer and prints from it over the following frames.
//   * BATTLE vs_battle_setMenuItem(row, x, y, w, bgw, text) 0x800C8E5C: menu
//     rows (item, weapon and armour names, menu labels); it copies up to 31
//     bytes into the row. `text` is the 6th argument, on the stack at sp+0x14.
//   * BATTLE vs_battle_printf(dest, src) 0x800C685C: expands a template's
//     {int:N}/{hex:N}/{str:N} codes into a buffer (status screens, battle
//     messages, "X learned Y", target info, item stats). The result is then
//     handed to setTextBox/setMenuItem, where its bytes no longer match any
//     key, so the template itself is swapped here (a1). {str:N} recurses into
//     vs_battle_printf for each name argument, so names are swapped by the
//     same hook. A translated template must keep the original's codes.
//
//   * MAINMENU vs_mainmenu_setInformationMessage(msg) 0x800FFC04: the menus'
//     information line (help for the highlighted row, save-screen prompts).
//     It copies 96 bytes of `msg` behind a two-byte prefix in its own buffer
//     and passes that buffer to setTextBox(7, ...), so the key never reaches
//     the box hook. This hook only notes the message's key; the box hook that
//     follows in the same call builds "prefix + translation" in host memory
//     (any length, cached per key and prefix) and passes that instead.
//     The scroll lists (MAINMENU builder 0x801005E0, per-frame driver
//     0x80100A5C; config, equip, manual and other submenus) copy each row's
//     description into a 128-byte row record (0xF8 0x00 header at +0x20, up
//     to 92 bytes of text at +0x22) and pass +0x20 here every frame, so the
//     key is also tried after that header, which the rebuilt line keeps.
//
// Coverage (PS1_TEXT_COVERAGE=<file>): every pack string swapped during the
// run is recorded with the hook that swapped it. Each first sighting is
// appended to the file at once ("<hook> <id>", flushed), because test runs end
// by killing the process; a clean exit rewrites it sorted, with a header and
// the ids never seen. A value that names a folder (or ends in a slash) gets
// one text-coverage-<pid>.txt per process, so parallel runs don't collide;
// tools/text_coverage.py merges such files against the pack. A test pack that changes every string (tools/make_test_text_pack.py --all)
// plus this file shows which text paths and screens a pack does not reach.
//
// Length changes: a translated string lives in host memory the game sees as
// the PS1's Expansion Region 1 (physical 0x1F000000, addressed through KSEG0
// as 0x9F000000; ps1::Memory::setHostText). Nothing is mapped there on a
// retail console and Vagrant Story never touches it, so the hook just swaps
// the pointer: the game's RAM and the disc image stay untouched, and a string
// can be any length. The region is built once, in key order, so a given pack
// always puts each string at the same address (save states stay valid with
// the same pack loaded).
//
// Selecting a pack: PS1_TEXT_PACK=<name or folder>; a name is looked up as
// translations/<name> beside the working directory, then beside the exe.
//
// Auto-wrap (increment 2, optional): with PS1_TEXT_WRAP=1, or a line
// "#autowrap" in any pack file (PS1_TEXT_WRAP=0 turns it off), a pack string
// shown in a speech balloon is re-flowed at word boundaries to the width the
// balloon was created with (vs_TextBox.charsPerLine * 12 px, measured with
// the game's own glyph width table read from guest RAM), see vs_text_wrap.h.
// The wrapped copy is made on first use for that box width and appended to
// the host-text region (reserved up front), so a given pack with wrapping
// can place a string at a different address than a run that met the string
// in another order: a save state taken mid-balloon is only safe to load in
// the same process. The strings and widths stay on the host; nothing is
// written to the game's RAM.

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/vs_text_codec.h"
#include "runtime/psyq/vs_text_wrap.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define VS_TEXT_GETPID _getpid
#else
#include <unistd.h>
#define VS_TEXT_GETPID getpid
#endif

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kHostTextGuest = 0x9F000000; // KSEG0 view of 0x1F000000
constexpr size_t kMaxString = 4096;             // longest original we hash
constexpr size_t kWrapReserve = 1u << 20;       // room for wrapped/prefixed copies
// Guest addresses in BATTLE.PRG (rood-reverse symbol_addrs.txt).
constexpr uint32_t kTextBoxes = 0x800F4FE0;        // vs_battle_textBoxes[8], 0x30 each
constexpr uint32_t kTextBoxSize = 0x30;
constexpr uint32_t kBoxCharsPerLine = 0x20, kBoxLineCount = 0x21;
constexpr uint32_t kCharacterWidths = 0x800EB810;  // vs_battle_characterWidths
constexpr uint8_t kRowDescHeader = 0xF8; // scroll-list row description: F8 00, then the text

struct Pack {
  bool loaded = false;
  std::vector<uint8_t> region;                  // encoded strings, each ended by 0xE7
  std::unordered_map<uint64_t, uint32_t> where; // original's key -> guest address
  uint64_t identity = 0;
  // Auto-wrap (only filled when enabled).
  bool wrap = false;
  struct Src {
    std::vector<uint8_t> bytes;
    int sp = 0;
  };
  std::unordered_map<uint64_t, Src> src;                   // key -> translation
  std::map<std::pair<uint64_t, int>, uint32_t> wrapped;    // (key, box chars) -> address
  std::map<std::pair<uint64_t, uint64_t>, uint32_t> prefixed; // (key, packed prefix) -> address
  uint64_t pendingInfo = 0; // set by the info-line hook for the box hook that follows
  uint32_t pendingInfoSkip = 0; // header bytes in front of that message's text
  uint32_t wrapCount = 0, overflowWarned = 0;
  // Coverage (only filled when PS1_TEXT_COVERAGE is set).
  std::string coverageFile;
  std::unordered_map<uint64_t, std::string> idOf; // key -> first entry id
};

enum class Via { Box, MenuItem, Printf, Info, Card, Count };
constexpr const char *kViaName[] = {"box", "menu", "printf", "info", "card"};

std::mutex g_coverageMutex;
std::map<uint64_t, uint32_t> g_seen; // key -> bit mask of Via
std::FILE *g_coverageLog = nullptr;  // first sightings, appended as they happen

Pack g_pack;
std::atomic<uint32_t> g_swaps{0};

// PS1_TEXT_COVERAGE's file: a folder (existing, or named with a trailing
// slash) gets one file per process.
std::string coveragePath(const std::string &spec) {
  std::error_code ec;
  const char last = spec.empty() ? 0 : spec.back();
  if (last != '/' && last != '\\' && !fs::is_directory(spec, ec))
    return spec;
  fs::create_directories(spec, ec);
  return (fs::path(spec) / fmt::format("text-coverage-{}.txt", VS_TEXT_GETPID())).string();
}

// Start (or, with an empty spec, stop) recording. The caller holds the mutex.
void openCoverage(const std::string &spec) {
  if (g_coverageLog) {
    std::fclose(g_coverageLog);
    g_coverageLog = nullptr;
  }
  g_pack.coverageFile = spec.empty() ? std::string() : coveragePath(spec);
  if (g_pack.coverageFile.empty())
    return;
  g_coverageLog = std::fopen(g_pack.coverageFile.c_str(), "wb");
  if (!g_coverageLog)
    fmt::print(stderr, "[text] coverage: can't write {}\n", g_pack.coverageFile);
}

fs::path findPack(const std::string &spec) {
  std::error_code ec;
  if (fs::is_directory(spec, ec))
    return spec;
  const fs::path rel = fs::path("translations") / spec;
  if (fs::is_directory(rel, ec))
    return rel;
  return {};
}

void loadPack() {
  const char *spec = std::getenv("PS1_TEXT_PACK");
  if (!spec || !*spec)
    return;
  const fs::path dir = findPack(spec);
  if (dir.empty()) {
    fmt::print(stderr, "[text] PS1_TEXT_PACK: no folder \"{}\" (or translations/{})\n", spec, spec);
    return;
  }
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file() && it->path().extension() == ".txt")
      files.push_back(it->path());
  std::sort(files.begin(), files.end());

  std::map<uint64_t, std::vector<uint8_t>> byKey; // ordered: a stable layout
  size_t entries = 0, unchanged = 0, bad = 0, dup = 0, keyMismatch = 0;
  std::map<uint64_t, int> spOf;
  bool packWrap = false;
  for (const auto &f : files) {
    std::ifstream in(f, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string body = ss.str();
    for (size_t p = body.find("#autowrap"); p != std::string::npos; p = body.find("#autowrap", p + 1))
      if ((p == 0 || body[p - 1] == '\n') &&
          (p + 9 >= body.size() || body[p + 9] == '\n' || body[p + 9] == '\r'))
        packWrap = true;
    for (const auto &e : vs_text::parsePack(body)) {
      if (!e.hasFnv || !e.hasText)
        continue;
      ++entries;
      std::vector<uint8_t> bytes;
      std::string err;
      if (!vs_text::encode(e.text, e.sp, bytes, &err)) {
        if (++bad <= 10)
          fmt::print(stderr, "[text] {}: {}: {}\n", f.filename().string(), e.id, err);
        continue;
      }
      if (e.hasOriginal) {
        std::vector<uint8_t> orig;
        const bool ok = vs_text::encode(e.original, e.sp, orig);
        // The '<' line re-encodes to the disc's bytes, or the key is stale.
        if (!ok || vs_text::fnv64(orig.data(), orig.size()) != e.fnv)
          ++keyMismatch;
        if (ok && orig == bytes) {
          ++unchanged; // the dump's untouched line: nothing to swap
          continue;
        }
      }
      if (byKey.emplace(e.fnv, std::move(bytes)).second) {
        spOf[e.fnv] = e.sp;
        g_pack.idOf.emplace(e.fnv, e.id);
      } else
        ++dup;
    }
  }
  size_t over = 0;
  g_pack.wrap = packWrap;
  if (const char *w = std::getenv("PS1_TEXT_WRAP"))
    g_pack.wrap = *w && *w != '0';
  for (auto &[key, bytes] : byKey) {
    // Never hand out an address past the region the CPU can see.
    const size_t need = bytes.size() + 2; // terminator + possible pad
    if (g_pack.region.size() + need > ps1::Memory::HOST_TEXT_MAX) {
      ++over;
      continue;
    }
    g_pack.src[key] = {bytes, spOf[key]};
    g_pack.where[key] = kHostTextGuest + static_cast<uint32_t>(g_pack.region.size());
    g_pack.region.insert(g_pack.region.end(), bytes.begin(), bytes.end());
    g_pack.region.push_back(vs_text::kTerminator);
    if (g_pack.region.size() & 1)
      g_pack.region.push_back(0xEB);
  }
  // Install now, before the game thread exists. The identity (pack name and
  // bytes) goes into save states so a mismatched load can be warned about.
  if (!g_pack.where.empty()) {
    uint64_t id = vs_text::fnv64(reinterpret_cast<const uint8_t *>(dir.string().data()),
                                 dir.string().size());
    id ^= vs_text::fnv64(g_pack.region.data(), g_pack.region.size()) * 0x9E3779B97F4A7C15ull;
    if (g_pack.wrap)
      id ^= 0xA5A5A5A5DEADBEEFull; // wrapped copies sit outside the hashed region
    if (id == 0)
      id = 1;
    g_pack.identity = id;
    // Room for strings built at run time (wrapped and prefixed copies).
    g_pack.region.reserve(
        std::min<size_t>(g_pack.region.size() + kWrapReserve, ps1::Memory::HOST_TEXT_MAX));
    g_pack.loaded = ps1::Memory::setHostText(g_pack.region.data(),
                                             static_cast<uint32_t>(g_pack.region.size()), id);
  }
  if (over)
    fmt::print(stderr, "[text] pack too large: {} strings left out (region cap {} bytes)\n", over,
               ps1::Memory::HOST_TEXT_MAX);
  fmt::print("[text] pack {}: {} files, {} entries, {} translated ({} bytes), {} unchanged, "
             "{} bad, {} duplicate keys, {} originals not matching their key, auto-wrap {}\n",
             dir.string(), files.size(), entries, g_pack.where.size(), g_pack.region.size(),
             unchanged, bad, dup, keyMismatch, g_pack.wrap ? "on" : "off");
}

void writeCoverage() {
  if (g_pack.coverageFile.empty())
    return;
  std::lock_guard<std::mutex> lock(g_coverageMutex);
  if (g_coverageLog) {
    std::fclose(g_coverageLog);
    g_coverageLog = nullptr;
  }
  std::ofstream out(g_pack.coverageFile, std::ios::binary);
  if (!out) {
    fmt::print(stderr, "[text] coverage: can't write {}\n", g_pack.coverageFile);
    return;
  }
  // Sorted by id so two runs diff cleanly.
  std::vector<std::pair<std::string, std::string>> seen;
  std::vector<std::string> unseen;
  for (const auto &[key, id] : g_pack.idOf) {
    const auto it = g_seen.find(key);
    if (it == g_seen.end()) {
      unseen.push_back(id);
      continue;
    }
    std::string via;
    for (int v = 0; v < static_cast<int>(Via::Count); ++v)
      if (it->second & (1u << v))
        via += (via.empty() ? "" : "+") + std::string(kViaName[v]);
    seen.emplace_back(id, via);
  }
  std::sort(seen.begin(), seen.end());
  std::sort(unseen.begin(), unseen.end());
  out << "# text-pack coverage: " << seen.size() << " seen, " << unseen.size() << " not seen\n";
  for (const auto &[id, via] : seen)
    out << via << ' ' << id << '\n';
  out << "# not seen\n";
  for (const auto &id : unseen)
    out << "- " << id << '\n';
  fmt::print("[text] coverage: {} of {} pack strings seen, written to {}\n", seen.size(),
             g_pack.idOf.size(), g_pack.coverageFile);
}

void recordSeen(uint64_t key, Via via) {
  if (g_pack.coverageFile.empty())
    return;
  std::lock_guard<std::mutex> lock(g_coverageMutex);
  uint32_t &mask = g_seen[key];
  const uint32_t bit = 1u << static_cast<int>(via);
  if (mask & bit)
    return;
  mask |= bit;
  if (g_coverageLog) {
    const auto id = g_pack.idOf.find(key);
    const std::string name =
        id != g_pack.idOf.end() ? id->second : fmt::format("key:{:016x}", key);
    std::fprintf(g_coverageLog, "%s %s\n", kViaName[static_cast<int>(via)], name.c_str());
    std::fflush(g_coverageLog);
  }
}

// The translated copy of the string at `addr`, or 0.
uint32_t lookup(recomp_context *ctx, uint32_t addr, Via via, uint64_t *keyOut = nullptr,
                size_t *lenOut = nullptr) {
  if (!g_pack.loaded || addr == 0)
    return 0;
  // Only strings in RAM or the scratchpad: never read I/O space (those reads
  // have side effects) or our own region.
  constexpr uint32_t kRam = 0x00200000, kScratch = 0x1F800000, kScratchSize = 0x400;
  const uint32_t phys = addr & 0x1FFFFFFFu;
  const bool inRam = phys < kRam;
  if (!inRam && !(phys >= kScratch && phys < kScratch + kScratchSize))
    return 0;
  ps1::Memory *mem = ctx->mem;
  uint8_t buf[kMaxString];
  size_t n = 0;
  while (n < kMaxString) {
    const uint32_t a = addr + static_cast<uint32_t>(n);
    if (inRam ? ((a & 0x1FFFFFFFu) >= kRam) : ((a & 0x1FFFFFFFu) >= kScratch + kScratchSize))
      return 0; // ran off the end of the area without a terminator
    const uint8_t b = mem->read8(a);
    if (b == vs_text::kTerminator)
      break;
    buf[n++] = b;
  }
  if (n == kMaxString)
    return 0;
  const uint64_t key = vs_text::fnv64(buf, n);
  const auto it = g_pack.where.find(key);
  if (it == g_pack.where.end())
    return 0;
  if (keyOut)
    *keyOut = key;
  if (lenOut)
    *lenOut = n;
  recordSeen(key, via);
  if (g_swaps.fetch_add(1, std::memory_order_relaxed) == 0)
    fmt::print("[text] first string swapped: 0x{:08X} -> 0x{:08X}\n", addr, it->second);
  return it->second;
}

// Append `bytes` (+ terminator) to the reserved tail of the host-text region
// and return its guest address, or 0 when the reserve is spent. Never
// reallocates: the CPU may be reading the region.
uint32_t appendRegion(const std::vector<uint8_t> &bytes) {
  auto &r = g_pack.region;
  const size_t need = bytes.size() + 2;
  if (r.size() + need > r.capacity() || r.size() + need > ps1::Memory::HOST_TEXT_MAX)
    return 0;
  const uint32_t addr = kHostTextGuest + static_cast<uint32_t>(r.size());
  r.insert(r.end(), bytes.begin(), bytes.end());
  r.push_back(vs_text::kTerminator);
  if (r.size() & 1)
    r.push_back(0xEB);
  ps1::Memory::setHostText(r.data(), static_cast<uint32_t>(r.size()), g_pack.identity);
  return addr;
}

// The pack string `key` re-flowed to the balloon `boxId`, or `plain` when it
// already fits (or the box is unknown).
uint32_t wrapFor(recomp_context *ctx, uint64_t key, uint32_t plain, uint32_t boxId) {
  const auto src = g_pack.src.find(key);
  if (src == g_pack.src.end() || boxId >= 8)
    return plain;
  ps1::Memory *mem = ctx->mem;
  const uint32_t box = kTextBoxes + boxId * kTextBoxSize;
  const int cpl = static_cast<int8_t>(mem->read8(box + kBoxCharsPerLine));
  const int boxLines = static_cast<int8_t>(mem->read8(box + kBoxLineCount));
  if (cpl <= 0 || cpl > 40)
    return plain; // not a script balloon (or not set up yet)
  // Box types 2 and 4 print in the fixed-width table 0; the rest use table 1.
  const uint32_t type = mem->read8(box) & 0xF;
  const int font = (type == 2 || type == 4) ? 0 : 1;
  const int cacheKey = cpl + font * 100;
  const auto cached = g_pack.wrapped.find({key, cacheKey});
  if (cached != g_pack.wrapped.end())
    return cached->second;
  uint8_t widths[vs_text::kWidthTableSize];
  for (int i = 0; i < vs_text::kWidthTableSize; ++i)
    widths[i] = mem->read8(kCharacterWidths + i);
  const auto &bytes = src->second.bytes;
  int lines = 0;
  const auto out = vs_text::wrap(bytes.data(), bytes.size(), widths,
                                 cpl * vs_text::kPixelsPerBoxChar, src->second.sp, font, &lines);
  uint32_t addr = plain;
  if (out != bytes) {
    if (const uint32_t a = appendRegion(out)) {
      addr = a;
      if (++g_pack.wrapCount == 1)
        fmt::print("[text] auto-wrap: first string re-flowed for a {}-char box\n", cpl);
    }
  }
  if (lines > boxLines && boxLines > 0 && ++g_pack.overflowWarned <= 5)
    fmt::print(stderr, "[text] auto-wrap: a string needs {} lines but the box holds {}\n", lines,
               boxLines);
  g_pack.wrapped[{key, cacheKey}] = addr;
  return addr;
}

// vs_battle_setTextBox(int boxId, char *str): a1 is the string (NULL polls).
void hook_text_box(recomp_context *ctx) {
  if (const uint64_t info = g_pack.pendingInfo) {
    g_pack.pendingInfo = 0;
    if (ctx->r[4] == 7 && ctx->r[5] != 0) {
      // The buffer's own two bytes, then the header the message carried.
      const uint32_t buf = ctx->r[5];
      const uint32_t n = 2 + g_pack.pendingInfoSkip;
      std::vector<uint8_t> out;
      uint64_t prefix = n;
      for (uint32_t i = 0; i < n; ++i) {
        out.push_back(ctx->mem->read8(buf + i));
        prefix |= static_cast<uint64_t>(out.back()) << (8 * (i + 1));
      }
      const auto cached = g_pack.prefixed.find({info, prefix});
      uint32_t addr = cached != g_pack.prefixed.end() ? cached->second : 0;
      if (!addr) {
        const auto src = g_pack.src.find(info);
        if (src != g_pack.src.end()) {
          out.insert(out.end(), src->second.bytes.begin(), src->second.bytes.end());
          addr = appendRegion(out);
          if (addr)
            g_pack.prefixed[{info, prefix}] = addr;
        }
      }
      if (addr) {
        psyq_entry_hook_set_arg(1, addr);
        return;
      }
    }
  }
  uint64_t key = 0;
  uint32_t t = lookup(ctx, ctx->r[5], Via::Box, &key);
  if (!t)
    return;
  if (g_pack.wrap)
    t = wrapFor(ctx, key, t, ctx->r[4]);
  psyq_entry_hook_set_arg(1, t);
}

// vs_battle_setMenuItem(row, x, y, w, backgroundWidth, char *text): the 6th
// argument is in the caller's outgoing area at sp+0x14.
void hook_menu_item(recomp_context *ctx) {
  const uint32_t slot = ctx->r[29] + 0x14;
  if (const uint32_t t = lookup(ctx, ctx->mem->read32(slot), Via::MenuItem))
    ctx->mem->write32(slot, t);
}

// vs_mainmenu_setInformationMessage(char *msg): note the key for the
// setTextBox(7, buffer) call the function makes next (see the top). The
// scroll lists' per-frame driver (MAINMENU 0x80100A5C) passes a row record's
// description field, which starts with a 0xF8 0x00 header before the text.
void hook_info(recomp_context *ctx) {
  uint64_t key = 0;
  const uint32_t msg = ctx->r[4];
  g_pack.pendingInfoSkip = 0;
  g_pack.pendingInfo = lookup(ctx, msg, Via::Info, &key) ? key : 0;
  if (!g_pack.pendingInfo && msg && ctx->mem->read8(msg) == kRowDescHeader &&
      ctx->mem->read8(msg + 1) == 0 && lookup(ctx, msg + 2, Via::Info, &key)) {
    g_pack.pendingInfo = key;
    g_pack.pendingInfoSkip = 2;
  }
}

// vs_battle_printf(char *dest, char *src): a1 is the template (or, from the
// {str:N} recursion, a name argument). The game expands it into a buffer of
// fixed size (96 bytes for some menu rows, 112 for a scene message), so a
// translation longer than the original could overrun it: those are left in
// the original language and reported (tools/text_wrap.py check flags them
// too). Not wrapped: the expanded text is only known after the call.
void hook_printf(recomp_context *ctx) {
  uint64_t key = 0;
  size_t origLen = 0;
  const uint32_t t = lookup(ctx, ctx->r[5], Via::Printf, &key, &origLen);
  if (!t)
    return;
  const auto src = g_pack.src.find(key);
  if (src != g_pack.src.end() && src->second.bytes.size() > origLen) {
    static std::set<uint64_t> warned;
    if (warned.insert(key).second && warned.size() <= 10) {
      const auto id = g_pack.idOf.find(key);
      fmt::print(stderr,
                 "[text] {}: kept in the original: a template the game formats into a fixed "
                 "buffer may not be longer than the original ({} > {} bytes)\n",
                 id != g_pack.idOf.end() ? id->second : fmt::format("{:016x}", key),
                 src->second.bytes.size(), origLen);
    }
    return;
  }
  psyq_entry_hook_set_arg(1, t);
}

// The memory-card screens (rood-reverse src/MENU/memcard.h, built into both
// MENU7.PRG and TITLE.PRG): printString(text, x, y, clut) draws from the
// pointer every frame (messages such as "Game saved.", slot labels), so a0 is
// swapped; initFileMenuElement(id, xy, wh, text) copies the text into a
// 32-byte field of a 52-byte element, so a3 is swapped only when the
// translation fits with its terminator (31 bytes).
constexpr size_t kFileMenuText = 31;

void hook_card_print(recomp_context *ctx) {
  if (const uint32_t t = lookup(ctx, ctx->r[4], Via::Card))
    psyq_entry_hook_set_arg(0, t);
}

void hook_card_element(recomp_context *ctx) {
  uint64_t key = 0;
  const uint32_t t = lookup(ctx, ctx->r[7], Via::Card, &key);
  if (!t)
    return;
  const auto src = g_pack.src.find(key);
  if (src != g_pack.src.end() && src->second.bytes.size() > kFileMenuText) {
    static std::set<uint64_t> warned;
    if (warned.insert(key).second && warned.size() <= 10) {
      const auto id = g_pack.idOf.find(key);
      fmt::print(stderr,
                 "[text] {}: kept in the original: a memory-card menu label holds at most {} "
                 "bytes ({})\n",
                 id != g_pack.idOf.end() ? id->second : fmt::format("{:016x}", key), kFileMenuText,
                 src->second.bytes.size());
    }
    return;
  }
  psyq_entry_hook_set_arg(3, t);
}

} // namespace

bool vs_text_translate(const uint8_t *orig, size_t n, std::vector<uint8_t> &out) {
  if (!g_pack.loaded || !orig || n == 0 || n >= kMaxString)
    return false;
  const auto it = g_pack.where.find(vs_text::fnv64(orig, n));
  if (it == g_pack.where.end())
    return false;
  size_t off = it->second - kHostTextGuest;
  out.clear();
  while (off < g_pack.region.size() && g_pack.region[off] != vs_text::kTerminator)
    out.push_back(g_pack.region[off++]);
  return true;
}

void vs_text_install_test_pack(
    const std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> &pairs) {
  ps1::Memory::setHostText(nullptr, 0, 0); // the old region is about to go
  g_pack = Pack{};
  for (const auto &[orig, tr] : pairs) {
    g_pack.where[vs_text::fnv64(orig.data(), orig.size())] =
        kHostTextGuest + static_cast<uint32_t>(g_pack.region.size());
    g_pack.src[vs_text::fnv64(orig.data(), orig.size())] = {tr, 0};
    g_pack.region.insert(g_pack.region.end(), tr.begin(), tr.end());
    g_pack.region.push_back(vs_text::kTerminator);
  }
  g_pack.region.reserve(g_pack.region.size() + kWrapReserve);
  g_pack.loaded = !pairs.empty();
  if (g_pack.loaded)
    ps1::Memory::setHostText(g_pack.region.data(), static_cast<uint32_t>(g_pack.region.size()), 1);
}

void vs_text_set_coverage(const char *file) {
  std::lock_guard<std::mutex> lock(g_coverageMutex);
  g_seen.clear();
  g_pack.idOf.clear();
  for (const auto &[key, addr] : g_pack.where)
    g_pack.idOf.emplace(key, fmt::format("key:{:016x}", key));
  openCoverage(file ? file : "");
}

std::string vs_text_coverage_file() { return g_pack.coverageFile; }

void vs_text_write_coverage() { writeCoverage(); }

void psyq_register_text() {
  loadPack();
  if (const char *cov = std::getenv("PS1_TEXT_COVERAGE"); cov && *cov && g_pack.loaded) {
    {
      std::lock_guard<std::mutex> lock(g_coverageMutex);
      openCoverage(cov);
    }
    std::atexit(writeCoverage);
    fmt::print("[text] coverage: recording to {}\n", g_pack.coverageFile);
  }
  psyq_register_arg_hook("vs_text_box", &hook_text_box);
  psyq_register_arg_hook("vs_text_printf", &hook_printf);
  psyq_register_entry_hook("vs_text_info", &hook_info);
  psyq_register_entry_hook("vs_text_menu_item", &hook_menu_item);
  psyq_register_arg_hook("vs_text_card_print", &hook_card_print);
  psyq_register_arg_hook("vs_text_card_element", &hook_card_element);
}
