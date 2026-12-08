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

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/vs_text_codec.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kHostTextGuest = 0x9F000000; // KSEG0 view of 0x1F000000
constexpr size_t kMaxString = 4096;             // longest original we hash

struct Pack {
  bool loaded = false;
  std::vector<uint8_t> region;                  // encoded strings, each ended by 0xE7
  std::unordered_map<uint64_t, uint32_t> where; // original's key -> guest address
};

Pack g_pack;
std::atomic<uint32_t> g_swaps{0};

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
  for (const auto &f : files) {
    std::ifstream in(f, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    for (const auto &e : vs_text::parsePack(ss.str())) {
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
      if (!byKey.emplace(e.fnv, std::move(bytes)).second)
        ++dup;
    }
  }
  size_t over = 0;
  for (auto &[key, bytes] : byKey) {
    // Never hand out an address past the region the CPU can see.
    const size_t need = bytes.size() + 2; // terminator + possible pad
    if (g_pack.region.size() + need > ps1::Memory::HOST_TEXT_MAX) {
      ++over;
      continue;
    }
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
    if (id == 0)
      id = 1;
    g_pack.loaded = ps1::Memory::setHostText(g_pack.region.data(),
                                             static_cast<uint32_t>(g_pack.region.size()), id);
  }
  if (over)
    fmt::print(stderr, "[text] pack too large: {} strings left out (region cap {} bytes)\n", over,
               ps1::Memory::HOST_TEXT_MAX);
  fmt::print("[text] pack {}: {} files, {} entries, {} translated ({} bytes), {} unchanged, "
             "{} bad, {} duplicate keys, {} originals not matching their key\n",
             dir.string(), files.size(), entries, g_pack.where.size(), g_pack.region.size(),
             unchanged, bad, dup, keyMismatch);
}

// The translated copy of the string at `addr`, or 0.
uint32_t lookup(recomp_context *ctx, uint32_t addr) {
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
  const auto it = g_pack.where.find(vs_text::fnv64(buf, n));
  if (it == g_pack.where.end())
    return 0;
  if (g_swaps.fetch_add(1, std::memory_order_relaxed) == 0)
    fmt::print("[text] first string swapped: 0x{:08X} -> 0x{:08X}\n", addr, it->second);
  return it->second;
}

// vs_battle_setTextBox(int boxId, char *str): a1 is the string (NULL polls).
void hook_text_box(recomp_context *ctx) {
  if (const uint32_t t = lookup(ctx, ctx->r[5]))
    psyq_entry_hook_set_arg(1, t);
}

// vs_battle_setMenuItem(row, x, y, w, backgroundWidth, char *text): the 6th
// argument is in the caller's outgoing area at sp+0x14.
void hook_menu_item(recomp_context *ctx) {
  const uint32_t slot = ctx->r[29] + 0x14;
  if (const uint32_t t = lookup(ctx, ctx->mem->read32(slot)))
    ctx->mem->write32(slot, t);
}

} // namespace

void psyq_register_text() {
  loadPack();
  psyq_register_arg_hook("vs_text_box", &hook_text_box);
  psyq_register_entry_hook("vs_text_menu_item", &hook_menu_item);
}
