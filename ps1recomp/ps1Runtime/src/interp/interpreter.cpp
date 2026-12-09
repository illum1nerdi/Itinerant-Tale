// Cached R3000A interpreter (runtime/interp/interpreter.h).
// Design and the rules it inherits from the archived recompiled path:
// docs/notes/interpreter.md.

#include <runtime/interp/interpreter.h>

#include <runtime/bios/bios.h>
#include <runtime/gte.h>
#include <runtime/memory.h>
#include <runtime/ps1_runtime_macros.h>
#include <runtime/psyq/psyq_registry.h>

// The recompiled side of the differential test (PS1_DIFF): the recompiler is
// archived (tag archive/recompiler-2026-12-08), so the stub answers "none".
using recomp_fn_ptr = void (*)(uint8_t *, recomp_context *);
recomp_fn_ptr recomp_lookup(uint32_t addr);
recomp_fn_ptr recomp_overlay_lookup(uint8_t *rdram, uint32_t addr);
void recomp_dispatch(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

#include <fmt/format.h>
#include <toml.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ps1::interp {

namespace {

constexpr uint32_t kRamSize = Memory::RAM_SIZE;
// Code pages for invalidation: small, so data next to code doesn't keep
// throwing the code away.
constexpr uint32_t kPageShift = 8;
constexpr uint32_t kPages = kRamSize >> kPageShift;
constexpr uint32_t kMaxBlockInstrs = 256;
// $ra while a call() runs: `jr` here ends the call. Not RAM, not a BIOS vector.
constexpr uint32_t kReturnSentinel = 0xFFFFFFF0u;
// Dropped blocks stay allocated until the next whole flush (a running block
// may be one of them); flush once this much is waste.
constexpr size_t kRetiredFlushBytes = 16u << 20;
constexpr size_t kArenaChunk = 1u << 20;

inline uint32_t normAddr(uint32_t a) { return (a & 0x1FFFFFFFu) | 0x80000000u; }

bool envOn(const char *name) {
  const char *e = std::getenv(name);
  return e && *e && std::strcmp(e, "0") != 0;
}

// PS1_INTERP_PROFILE: what the game thread is doing, sampled by a thread
// (guest code vs the runtime's work behind it), so the CPU's own ceiling
// shows apart from rendering, sound and the clock.
enum Zone : uint8_t { kZOutside, kZGuest, kZYield, kZHle, kZBios, kZIo, kZCompile, kZHook, kZones };
const char *const kZoneNames[kZones] = {"outside", "guest", "yield", "hle",
                                         "bios",    "io",    "compile", "hook"};
std::atomic<uint8_t> g_zone{kZOutside};
std::atomic<const char *> g_hleName{nullptr}; // the HLE function running (profile)
struct ZoneGuard {
  uint8_t prev;
  explicit ZoneGuard(uint8_t z) : prev(g_zone.load(std::memory_order_relaxed)) {
    g_zone.store(z, std::memory_order_relaxed);
  }
  ~ZoneGuard() { g_zone.store(prev, std::memory_order_relaxed); }
};

// Thrown out of a sandboxed (differential-test) run when the function does
// something that can't be rolled back or repeated: I/O, an HLE or BIOS call,
// an entry hook, an idle wait, too many instructions.
struct SandboxAbort {
  int why;
};
enum AbortWhy { kAbIo, kAbHle, kAbBios, kAbHook, kAbIdle, kAbLimit, kAbException, kAbCount };
const char *const kAbortNames[kAbCount] = {"io", "hle", "bios", "hook", "idle", "limit",
                                           "exception"};

} // namespace

// Op kinds: the block executor is one switch over these (handlers inline
// into it, so the register file pointer stays in a host register).
enum OpFn : uint8_t {
  op_none = 0, // shapes the block only (j): never stored
  op_nop,
  op_sll,
  op_srl,
  op_sra,
  op_sllv,
  op_srlv,
  op_srav,
  op_addu,
  op_subu,
  op_and,
  op_or,
  op_move,
  op_xor,
  op_nor,
  op_slt,
  op_sltu,
  op_addiu,
  op_li,
  op_slti,
  op_sltiu,
  op_andi,
  op_ori,
  op_xori,
  op_mfhi,
  op_mflo,
  op_mthi,
  op_mtlo,
  op_mult,
  op_multu,
  op_div,
  op_divu,
  op_syscall,
  op_break,
  op_mfc0,
  op_mtc0,
  op_mfc2,
  op_mfc2_r0,
  op_cfc2,
  op_mtc2,
  op_ctc2,
  op_lwc2,
  op_swc2,
  op_gte_RTPS,
  op_gte_NCLIP,
  op_gte_OP,
  op_gte_DPCS,
  op_gte_INTPL,
  op_gte_NCDS,
  op_gte_CDP,
  op_gte_NCDT,
  op_gte_NCCS,
  op_gte_CC,
  op_gte_NCS,
  op_gte_NCT,
  op_gte_SQR,
  op_gte_DCPL,
  op_gte_DPCT,
  op_gte_AVSZ3,
  op_gte_AVSZ4,
  op_gte_RTPT,
  op_gte_GPF,
  op_gte_GPL,
  op_gte_NCCT,
  op_gte_MVMVA,
  op_commit,
  op_lwl,
  op_lwr,
  op_sb,
  op_sh,
  op_sw,
  op_swl,
  op_swr,
  op_beq,
  op_bne,
  op_b,
  op_blez,
  op_bgtz,
  op_bltz,
  op_bgez,
  op_bltzal,
  op_bgezal,
  op_jal,
  op_jr,
  op_jalr,
  op_flagpatch,
  op_load_base, // + LoadKind: lb, lbu, lh, lhu, lw
  op_load_delayed_base = op_load_base + 5,
  op_load_discard_base = op_load_delayed_base + 5,
  op_kind_count = op_load_discard_base + 5,
};
enum LoadKind { kLB, kLBU, kLH, kLHU, kLW };
template <int K> constexpr OpFn op_load = static_cast<OpFn>(op_load_base + K);
template <int K> constexpr OpFn op_load_delayed = static_cast<OpFn>(op_load_delayed_base + K);
template <int K> constexpr OpFn op_load_discard = static_cast<OpFn>(op_load_discard_base + K);

// One pre-decoded instruction. `imm` is the sign- or zero-extended immediate
// (or a LUI's shifted value, or an index); `pc` its guest address.
struct Op {
  OpFn fn;
  uint32_t imm;
  uint32_t pc;
  uint8_t rs, rt, rd, sa;
};

enum class Term : uint8_t {
  Fall,    // runs into the next block (split at a hook address or the size cap)
  Branch,  // conditional branch: taken -> target, else next
  Jump,    // j / jal: target
  JumpReg, // jr / jalr: Impl::jtarget
  Hle,     // a PsyQ function the runtime implements: run it, return to $ra
  Bios,    // A0/B0/C0 vectors, their sentinels, null: run it, return to $ra
};

enum Yield : uint8_t { kYieldNone, kYieldDrain, kYieldIdle, kYieldPump };

// How control reached a block: entry hooks fire unless it is a loop's back
// edge (the archived recompiled path called a function's hook on entry, not when a
// loop inside it branches back to its first instruction).
enum class Via : uint8_t { Call, Fall, Jump, BranchFwd, BranchBack };

enum BiosKind : uint8_t { kBiosNull, kBiosA, kBiosB, kBiosC, kBiosAIdx, kBiosBIdx, kBiosCIdx };

struct EntryHook {
  std::string name;
  std::string module;
  std::vector<uint32_t> fingerprint; // words at the address when `module` is resident
};

struct HookInfo {
  std::string hle;               // psyq_dispatch name, or empty
  std::vector<EntryHook> entries; // psyq_entry_hook names
};

struct PatchInfo {
  uint32_t expected, replacement;
  std::string flag;
};

struct FlagOps {
  const char *flag;
  Op on, off;
};

struct Block {
  uint32_t pc;      // guest start address (virtual)
  uint32_t phys;    // RAM offset of the first instruction
  uint32_t physEnd; // RAM offset past the last one
  uint32_t next;    // fall-through / not-taken address
  uint32_t target;  // branch / jump target
  uint32_t branchPc;
  Term term;
  uint8_t yield;
  uint8_t biosKind;
  bool valid;
  bool backward; // conditional branch with target <= its own address
  bool special;  // HLE / BIOS / hooked / verified: the slow path in run()
  const HookInfo *hook;
  uint32_t nInstr;
  uint32_t nops;
  Block *link[3]; // successor cache: [0] next/target of a jump, [1] taken, [2] last jr target
  const uint32_t *words; // PS1_INTERP_VERIFY: the words decoded
  Op ops[1];
};

struct Interpreter::Impl {
  recomp_context *ctx = nullptr;
  Memory *mem = nullptr;
  uint8_t *ram = nullptr;
  uint8_t *scratch = nullptr;
  uint32_t *r = nullptr;

  // Latches between an op and its block's terminator (saved across nested calls).
  bool taken = false;
  uint32_t jtarget = 0;
  uint32_t ldVal = 0;
  uint32_t retPc = kReturnSentinel; // where the innermost call() returns to
  uint32_t retSp = 0;    // ... with this $sp (in-place calls only)
  bool retInPlace = false;

  // Block cache.
  std::vector<Block *> table; // by RAM word index
  std::vector<uint8_t> pageHasCode;
  std::vector<std::vector<Block *>> pageBlocks;
  std::vector<std::unique_ptr<uint8_t[]>> chunks;
  size_t chunkUsed = kArenaChunk;
  size_t retiredBytes = 0;
  std::deque<FlagOps> flagOps;
  int depth = 0;
  // Save states: the depth whose backward-branch yield is in progress (0:
  // none) and where execution continues after it (atSafePoint).
  int yieldDepth = 0;
  uint32_t yieldPc = 0;
  uint8_t yieldVia = 0;
  bool flushPending = false;
  size_t liveBlocks = 0;

  // Something to look at before the next block: reported writes, a flush.
  std::atomic<bool> attention{false};
  std::mutex extMu;
  std::vector<std::pair<uint32_t, uint32_t>> extRanges;

  // Metadata.
  std::unordered_map<uint32_t, HookInfo> hooks;
  std::unordered_set<uint32_t> idle, pump;
  std::unordered_map<uint32_t, std::vector<PatchInfo>> patches;

  Stats st;
  bool verify = envOn("PS1_INTERP_VERIFY");
  bool statsOn = envOn("PS1_INTERP_STATS");
  bool permissive = envOn("PS1_DISPATCH_PERMISSIVE");

  // Differential test (PS1_DIFF=N): see diffTest().
  struct Diff {
    bool on = false;
    uint32_t perTarget = 0, every = 0;
    uint64_t calls = 0, tests = 0, pure = 0, noRecomp = 0, diverged = 0, recompThrew = 0;
    uint64_t aborted[kAbCount] = {};
    std::unordered_map<uint32_t, uint32_t> tested; // target -> tests run
    std::unordered_set<uint32_t> divergedAt;
    std::unordered_set<uint32_t> stubs; // [[stubs]]: not comparable
    std::vector<uint8_t> preRam, postRam;
    uint8_t preScratch[1024], postScratch[1024];
    recomp_context preCtx, postCtx;
    std::chrono::steady_clock::time_point lastReport = std::chrono::steady_clock::now();
    bool busy = false;
  } diff;
  bool sandbox = false;
  uint64_t sandboxStart = 0;
  std::chrono::steady_clock::time_point lastReport = std::chrono::steady_clock::now();
  uint64_t lastReportInstr = 0;

  Impl() {
    table.assign(kRamSize / 4, nullptr);
    pageHasCode.assign(kPages, 0);
    pageBlocks.resize(kPages);
    if (const char *e = std::getenv("PS1_DIFF"); e && *e && std::strcmp(e, "0") != 0) {
      diff.on = true;
      diff.perTarget = static_cast<uint32_t>(std::max(1L, std::strtol(e, nullptr, 0)));
      if (const char *k = std::getenv("PS1_DIFF_EVERY"))
        diff.every = static_cast<uint32_t>(std::strtoul(k, nullptr, 0));
      fmt::print("[diff] differential test on: {} tests per function{}\n", diff.perTarget,
                 diff.every ? fmt::format(", and every {}th call", diff.every) : std::string());
    }
    if (envOn("PS1_INTERP_PROFILE"))
      startProfiler();
  }

  // PS1_INTERP_PROFILE=1: samples g_zone every 100 us (a thread that spins,
  // yielding: OS sleeps are 1-15.6 ms coarse; a benchmark mode); every 5 s
  // prints the share of the game thread's time in each zone.
  static void startProfiler() {
    std::thread([] {
      uint64_t counts[kZones] = {};
      uint64_t total = 0;
      std::unordered_map<const char *, uint64_t> hle;
      auto last = std::chrono::steady_clock::now();
      for (;;) {
        for (const auto t = std::chrono::steady_clock::now();
             std::chrono::steady_clock::now() - t < std::chrono::microseconds(100);)
          std::this_thread::yield();
        const uint8_t z = g_zone.load(std::memory_order_relaxed);
        ++counts[z];
        ++total;
        if (z == kZHle)
          ++hle[g_hleName.load(std::memory_order_relaxed)];
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(5))
          continue;
        last = now;
        std::string line;
        for (int z = 0; z < kZones; ++z)
          line += fmt::format(" {} {:.1f}%", kZoneNames[z], 100.0 * counts[z] / total);
        std::vector<std::pair<uint64_t, const char *>> top;
        for (auto &[name, c] : hle)
          top.emplace_back(c, name);
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 4; ++i)
          line += fmt::format("{} {} {:.1f}%", i ? "," : "; hle:",
                              top[i].second ? top[i].second : "?", 100.0 * top[i].first / total);
        hle.clear();
        fmt::print("[interp-prof]{} ({} samples)\n", line, total);
        std::fill(std::begin(counts), std::end(counts), 0);
        total = 0;
      }
    }).detach();
  }

  // Runs the guest function at `addr` until it returns (Interpreter::call).
  // Nested calls (interrupts, callbacks, a store that runs one) come from
  // inside an op or a terminator: keep the outer block's latches.
  // `inPlace` (the differential test's sandbox): keep $ra and stop when
  // execution reaches it, as the call from guest code would, so what the
  // callee saves of $ra matches the recompiled run.
  void callGuest(uint32_t addr, bool inPlace = false) {
    struct Frame {
      Impl &I;
      bool taken;
      uint32_t jtarget, ldVal, retPc, retSp;
      bool retInPlace;
      ~Frame() {
        I.taken = taken;
        I.jtarget = jtarget;
        I.ldVal = ldVal;
        I.retPc = retPc;
        I.retSp = retSp;
        I.retInPlace = retInPlace;
        --I.depth;
      }
    } frame{*this, taken, jtarget, ldVal, retPc, retSp, retInPlace};
    ZoneGuard zone(kZGuest);
    ++depth;
    if (inPlace) {
      retPc = r[31];
      retSp = r[29]; // a recursive call returning to the same address isn't this one
      retInPlace = true;
      run(addr, Via::Call);
      return;
    }
    const uint32_t ra = r[31];
    r[31] = retPc = kReturnSentinel;
    retInPlace = false;
    run(addr, Via::Call);
    r[31] = ra;
  }

  void attach(recomp_context *c) {
    ctx = c;
    r = c->r;
    if (mem != c->mem) {
      mem = c->mem;
      ram = mem->ramPtr();
      scratch = mem->scratchpadPtr();
      // Never free blocks under a running outer block: flush at the top.
      if (depth > 0)
        requestFlush();
      else
        flushNow();
    }
  }

  // ---- memory ----------------------------------------------------------

  void *alloc(size_t bytes) {
    bytes = (bytes + 15) & ~size_t(15);
    if (chunkUsed + bytes > kArenaChunk || chunks.empty()) {
      chunks.emplace_back(new uint8_t[std::max(bytes, kArenaChunk)]);
      chunkUsed = 0;
    }
    void *p = chunks.back().get() + chunkUsed;
    chunkUsed += bytes;
    return p;
  }

  void flushNow() {
    std::fill(table.begin(), table.end(), nullptr);
    for (uint32_t i = 0; i < kPages; ++i) {
      if (pageHasCode[i]) {
        pageBlocks[i].clear();
        pageHasCode[i] = 0;
      }
    }
    chunks.clear();
    chunkUsed = kArenaChunk;
    retiredBytes = 0;
    flagOps.clear();
    flushPending = false;
    liveBlocks = 0;
    ++st.flushes;
  }

  void kill(Block *b) {
    if (!b->valid)
      return;
    b->valid = false;
    if (table[b->phys >> 2] == b)
      table[b->phys >> 2] = nullptr;
    retiredBytes += sizeof(Block) + b->nops * sizeof(Op);
    --liveBlocks;
    ++st.invalidated;
    if (retiredBytes > kRetiredFlushBytes)
      requestFlush();
  }

  void invalidateRange(uint32_t phys, uint32_t len) {
    if (len == 0 || phys >= kRamSize)
      return;
    const uint32_t end = std::min<uint32_t>(kRamSize, phys + len);
    for (uint32_t pg = phys >> kPageShift; pg <= (end - 1) >> kPageShift; ++pg) {
      if (!pageHasCode[pg])
        continue;
      auto &v = pageBlocks[pg];
      for (Block *b : v)
        if (b->valid && b->phys < end && phys < b->physEnd)
          kill(b);
      v.erase(std::remove_if(v.begin(), v.end(), [](Block *b) { return !b->valid; }), v.end());
      if (v.empty())
        pageHasCode[pg] = 0;
    }
  }

  void requestFlush() {
    flushPending = true;
    attention.store(true, std::memory_order_relaxed); // look at the top of the next block
  }

  void drainExternal() {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    {
      std::lock_guard<std::mutex> lk(extMu);
      ranges.swap(extRanges);
    }
    for (auto &[p, n] : ranges)
      invalidateRange(p, n);
  }

  // ---- guest memory access ----------------------------------------------

  static uint32_t ramIndex(uint32_t a) { return Memory::toPhysical(a); }
  // The first 2 MB of KUSEG/KSEG0 (where nearly every access goes): one test
  // instead of Memory::toPhysical's chain. Anything else takes ramIndex.
  static uint32_t ramIndexFast(uint32_t a) {
    return (a & 0x7FE00000u) == 0 ? (a & 0x1FFFFFu) : ramIndex(a);
  }

  // Loads: RAM inline; the scratchpad (VS keeps hot data there) and I/O
  // out of line.
  template <typename T> T load(uint32_t a) {
    const uint32_t p = ramIndexFast(a);
    if (p <= kRamSize - sizeof(T)) [[likely]] {
      T v;
      std::memcpy(&v, ram + p, sizeof(T));
      return v;
    }
    return loadSlow<T>(a, p);
  }
  template <typename T> [[gnu::noinline]] T loadSlow(uint32_t a, uint32_t p) {
    const uint32_t sp = p - Memory::SCRATCHPAD_BASE;
    if (sp <= Memory::SCRATCHPAD_SIZE - sizeof(T)) {
      T v;
      std::memcpy(&v, scratch + sp, sizeof(T));
      return v;
    }
    if (sandbox)
      sandboxIo(a);
    ZoneGuard z(kZIo);
    if constexpr (sizeof(T) == 4)
      return mem->read32(a);
    else if constexpr (sizeof(T) == 2)
      return mem->read16(a);
    else
      return mem->read8(a);
  }
  uint32_t rd32(uint32_t a) { return load<uint32_t>(a); }
  uint16_t rd16(uint32_t a) { return load<uint16_t>(a); }
  uint8_t rd8(uint32_t a) { return load<uint8_t>(a); }
  // In a sandboxed run only RAM and the scratchpad may be touched.
  void sandboxIo(uint32_t a) {
    const uint32_t p = ramIndex(a);
    if (p < 0x1F800000u || p >= 0x1F800400u)
      throw SandboxAbort{kAbIo};
  }
  // Stores: RAM straight from here unless the write watchpoint or the write
  // log covers the word (then Memory, as the archived recompiled path did: I/O,
  // watchpoints, logs). Either way a store into cached code drops the blocks
  // it hits; the page test is one byte load on the fast path.
  template <typename T> void store(uint32_t a, T v) {
    const uint32_t p = ramIndexFast(a);
    if (p <= kRamSize - sizeof(T) && !mem->ramStoreObserved(p)) [[likely]] {
      std::memcpy(ram + p, &v, sizeof(T));
      std::atomic_thread_fence(std::memory_order_release); // as Memory::write*
      if ((pageHasCode[p >> kPageShift] | pageHasCode[(p + sizeof(T) - 1) >> kPageShift]))
          [[unlikely]]
        invalidateRange(p, sizeof(T));
      return;
    }
    storeSlow(a, v);
  }
  template <typename T> [[gnu::noinline]] void storeSlow(uint32_t a, T v) {
    const uint32_t p = ramIndex(a);
    const uint32_t sp = p - Memory::SCRATCHPAD_BASE;
    if (sp <= Memory::SCRATCHPAD_SIZE - sizeof(T)) {
      std::memcpy(scratch + sp, &v, sizeof(T));
      return;
    }
    // In a test, a watched or logged RAM word would fire host callbacks
    // (the BIOS's INT2 watchpoint delivers an interrupt): not repeatable.
    if (sandbox && p < kRamSize)
      throw SandboxAbort{kAbIo};
    if (sandbox)
      sandboxIo(a);
    {
      ZoneGuard z(kZIo);
      if constexpr (sizeof(T) == 4)
        mem->write32(a, v);
      else if constexpr (sizeof(T) == 2)
        mem->write16(a, v);
      else
        mem->write8(a, v);
    }
    if (p < kRamSize && (pageHasCode[p >> kPageShift] ||
                         pageHasCode[std::min(kRamSize - 1, p + uint32_t(sizeof(T)) - 1) >> kPageShift]))
      invalidateRange(p, sizeof(T));
  }
  void wr32(uint32_t a, uint32_t v) { store<uint32_t>(a, v); }
  void wr16(uint32_t a, uint16_t v) { store<uint16_t>(a, v); }
  void wr8(uint32_t a, uint8_t v) { store<uint8_t>(a, v); }

  // ---- decode -------------------------------------------------------------

  Block *newBlock(uint32_t pc, uint32_t nops) {
    auto *b = static_cast<Block *>(alloc(sizeof(Block) + (nops ? nops - 1 : 0) * sizeof(Op)));
    std::memset(b, 0, sizeof(Block));
    b->pc = pc;
    b->phys = Memory::toPhysical(pc);
    b->physEnd = b->phys;
    b->valid = true;
    b->nops = nops;
    return b;
  }

  Block *compile(uint32_t pc);
  void run(uint32_t pc, Via via);
  void runHooks(const Block *b);
  void diffTest(uint32_t target);
  void diffSnapshot(recomp_context &c, std::vector<uint8_t> &ramOut, uint8_t *scratchOut);
  void diffRestore();
  void diffReport(bool final);
  [[noreturn]] void fatalTarget(uint32_t pc);
  void report();
};

namespace {

using Impl = Interpreter::Impl;

#define H(name) static inline void name(Impl &I, uint32_t *r, const Op &o)

void execOps(Impl &I, uint32_t *r, const Op *op, uint32_t n);

// ---- ALU --------------------------------------------------------------------
H(h_nop) { (void)I, (void)r, (void)o; }
H(h_sll) { r[o.rd] = r[o.rt] << o.sa; }
H(h_srl) { r[o.rd] = r[o.rt] >> o.sa; }
H(h_sra) { r[o.rd] = static_cast<uint32_t>(static_cast<int32_t>(r[o.rt]) >> o.sa); }
H(h_sllv) { r[o.rd] = r[o.rt] << (r[o.rs] & 31); }
H(h_srlv) { r[o.rd] = r[o.rt] >> (r[o.rs] & 31); }
H(h_srav) {
  r[o.rd] = static_cast<uint32_t>(static_cast<int32_t>(r[o.rt]) >> (r[o.rs] & 31));
}
H(h_addu) { r[o.rd] = r[o.rs] + r[o.rt]; }
H(h_subu) { r[o.rd] = r[o.rs] - r[o.rt]; }
H(h_and) { r[o.rd] = r[o.rs] & r[o.rt]; }
H(h_or) { r[o.rd] = r[o.rs] | r[o.rt]; }
H(h_move) { r[o.rd] = r[o.rs]; } // or rd, rs, zero / addu rd, rs, zero
H(h_xor) { r[o.rd] = r[o.rs] ^ r[o.rt]; }
H(h_nor) { r[o.rd] = ~(r[o.rs] | r[o.rt]); }
H(h_slt) {
  r[o.rd] = static_cast<int32_t>(r[o.rs]) < static_cast<int32_t>(r[o.rt]) ? 1 : 0;
}
H(h_sltu) { r[o.rd] = r[o.rs] < r[o.rt] ? 1 : 0; }
H(h_addiu) { r[o.rt] = r[o.rs] + o.imm; }
H(h_li) { r[o.rt] = o.imm; } // addiu/ori rt, zero, imm and lui
H(h_slti) {
  r[o.rt] = static_cast<int32_t>(r[o.rs]) < static_cast<int32_t>(o.imm) ? 1 : 0;
}
H(h_sltiu) { r[o.rt] = r[o.rs] < o.imm ? 1 : 0; }
H(h_andi) { r[o.rt] = r[o.rs] & o.imm; }
H(h_ori) { r[o.rt] = r[o.rs] | o.imm; }
H(h_xori) { r[o.rt] = r[o.rs] ^ o.imm; }

H(h_mfhi) { r[o.rd] = I.ctx->hi; }
H(h_mflo) { r[o.rd] = I.ctx->lo; }
H(h_mthi) { I.ctx->hi = r[o.rs]; }
H(h_mtlo) { I.ctx->lo = r[o.rs]; }
H(h_mult) {
  const int64_t p = static_cast<int64_t>(static_cast<int32_t>(r[o.rs])) *
                    static_cast<int32_t>(r[o.rt]);
  I.ctx->lo = static_cast<uint32_t>(p);
  I.ctx->hi = static_cast<uint32_t>(static_cast<uint64_t>(p) >> 32);
}
H(h_multu) {
  const uint64_t p = static_cast<uint64_t>(r[o.rs]) * r[o.rt];
  I.ctx->lo = static_cast<uint32_t>(p);
  I.ctx->hi = static_cast<uint32_t>(p >> 32);
}
H(h_div) { DO_DIV(I.ctx, r[o.rs], r[o.rt]); }
H(h_divu) { DO_DIVU(I.ctx, r[o.rs], r[o.rt]); }

// ---- system -----------------------------------------------------------------
// SYSCALL / BREAK / RFE / COP0 moves exactly as the archived recompiled path emitted them.
H(h_syscall) {
  (void)o;
  SYSCALL(I.ctx);
}
H(h_break) {
  I.ctx->pc = o.pc;
  throw ps1::CpuException(ps1::ExceptionCause::Bp);
}
H(h_mfc0) { r[o.rt] = I.ctx->cop0[o.rd & 15]; }
H(h_mtc0) { I.ctx->cop0[o.rd & 15] = r[o.rt]; }

// ---- GTE --------------------------------------------------------------------
H(h_mfc2) { r[o.rt] = ps1::GTE::readData(I.ctx, o.rd); }
H(h_mfc2_r0) { (void)ps1::GTE::readData(I.ctx, o.rd); }
H(h_cfc2) { r[o.rt] = I.ctx->cop2c[o.rd]; }
H(h_mtc2) { ps1::GTE::writeData(I.ctx, o.rd, r[o.rt]); }
H(h_ctc2) { I.ctx->cop2c[o.rd] = r[o.rt]; }
H(h_lwc2) { ps1::GTE::writeData(I.ctx, o.rt, I.rd32(r[o.rs] + o.imm)); }
H(h_swc2) { I.wr32(r[o.rs] + o.imm, ps1::GTE::readData(I.ctx, o.rt)); }

#define GTE_OP(N)                                                                                  \
  H(h_gte_##N) { ps1::GTE::N(I.ctx, (o.sa & 1) != 0, (o.sa & 2) != 0); }
GTE_OP(RTPS)
GTE_OP(NCLIP)
GTE_OP(OP)
GTE_OP(DPCS)
GTE_OP(INTPL)
GTE_OP(NCDS)
GTE_OP(CDP)
GTE_OP(NCDT)
GTE_OP(NCCS)
GTE_OP(CC)
GTE_OP(NCS)
GTE_OP(NCT)
GTE_OP(SQR)
GTE_OP(DCPL)
GTE_OP(DPCT)
GTE_OP(AVSZ3)
GTE_OP(AVSZ4)
GTE_OP(RTPT)
GTE_OP(GPF)
GTE_OP(GPL)
GTE_OP(NCCT)
#undef GTE_OP
H(h_gte_MVMVA) { ps1::GTE::MVMVA(I.ctx, o.rs, o.rt, o.rd, (o.sa & 1) != 0, (o.sa & 2) != 0); }

// ---- loads / stores -----------------------------------------------------------
template <int K> inline uint32_t doLoad(Impl &I, uint32_t a) {
  if constexpr (K == kLB)
    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(I.rd8(a))));
  else if constexpr (K == kLBU)
    return I.rd8(a);
  else if constexpr (K == kLH)
    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(I.rd16(a))));
  else if constexpr (K == kLHU)
    return I.rd16(a);
  else
    return I.rd32(a);
}
template <int K> H(h_load) { r[o.rt] = doLoad<K>(I, r[o.rs] + o.imm); }
// Load delay: the next instruction reads the old register; h_commit writes it.
template <int K> H(h_load_delayed) { I.ldVal = doLoad<K>(I, r[o.rs] + o.imm); }
// Load to $zero, or one the next instruction overwrites: the read only.
template <int K> H(h_load_discard) { (void)doLoad<K>(I, r[o.rs] + o.imm); }
H(h_commit) { r[o.rt] = I.ldVal; }

H(h_lwl) {
  const uint32_t addr = r[o.rs] + o.imm;
  const uint32_t word = I.rd32(addr & ~3u);
  const uint32_t rt = r[o.rt];
  switch (addr & 3u) {
  case 0: r[o.rt] = (rt & 0x00FFFFFFu) | (word << 24); break;
  case 1: r[o.rt] = (rt & 0x0000FFFFu) | (word << 16); break;
  case 2: r[o.rt] = (rt & 0x000000FFu) | (word << 8); break;
  default: r[o.rt] = word; break;
  }
}
H(h_lwr) {
  const uint32_t addr = r[o.rs] + o.imm;
  const uint32_t word = I.rd32(addr & ~3u);
  const uint32_t rt = r[o.rt];
  switch (addr & 3u) {
  case 0: r[o.rt] = word; break;
  case 1: r[o.rt] = (rt & 0xFF000000u) | (word >> 8); break;
  case 2: r[o.rt] = (rt & 0xFFFF0000u) | (word >> 16); break;
  default: r[o.rt] = (rt & 0xFFFFFF00u) | (word >> 24); break;
  }
}
H(h_sb) { I.wr8(r[o.rs] + o.imm, static_cast<uint8_t>(r[o.rt])); }
H(h_sh) { I.wr16(r[o.rs] + o.imm, static_cast<uint16_t>(r[o.rt])); }
H(h_sw) { I.wr32(r[o.rs] + o.imm, r[o.rt]); }
H(h_swl) {
  const uint32_t addr = r[o.rs] + o.imm, aligned = addr & ~3u;
  uint32_t word = I.rd32(aligned);
  const uint32_t rt = r[o.rt];
  switch (addr & 3u) {
  case 0: word = (word & 0xFFFFFF00u) | (rt >> 24); break;
  case 1: word = (word & 0xFFFF0000u) | (rt >> 16); break;
  case 2: word = (word & 0xFF000000u) | (rt >> 8); break;
  default: word = rt; break;
  }
  I.wr32(aligned, word);
}
H(h_swr) {
  const uint32_t addr = r[o.rs] + o.imm, aligned = addr & ~3u;
  uint32_t word = I.rd32(aligned);
  const uint32_t rt = r[o.rt];
  switch (addr & 3u) {
  case 0: word = rt; break;
  case 1: word = (word & 0x000000FFu) | (rt << 8); break;
  case 2: word = (word & 0x0000FFFFu) | (rt << 16); break;
  default: word = (word & 0x00FFFFFFu) | (rt << 24); break;
  }
  I.wr32(aligned, word);
}

// ---- branches / jumps ---------------------------------------------------------
// Conditions are read before the delay slot runs (hardware order).
H(h_beq) { I.taken = r[o.rs] == r[o.rt]; }
H(h_bne) { I.taken = r[o.rs] != r[o.rt]; }
H(h_b) { (void)r, (void)o, I.taken = true; }
H(h_blez) { I.taken = static_cast<int32_t>(r[o.rs]) <= 0; }
H(h_bgtz) { I.taken = static_cast<int32_t>(r[o.rs]) > 0; }
H(h_bltz) { I.taken = static_cast<int32_t>(r[o.rs]) < 0; }
H(h_bgez) { I.taken = static_cast<int32_t>(r[o.rs]) >= 0; }
H(h_bltzal) {
  I.taken = static_cast<int32_t>(r[o.rs]) < 0;
  r[31] = o.pc + 8;
}
H(h_bgezal) {
  I.taken = static_cast<int32_t>(r[o.rs]) >= 0;
  r[31] = o.pc + 8;
}
H(h_jal) { r[31] = o.pc + 8; }
H(h_jr) { I.jtarget = r[o.rs]; }
H(h_jalr) {
  const uint32_t t = r[o.rs];
  if (o.rd)
    r[o.rd] = o.pc + 8;
  I.jtarget = t;
}

H(h_flagpatch) {
  const FlagOps &f = I.flagOps[o.imm];
  execOps(I, r, recomp_flag(f.flag) ? &f.on : &f.off, 1);
}

#undef H

// The block executor: one switch, the handlers inlined into it, itself inlined
// into run() (measured: +8-10% CPU-only in game; a threaded-code form with
// GCC labels-as-values measured the same in game, so the portable switch stays).
#if defined(__GNUC__)
[[gnu::always_inline]] inline
#endif
void execBlock(Impl &I, uint32_t *r, const Op *op, uint32_t n) {
  for (const Op *end = op + n; op != end; ++op) {
    const Op &o = *op;
    switch (o.fn) {
    case op_none: // a flagged patch's j (block shape only): nothing to run
    case op_nop: h_nop(I, r, o); break;
    case op_sll: h_sll(I, r, o); break;
    case op_srl: h_srl(I, r, o); break;
    case op_sra: h_sra(I, r, o); break;
    case op_sllv: h_sllv(I, r, o); break;
    case op_srlv: h_srlv(I, r, o); break;
    case op_srav: h_srav(I, r, o); break;
    case op_addu: h_addu(I, r, o); break;
    case op_subu: h_subu(I, r, o); break;
    case op_and: h_and(I, r, o); break;
    case op_or: h_or(I, r, o); break;
    case op_move: h_move(I, r, o); break;
    case op_xor: h_xor(I, r, o); break;
    case op_nor: h_nor(I, r, o); break;
    case op_slt: h_slt(I, r, o); break;
    case op_sltu: h_sltu(I, r, o); break;
    case op_addiu: h_addiu(I, r, o); break;
    case op_li: h_li(I, r, o); break;
    case op_slti: h_slti(I, r, o); break;
    case op_sltiu: h_sltiu(I, r, o); break;
    case op_andi: h_andi(I, r, o); break;
    case op_ori: h_ori(I, r, o); break;
    case op_xori: h_xori(I, r, o); break;
    case op_mfhi: h_mfhi(I, r, o); break;
    case op_mflo: h_mflo(I, r, o); break;
    case op_mthi: h_mthi(I, r, o); break;
    case op_mtlo: h_mtlo(I, r, o); break;
    case op_mult: h_mult(I, r, o); break;
    case op_multu: h_multu(I, r, o); break;
    case op_div: h_div(I, r, o); break;
    case op_divu: h_divu(I, r, o); break;
    case op_syscall: h_syscall(I, r, o); break;
    case op_break: h_break(I, r, o); break;
    case op_mfc0: h_mfc0(I, r, o); break;
    case op_mtc0: h_mtc0(I, r, o); break;
    case op_mfc2: h_mfc2(I, r, o); break;
    case op_mfc2_r0: h_mfc2_r0(I, r, o); break;
    case op_cfc2: h_cfc2(I, r, o); break;
    case op_mtc2: h_mtc2(I, r, o); break;
    case op_ctc2: h_ctc2(I, r, o); break;
    case op_lwc2: h_lwc2(I, r, o); break;
    case op_swc2: h_swc2(I, r, o); break;
    case op_gte_RTPS: h_gte_RTPS(I, r, o); break;
    case op_gte_NCLIP: h_gte_NCLIP(I, r, o); break;
    case op_gte_OP: h_gte_OP(I, r, o); break;
    case op_gte_DPCS: h_gte_DPCS(I, r, o); break;
    case op_gte_INTPL: h_gte_INTPL(I, r, o); break;
    case op_gte_NCDS: h_gte_NCDS(I, r, o); break;
    case op_gte_CDP: h_gte_CDP(I, r, o); break;
    case op_gte_NCDT: h_gte_NCDT(I, r, o); break;
    case op_gte_NCCS: h_gte_NCCS(I, r, o); break;
    case op_gte_CC: h_gte_CC(I, r, o); break;
    case op_gte_NCS: h_gte_NCS(I, r, o); break;
    case op_gte_NCT: h_gte_NCT(I, r, o); break;
    case op_gte_SQR: h_gte_SQR(I, r, o); break;
    case op_gte_DCPL: h_gte_DCPL(I, r, o); break;
    case op_gte_DPCT: h_gte_DPCT(I, r, o); break;
    case op_gte_AVSZ3: h_gte_AVSZ3(I, r, o); break;
    case op_gte_AVSZ4: h_gte_AVSZ4(I, r, o); break;
    case op_gte_RTPT: h_gte_RTPT(I, r, o); break;
    case op_gte_GPF: h_gte_GPF(I, r, o); break;
    case op_gte_GPL: h_gte_GPL(I, r, o); break;
    case op_gte_NCCT: h_gte_NCCT(I, r, o); break;
    case op_gte_MVMVA: h_gte_MVMVA(I, r, o); break;
    case op_commit: h_commit(I, r, o); break;
    case op_lwl: h_lwl(I, r, o); break;
    case op_lwr: h_lwr(I, r, o); break;
    case op_sb: h_sb(I, r, o); break;
    case op_sh: h_sh(I, r, o); break;
    case op_sw: h_sw(I, r, o); break;
    case op_swl: h_swl(I, r, o); break;
    case op_swr: h_swr(I, r, o); break;
    case op_beq: h_beq(I, r, o); break;
    case op_bne: h_bne(I, r, o); break;
    case op_b: h_b(I, r, o); break;
    case op_blez: h_blez(I, r, o); break;
    case op_bgtz: h_bgtz(I, r, o); break;
    case op_bltz: h_bltz(I, r, o); break;
    case op_bgez: h_bgez(I, r, o); break;
    case op_bltzal: h_bltzal(I, r, o); break;
    case op_bgezal: h_bgezal(I, r, o); break;
    case op_jal: h_jal(I, r, o); break;
    case op_jr: h_jr(I, r, o); break;
    case op_jalr: h_jalr(I, r, o); break;
    case op_flagpatch: h_flagpatch(I, r, o); break;
    case op_load<kLB>: h_load<kLB>(I, r, o); break;
    case op_load_delayed<kLB>: h_load_delayed<kLB>(I, r, o); break;
    case op_load_discard<kLB>: h_load_discard<kLB>(I, r, o); break;
    case op_load<kLBU>: h_load<kLBU>(I, r, o); break;
    case op_load_delayed<kLBU>: h_load_delayed<kLBU>(I, r, o); break;
    case op_load_discard<kLBU>: h_load_discard<kLBU>(I, r, o); break;
    case op_load<kLH>: h_load<kLH>(I, r, o); break;
    case op_load_delayed<kLH>: h_load_delayed<kLH>(I, r, o); break;
    case op_load_discard<kLH>: h_load_discard<kLH>(I, r, o); break;
    case op_load<kLHU>: h_load<kLHU>(I, r, o); break;
    case op_load_delayed<kLHU>: h_load_delayed<kLHU>(I, r, o); break;
    case op_load_discard<kLHU>: h_load_discard<kLHU>(I, r, o); break;
    case op_load<kLW>: h_load<kLW>(I, r, o); break;
    case op_load_delayed<kLW>: h_load_delayed<kLW>(I, r, o); break;
    case op_load_discard<kLW>: h_load_discard<kLW>(I, r, o); break;
    default:
#if defined(__GNUC__)
      __builtin_unreachable(); // ops only ever hold the kinds above
#endif
      break;
    }
  }
}

void execOps(Impl &I, uint32_t *r, const Op *op, uint32_t n) { execBlock(I, r, op, n); }

// What an instruction does to the GPRs (for the load-delay check) and to
// control flow.
struct Info {
  uint32_t reads = 0; // GPR mask
  int writes = -1;    // GPR written, or -1
  int load = -1;      // LoadKind for a plain load (lb/lbu/lh/lhu/lw), else -1
  bool lwlr = false;
  bool branch = false; // conditional branch (has a delay slot)
  bool jump = false;   // j / jal / jr / jalr (has a delay slot)
  bool jumpReg = false;
  bool valid = true;
};

inline uint32_t bit(uint32_t reg) { return reg ? (1u << reg) : 0u; }

// Decodes one word. `op.fn` is op_none for an instruction that only shapes the
// block (j). Mirrors ps1Recomp's decoder: an encoding it calls invalid is a
// no-op here too.
void decode(uint32_t pc, uint32_t w, Op &op, Info &in) {
  const uint32_t opc = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31,
                 sa = (w >> 6) & 31, fn = w & 63;
  const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w)));
  const uint32_t zimm = w & 0xFFFFu;
  op = Op{op_nop, 0, pc, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt),
          static_cast<uint8_t>(rd), static_cast<uint8_t>(sa)};
  in = Info{};
  auto alu = [&](OpFn f, uint32_t reads, uint32_t dst) {
    in.reads = reads;
    if (dst == 0) {
      op.fn = op_nop; // writes to $zero do nothing
      return;
    }
    in.writes = static_cast<int>(dst);
    op.fn = f;
  };
  switch (opc) {
  case 0x00: // SPECIAL
    switch (fn) {
    case 0x00:
      if (w == 0)
        return; // nop
      return alu(op_sll, bit(rt), rd);
    case 0x02: return alu(op_srl, bit(rt), rd);
    case 0x03: return alu(op_sra, bit(rt), rd);
    case 0x04: return alu(op_sllv, bit(rs) | bit(rt), rd);
    case 0x06: return alu(op_srlv, bit(rs) | bit(rt), rd);
    case 0x07: return alu(op_srav, bit(rs) | bit(rt), rd);
    case 0x08:
      in.reads = bit(rs);
      in.jump = in.jumpReg = true;
      op.fn = op_jr;
      return;
    case 0x09:
      in.reads = bit(rs);
      in.jump = in.jumpReg = true;
      in.writes = rd ? static_cast<int>(rd) : -1;
      op.fn = op_jalr;
      return;
    case 0x0C: op.fn = op_syscall; in.reads = bit(4); return;
    case 0x0D: op.fn = op_break; return;
    case 0x10: return alu(op_mfhi, 0, rd);
    case 0x11: in.reads = bit(rs); op.fn = op_mthi; return;
    case 0x12: return alu(op_mflo, 0, rd);
    case 0x13: in.reads = bit(rs); op.fn = op_mtlo; return;
    case 0x18: in.reads = bit(rs) | bit(rt); op.fn = op_mult; return;
    case 0x19: in.reads = bit(rs) | bit(rt); op.fn = op_multu; return;
    case 0x1A: in.reads = bit(rs) | bit(rt); op.fn = op_div; return;
    case 0x1B: in.reads = bit(rs) | bit(rt); op.fn = op_divu; return;
    // ADD/SUB wrap like ADDU/SUBU: the archived recompiled path delivered no overflow trap.
    case 0x20:
    case 0x21:
      if (rt == 0)
        return alu(op_move, bit(rs), rd);
      return alu(op_addu, bit(rs) | bit(rt), rd);
    case 0x22:
    case 0x23: return alu(op_subu, bit(rs) | bit(rt), rd);
    case 0x24: return alu(op_and, bit(rs) | bit(rt), rd);
    case 0x25:
      if (rt == 0)
        return alu(op_move, bit(rs), rd);
      return alu(op_or, bit(rs) | bit(rt), rd);
    case 0x26: return alu(op_xor, bit(rs) | bit(rt), rd);
    case 0x27: return alu(op_nor, bit(rs) | bit(rt), rd);
    case 0x2A: return alu(op_slt, bit(rs) | bit(rt), rd);
    case 0x2B: return alu(op_sltu, bit(rs) | bit(rt), rd);
    default: in.valid = false; return;
    }
  case 0x01: // REGIMM
    in.reads = bit(rs);
    switch (rt) {
    case 0x00: op.fn = op_bltz; break;
    case 0x01: op.fn = op_bgez; break;
    case 0x10: op.fn = op_bltzal; in.writes = 31; break;
    case 0x11: op.fn = op_bgezal; in.writes = 31; break;
    default: in.valid = false; return;
    }
    in.branch = true;
    op.imm = pc + 4 + (simm << 2);
    return;
  case 0x02: // J
    in.jump = true;
    op.fn = op_none;
    op.imm = ((pc + 4) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
    return;
  case 0x03: // JAL
    in.jump = true;
    in.writes = 31;
    op.fn = op_jal;
    op.imm = ((pc + 4) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
    return;
  case 0x04:
    in.branch = true;
    in.reads = bit(rs) | bit(rt);
    op.fn = rs == rt ? op_b : op_beq;
    op.imm = pc + 4 + (simm << 2);
    return;
  case 0x05:
    in.branch = true;
    in.reads = bit(rs) | bit(rt);
    op.fn = op_bne;
    op.imm = pc + 4 + (simm << 2);
    return;
  case 0x06:
    in.branch = true;
    in.reads = bit(rs);
    op.fn = op_blez;
    op.imm = pc + 4 + (simm << 2);
    return;
  case 0x07:
    in.branch = true;
    in.reads = bit(rs);
    op.fn = op_bgtz;
    op.imm = pc + 4 + (simm << 2);
    return;
  case 0x08: // ADDI (no overflow trap, as recompiled)
  case 0x09:
    op.imm = simm;
    if (rs == 0)
      return alu(op_li, 0, rt);
    return alu(op_addiu, bit(rs), rt);
  case 0x0A: op.imm = simm; return alu(op_slti, bit(rs), rt);
  case 0x0B: op.imm = simm; return alu(op_sltiu, bit(rs), rt);
  case 0x0C: op.imm = zimm; return alu(op_andi, bit(rs), rt);
  case 0x0D:
    op.imm = zimm;
    if (rs == 0)
      return alu(op_li, 0, rt);
    return alu(op_ori, bit(rs), rt);
  case 0x0E: op.imm = zimm; return alu(op_xori, bit(rs), rt);
  case 0x0F: op.imm = zimm << 16; return alu(op_li, 0, rt);
  case 0x10: // COP0
    if (rs == 0x00)
      return alu(op_mfc0, 0, rt);
    if (rs == 0x04) {
      in.reads = bit(rt);
      op.fn = op_mtc0;
      return;
    }
    if (rs == 0x10 && fn == 0x10)
      return; // RFE: a no-op in the archived recompiled path too
    in.valid = false;
    return;
  case 0x12: // COP2 (GTE)
    if (!(w & (1u << 25))) {
      switch (rs) {
      case 0x00:
        if (rt == 0) {
          op.fn = op_mfc2_r0;
          return;
        }
        return alu(op_mfc2, 0, rt);
      case 0x02: return alu(op_cfc2, 0, rt);
      case 0x04: in.reads = bit(rt); op.fn = op_mtc2; return;
      case 0x06: in.reads = bit(rt); op.fn = op_ctc2; return;
      default: in.valid = false; return;
      }
    }
    op.sa = static_cast<uint8_t>(((w >> 19) & 1) | (((w >> 10) & 1) << 1));
    switch (fn) {
    case 0x01: op.fn = op_gte_RTPS; return;
    case 0x06: op.fn = op_gte_NCLIP; return;
    case 0x0C: op.fn = op_gte_OP; return;
    case 0x10: op.fn = op_gte_DPCS; return;
    case 0x11: op.fn = op_gte_INTPL; return;
    case 0x12:
      op.fn = op_gte_MVMVA;
      op.rs = static_cast<uint8_t>((w >> 17) & 3);
      op.rt = static_cast<uint8_t>((w >> 15) & 3);
      op.rd = static_cast<uint8_t>((w >> 13) & 3);
      return;
    case 0x13: op.fn = op_gte_NCDS; return;
    case 0x14: op.fn = op_gte_CDP; return;
    case 0x16: op.fn = op_gte_NCDT; return;
    case 0x1B: op.fn = op_gte_NCCS; return;
    case 0x1C: op.fn = op_gte_CC; return;
    case 0x1E: op.fn = op_gte_NCS; return;
    case 0x20: op.fn = op_gte_NCT; return;
    case 0x28: op.fn = op_gte_SQR; return;
    case 0x29: op.fn = op_gte_DCPL; return;
    case 0x2A: op.fn = op_gte_DPCT; return;
    case 0x2D: op.fn = op_gte_AVSZ3; return;
    case 0x2E: op.fn = op_gte_AVSZ4; return;
    case 0x30: op.fn = op_gte_RTPT; return;
    case 0x3D: op.fn = op_gte_GPF; return;
    case 0x3E: op.fn = op_gte_GPL; return;
    case 0x3F: op.fn = op_gte_NCCT; return;
    default: in.valid = false; return;
    }
  case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: { // LB LH LW LBU LHU
    op.imm = simm;
    in.reads = bit(rs);
    const int k = opc == 0x20 ? kLB : opc == 0x21 ? kLH : opc == 0x23 ? kLW : opc == 0x24 ? kLBU : kLHU;
    in.load = k;
    static constexpr OpFn plain[] = {op_load<kLB>, op_load<kLBU>, op_load<kLH>, op_load<kLHU>, op_load<kLW>};
    static constexpr OpFn discard[] = {op_load_discard<kLB>, op_load_discard<kLBU>,
                                       op_load_discard<kLH>, op_load_discard<kLHU>,
                                       op_load_discard<kLW>};
    if (rt == 0) {
      op.fn = discard[k];
      in.load = -1;
      return;
    }
    in.writes = static_cast<int>(rt);
    op.fn = plain[k];
    return;
  }
  case 0x22: case 0x26: // LWL LWR
    op.imm = simm;
    in.reads = bit(rs) | bit(rt);
    in.lwlr = true;
    if (rt == 0) {
      op.fn = op_load_discard<kLW>;
      return;
    }
    in.writes = static_cast<int>(rt);
    op.fn = opc == 0x22 ? op_lwl : op_lwr;
    return;
  case 0x28: op.imm = simm; in.reads = bit(rs) | bit(rt); op.fn = op_sb; return;
  case 0x29: op.imm = simm; in.reads = bit(rs) | bit(rt); op.fn = op_sh; return;
  case 0x2A: op.imm = simm; in.reads = bit(rs) | bit(rt); op.fn = op_swl; return;
  case 0x2B: op.imm = simm; in.reads = bit(rs) | bit(rt); op.fn = op_sw; return;
  case 0x2E: op.imm = simm; in.reads = bit(rs) | bit(rt); op.fn = op_swr; return;
  case 0x32: op.imm = simm; in.reads = bit(rs); op.fn = op_lwc2; return;
  case 0x3A: op.imm = simm; in.reads = bit(rs); op.fn = op_swc2; return;
  default: in.valid = false; return;
  }
}

OpFn delayedLoad(int k) {
  static constexpr OpFn f[] = {op_load_delayed<kLB>, op_load_delayed<kLBU>, op_load_delayed<kLH>,
                               op_load_delayed<kLHU>, op_load_delayed<kLW>};
  return f[k];
}
OpFn discardLoad(int k) {
  static constexpr OpFn f[] = {op_load_discard<kLB>, op_load_discard<kLBU>, op_load_discard<kLH>,
                               op_load_discard<kLHU>, op_load_discard<kLW>};
  return f[k];
}

void warnOnce(uint32_t pc, const char *what, uint32_t w) {
  static std::unordered_set<uint32_t> seen;
  if (seen.size() < 64 && seen.insert(pc).second)
    fmt::print(stderr, "[interp] {} 0x{:08X} at 0x{:08X} (run as a no-op)\n", what, w, pc);
}

} // namespace

// ---- block compiler ------------------------------------------------------------

Block *Interpreter::Impl::compile(uint32_t pc) {
  const uint32_t phys = Memory::toPhysical(pc);
  ++st.compiled;

  // BIOS vectors and their sentinels (recomp_dispatch steps 1, 4, 5).
  int biosKind = -1;
  if (pc == 0 || phys == 0)
    biosKind = kBiosNull;
  else if (phys == 0xA0)
    biosKind = kBiosA;
  else if (phys == 0xB0)
    biosKind = kBiosB;
  else if (phys == 0xC0)
    biosKind = kBiosC;
  else if (phys >= 0xA000 && phys < 0xA100)
    biosKind = kBiosAIdx;
  else if (phys >= 0xB000 && phys < 0xB100)
    biosKind = kBiosBIdx;
  else if (phys >= 0xC000 && phys < 0xC100)
    biosKind = kBiosCIdx;
  if (biosKind >= 0) {
    Block *b = newBlock(pc, 0);
    b->term = Term::Bios;
    b->special = true;
    b->biosKind = static_cast<uint8_t>(biosKind);
    table[phys >> 2] = b; // not on any page: RAM there isn't its code
    ++liveBlocks;
    return b;
  }

  const auto hk = hooks.find(normAddr(pc));
  const HookInfo *hook = hk != hooks.end() ? &hk->second : nullptr;
  if (hook && !hook->hle.empty()) {
    Block *b = newBlock(pc, 0);
    b->term = Term::Hle;
    b->special = true;
    b->hook = hook;
    table[phys >> 2] = b;
    ++liveBlocks;
    return b;
  }

  struct Dec {
    Op op;
    Info in;
    bool flagged = false;
  };
  std::vector<Dec> d;
  d.reserve(32);
  std::vector<uint32_t> words;
  Term term = Term::Fall;
  uint32_t a = pc, target = 0, branchPc = 0;
  bool delaySlotPending = false;
  for (;;) {
    const uint32_t p = Memory::toPhysical(a);
    if (p > kRamSize - 4)
      break; // runs off RAM: the next block reports it
    if (!delaySlotPending && a != pc && hooks.count(normAddr(a)))
      break; // a hooked address always starts its own block
    uint32_t w;
    std::memcpy(&w, ram + p, 4);
    words.push_back(w);
    Dec x;
    // [[patches]]: the word the archived recompiler translated instead. Flagged ones
    // are switched at run time (recomp_flag), as the generated code did.
    if (auto pi = patches.find(normAddr(a)); pi != patches.end()) {
      for (const PatchInfo &pt : pi->second) {
        if (w != pt.expected)
          continue;
        if (pt.flag.empty()) {
          w = pt.replacement;
        } else {
          FlagOps f;
          f.flag = pt.flag.c_str();
          Info ion, ioff;
          decode(a, pt.replacement, f.on, ion);
          decode(a, w, f.off, ioff);
          if (f.on.fn == op_none)
            f.on.fn = op_nop;
          if (f.off.fn == op_none)
            f.off.fn = op_nop;
          flagOps.push_back(f);
          x.op = Op{op_flagpatch, static_cast<uint32_t>(flagOps.size() - 1), a, 0, 0, 0, 0};
          x.in = Info{};
          x.in.reads = 0; // loads next to a switched word keep immediate semantics
          x.flagged = true;
        }
        break;
      }
    }
    if (!x.flagged) {
      decode(a, w, x.op, x.in);
      if (!x.in.valid) {
        warnOnce(a, "invalid instruction", w);
        x.op.fn = op_nop;
        x.in = Info{};
      }
    }
    if (delaySlotPending) {
      if (x.in.branch || x.in.jump) {
        warnOnce(a, "branch in a delay slot", w);
        x.op.fn = op_nop;
        x.in = Info{};
      }
      d.push_back(x);
      a += 4;
      break;
    }
    if (x.in.branch) {
      term = Term::Branch;
      target = x.op.imm;
      branchPc = a;
      delaySlotPending = true;
    } else if (x.in.jump) {
      term = x.in.jumpReg ? Term::JumpReg : Term::Jump;
      target = x.op.imm;
      branchPc = a;
      delaySlotPending = true;
    }
    d.push_back(x);
    a += 4;
    if (!delaySlotPending && d.size() >= kMaxBlockInstrs)
      break;
  }

  // Load delay: a load whose very next instruction reads the loaded
  // register gives that instruction the old value (lwl/lwr merge instead).
  // Only inside the block, which is where compiled code would ever do it.
  std::vector<Op> ops;
  ops.reserve(d.size() + 2);
  for (size_t i = 0; i < d.size(); ++i) {
    Dec &x = d[i];
    int commitReg = -1;
    if (x.in.load >= 0 && i + 1 < d.size()) {
      const Info &nx = d[i + 1].in;
      const uint32_t rt = x.op.rt;
      // LWL/LWR merging into the loaded register see the new value (the
      // hardware forwards it); as a base register it is still the old one.
      const bool merge = nx.lwlr && d[i + 1].op.rt == rt && d[i + 1].op.rs != rt;
      if ((nx.reads & (1u << rt)) && !merge) {
        if (nx.writes == static_cast<int>(rt)) {
          x.op.fn = discardLoad(x.in.load); // the next write wins
        } else {
          x.op.fn = delayedLoad(x.in.load);
          commitReg = static_cast<int>(rt);
        }
      }
    }
    if (x.op.fn != op_none)
      ops.push_back(x.op);
    if (commitReg >= 0) {
      ++i;
      if (d[i].op.fn != op_none)
        ops.push_back(d[i].op);
      ops.push_back(Op{op_commit, 0, d[i].op.pc, 0, static_cast<uint8_t>(commitReg), 0, 0});
    }
  }

  const size_t wordsBytes = verify ? words.size() * 4 : 0;
  Block *b = newBlock(pc, static_cast<uint32_t>(ops.size()));
  std::copy(ops.begin(), ops.end(), b->ops);
  if (wordsBytes) {
    auto *wcopy = static_cast<uint32_t *>(alloc(wordsBytes));
    std::memcpy(wcopy, words.data(), wordsBytes);
    b->words = wcopy;
  }
  b->nInstr = static_cast<uint32_t>(d.size());
  b->physEnd = b->phys + static_cast<uint32_t>(d.size()) * 4;
  b->next = a;
  b->term = term;
  b->target = target;
  b->branchPc = branchPc;
  b->hook = hook;
  b->special = hook != nullptr || b->words != nullptr;
  if (term == Term::Branch) {
    b->backward = target <= branchPc;
    const uint32_t key = normAddr(branchPc);
    if (b->backward && idle.count(key))
      b->yield = kYieldIdle;
    else if (b->backward && pump.count(key))
      b->yield = kYieldPump;
    else if (b->backward)
      b->yield = kYieldDrain;
  }
  if (d.empty()) {
    // Nothing decodable (runs off RAM): report it when run.
    b->term = Term::Bios;
    b->special = true;
    b->biosKind = 0xFF;
    b->physEnd = b->phys;
  }

  table[b->phys >> 2] = b;
  ++liveBlocks;
  if (b->physEnd > b->phys) {
    for (uint32_t pg = b->phys >> kPageShift; pg <= (b->physEnd - 1) >> kPageShift; ++pg) {
      pageBlocks[pg].push_back(b);
      pageHasCode[pg] = 1;
    }
  }
  return b;
}

void Interpreter::Impl::fatalTarget(uint32_t pc) {
  fmt::print(stderr,
             "[interp] FATAL: execution reached 0x{:08X}, outside RAM; RA=0x{:08X}\n"
             "         Set PS1_DISPATCH_PERMISSIVE=1 to return to $ra instead.\n",
             pc, r[31]);
  std::fflush(stderr);
  std::abort();
}

void Interpreter::Impl::runHooks(const Block *b) {
  for (const EntryHook &h : b->hook->entries) {
    if (!h.fingerprint.empty()) {
      bool resident = true;
      for (size_t i = 0; i < h.fingerprint.size() && resident; ++i)
        resident = rd32(b->pc + static_cast<uint32_t>(i) * 4) == h.fingerprint[i];
      if (!resident)
        continue;
    }
    psyq_entry_hook(h.name.c_str(), ctx);
  }
}

void Interpreter::Impl::report() {
  const auto now = std::chrono::steady_clock::now();
  const double secs = std::chrono::duration<double>(now - lastReport).count();
  if (secs < 5.0)
    return;
  const double mips = static_cast<double>(st.instructions - lastReportInstr) / secs / 1e6;
  fmt::print("[interp] {:.1f} MIPS ({:.2f}x a 33.87 MHz R3000A at 1 IPC); {} blocks cached, "
             "{} compiled, {} invalidated, {} flushes\n",
             mips, mips / 33.8688, liveBlocks, st.compiled, st.invalidated, st.flushes);
  lastReport = now;
  lastReportInstr = st.instructions;
}

void Interpreter::Impl::run(uint32_t pc, Via via) {
  Block *prev = nullptr;
  int slot = 0;
  for (;;) {
    if (pc == retPc && (!retInPlace || r[29] == retSp))
      return;
    // Writes reported from outside (DMA...) and a pending flush: one check.
    if (attention.load(std::memory_order_acquire)) [[unlikely]] {
      // seq_cst exchange orders the clear before the drain's lock, so a
      // range reported concurrently is either drained now or re-flags us.
      attention.exchange(false, std::memory_order_seq_cst);
      if (sandbox) {
        // Looked at every block while a differential test runs.
        attention.store(true, std::memory_order_relaxed);
        if (st.instructions - sandboxStart > 4'000'000)
          throw SandboxAbort{kAbLimit};
      }
      drainExternal();
      if (flushPending) {
        if (depth == 1) {
          flushNow();
          prev = nullptr;
        } else {
          attention.store(true, std::memory_order_relaxed); // again at the next block
        }
      }
    }

    Block *b = prev ? prev->link[slot] : nullptr;
    if (!b || !b->valid || b->pc != pc) {
      const uint32_t phys = Memory::toPhysical(pc);
      if (phys >= kRamSize) [[unlikely]] {
        if (!permissive)
          fatalTarget(pc);
        static int warned = 0;
        if (warned++ < 5)
          fmt::print(stderr, "[interp] unknown target 0x{:08X} (RA=0x{:08X}): returning\n", pc,
                     r[31]);
        pc = r[31];
        via = Via::Jump;
        prev = nullptr;
        continue;
      }
      b = table[phys >> 2];
      if (!b || b->pc != pc) {
        ZoneGuard z(kZCompile);
        b = compile(pc);
      }
      if (prev && prev->valid)
        prev->link[slot] = b;
    }

    ++st.blocks;
    st.instructions += b->nInstr;
    if (statsOn && (st.blocks & 0xFFFFF) == 0) [[unlikely]]
      report();

    if (b->special) [[unlikely]] {
    if (sandbox) {
      if (b->term == Term::Hle)
        throw SandboxAbort{kAbHle};
      if (b->term == Term::Bios)
        throw SandboxAbort{kAbBios};
      if (b->hook)
        throw SandboxAbort{kAbHook};
    }
    if (b->term == Term::Hle) {
      ++st.hleCalls;
      ZoneGuard z(kZHle);
      g_hleName.store(b->hook->hle.c_str(), std::memory_order_relaxed);
      psyq_dispatch(b->hook->hle.c_str(), ctx);
      pc = r[31];
      via = Via::Jump;
      prev = nullptr;
      continue;
    }
    if (b->term == Term::Bios) {
      bios::Bios *bi = ctx->bios;
      ZoneGuard z(kZBios);
      switch (b->biosKind) {
      case kBiosNull: {
        static bool warned = false;
        if (!warned) {
          warned = true;
          fmt::print("[interp] null target suppressed (RA=0x{:08X})\n", r[31]);
        }
        break;
      }
      case kBiosA: if (bi) bi->executeA0(); break;
      case kBiosB: if (bi) bi->executeB0(); break;
      case kBiosC: if (bi) bi->executeC0(); break;
      case kBiosAIdx: r[9] = b->phys & 0xFF; if (bi) bi->executeA0(); break;
      case kBiosBIdx: r[9] = b->phys & 0xFF; if (bi) bi->executeB0(); break;
      case kBiosCIdx: r[9] = b->phys & 0xFF; if (bi) bi->executeC0(); break;
      default:
        if (!permissive)
          fatalTarget(pc);
        break;
      }
      pc = r[31];
      via = Via::Jump;
      prev = nullptr;
      continue;
    }

    if (b->hook && via != Via::BranchBack) [[unlikely]] {
      ZoneGuard z(kZHook);
      runHooks(b);
    }
    if (b->words) [[unlikely]] {
      for (uint32_t i = 0; i < b->nInstr; ++i) {
        if (rd32(b->pc + i * 4) != b->words[i]) {
          fmt::print(stderr,
                     "[interp] VERIFY: block 0x{:08X} is stale at 0x{:08X} (cached 0x{:08X}, "
                     "RAM 0x{:08X}): a write that bypassed invalidation\n",
                     b->pc, b->pc + i * 4, b->words[i], rd32(b->pc + i * 4));
          kill(b);
          b = nullptr;
          break;
        }
      }
      if (!b) {
        prev = nullptr;
        continue;
      }
    }
    }

    execBlock(*this, r, b->ops, b->nops);

    switch (b->term) {
    case Term::Fall:
      pc = b->next;
      via = Via::Fall;
      prev = b;
      slot = 0;
      break;
    case Term::Branch: {
      const bool t = taken; // a yield below may run nested guest code
      if (b->yield && ctx->bios) {
        if (sandbox) [[unlikely]] {
          // No clock, no interrupts inside a test (the recompiled run has its
          // yields suspended too); an idle wait would never end.
          if (b->yield == kYieldIdle && t)
            throw SandboxAbort{kAbIdle};
        } else {
        ZoneGuard z(kZYield);
        // Where this yield returns to, for a save state taken inside it.
        struct YieldMark {
          Impl &I;
          int prevDepth;
          uint32_t prevPc;
          uint8_t prevVia;
          ~YieldMark() {
            I.yieldDepth = prevDepth;
            I.yieldPc = prevPc;
            I.yieldVia = prevVia;
          }
        } mark{*this, yieldDepth, yieldPc, yieldVia};
        yieldDepth = depth;
        yieldPc = t ? b->target : b->next;
        yieldVia = static_cast<uint8_t>(t ? (b->backward ? Via::BranchBack : Via::BranchFwd)
                                          : Via::Fall);
        switch (b->yield) {
        case kYieldDrain: ctx->bios->drainPendingCallbacks(); break;
        case kYieldIdle:
          if (t)
            ctx->bios->idleWait();
          break;
        case kYieldPump: ctx->bios->pumpOnly(); break;
        default: break;
        }
        }
      }
      if (t) {
        pc = b->target;
        via = b->backward ? Via::BranchBack : Via::BranchFwd;
        slot = 1;
      } else {
        pc = b->next;
        via = Via::Fall;
        slot = 0;
      }
      prev = b;
      break;
    }
    case Term::Jump:
      pc = b->target;
      via = Via::Jump;
      prev = b;
      slot = 0;
      // A call (jal: $ra is its return address): the differential test.
      if (diff.on && r[31] == b->branchPc + 8) [[unlikely]]
        diffTest(pc);
      break;
    case Term::JumpReg:
      pc = jtarget;
      via = Via::Jump;
      prev = b; // the last target, checked like the others
      slot = 2;
      if (diff.on && r[31] == b->branchPc + 8) [[unlikely]]
        diffTest(pc);
      break;
    default:
      prev = nullptr;
      break;
    }
  }
}

// ---- differential test (PS1_DIFF) -----------------------------------------------
//
// At a guest call (jal/jalr) the interpreter runs the callee in a sandbox
// (RAM and scratchpad only: I/O, HLE/BIOS calls, entry hooks and idle waits
// abort the test), then rolls RAM, the scratchpad and the registers back and
// runs the same function as recompiled code with the yield points suspended,
// compares the two results (GPRs, hi/lo, COP0, GTE, RAM, scratchpad), rolls
// back again and carries on as if nothing happened. The first divergence per
// function is printed. See docs/notes/interpreter.md.

void Interpreter::Impl::diffSnapshot(recomp_context &c, std::vector<uint8_t> &ramOut,
                                     uint8_t *scratchOut) {
  c = *ctx;
  ramOut.assign(ram, ram + kRamSize);
  std::memcpy(scratchOut, mem->scratchpadPtr(), Memory::SCRATCHPAD_SIZE);
}

void Interpreter::Impl::diffRestore() {
  // Code pages the test changed: their cached blocks (decoded from the test's
  // RAM, or still holding what the test overwrote) go.
  for (uint32_t pg = 0; pg < kPages; ++pg) {
    if (!pageHasCode[pg])
      continue;
    const uint32_t off = pg << kPageShift;
    if (std::memcmp(ram + off, diff.preRam.data() + off, 1u << kPageShift) != 0)
      invalidateRange(off, 1u << kPageShift);
  }
  std::memcpy(ram, diff.preRam.data(), kRamSize);
  std::memcpy(mem->scratchpadPtr(), diff.preScratch, Memory::SCRATCHPAD_SIZE);
  *ctx = diff.preCtx;
}

void Interpreter::Impl::diffReport(bool final) {
  const auto now = std::chrono::steady_clock::now();
  if (!final && now - diff.lastReport < std::chrono::seconds(5))
    return;
  diff.lastReport = now;
  std::string ab;
  for (int i = 0; i < kAbCount; ++i)
    if (diff.aborted[i])
      ab += fmt::format(" {}={}", kAbortNames[i], diff.aborted[i]);
  fmt::print("[diff] calls={} tests={} compared={} diverged={} functions={} no-recomp={} "
             "recomp-threw={} skipped:{}\n",
             diff.calls, diff.tests, diff.pure, diff.diverged, diff.tested.size(), diff.noRecomp,
             diff.recompThrew, ab.empty() ? " none" : ab);
}

void Interpreter::Impl::diffTest(uint32_t target) {
  if (sandbox || diff.busy)
    return;
  ++diff.calls;
  const uint32_t key = normAddr(target);
  const uint32_t phys = Memory::toPhysical(target);
  if (phys >= kRamSize)
    return;
  uint32_t &n = diff.tested[key];
  if ((n >= diff.perTarget && !(diff.every && diff.calls % diff.every == 0)) ||
      diff.stubs.count(key)) {
    diffReport(false);
    return;
  }
  ++n;
  if (Block *b = table[phys >> 2]; b && b->pc == target && b->special && !b->words) {
    ++diff.aborted[b->term == Term::Hle ? kAbHle : b->term == Term::Bios ? kAbBios : kAbHook];
    return;
  }
  if (mem->writeObserversArmed()) { // the recompiled run would fire them
    ++diff.aborted[kAbIo];
    return;
  }
  recomp_fn_ptr fn = recomp_lookup(key);
  if (!fn)
    fn = recomp_overlay_lookup(ram, key);
  if (!fn) {
    ++diff.noRecomp;
    return;
  }
  ++diff.tests;
  diff.busy = true;
  struct Busy {
    bool &b;
    ~Busy() { b = false; }
  } busyGuard{diff.busy};

  diffSnapshot(diff.preCtx, diff.preRam, diff.preScratch);

  // 1. The interpreter, sandboxed.
  int why = -1;
  sandbox = true;
  sandboxStart = st.instructions;
  attention.store(true, std::memory_order_relaxed);
  try {
    callGuest(target, /*inPlace=*/true);
  } catch (const SandboxAbort &a) {
    why = a.why;
  } catch (...) {
    why = kAbException;
  }
  sandbox = false;
  if (why >= 0) {
    ++diff.aborted[why];
    diffRestore();
    diffReport(false);
    return;
  }
  diffSnapshot(diff.postCtx, diff.postRam, diff.postScratch);
  diffRestore();

  // 2. The recompiled function, with nothing delivered meanwhile.
  bool threw = false;
  if (ctx->bios)
    ctx->bios->setYieldsSuspended(true);
  try {
    fn(ram, ctx);
  } catch (...) {
    threw = true;
  }
  if (ctx->bios)
    ctx->bios->setYieldsSuspended(false);
  ++diff.pure;

  // 3. Compare.
  std::string what;
  int shown = 0;
  auto reg = [&](const char *name, int i, uint32_t a, uint32_t b) {
    if (a != b && shown++ < 8)
      what += fmt::format(" {}{}: interp=0x{:08X} recomp=0x{:08X};", name, i, a, b);
    return a != b;
  };
  bool bad = threw;
  if (threw)
    what += " recompiled code threw;";
  for (int i = 1; i < 32; ++i)
    bad |= reg("r", i, diff.postCtx.r[i], ctx->r[i]);
  bad |= reg("hi", 0, diff.postCtx.hi, ctx->hi);
  bad |= reg("lo", 0, diff.postCtx.lo, ctx->lo);
  for (int i = 0; i < 16; ++i)
    bad |= reg("cop0_", i, diff.postCtx.cop0[i], ctx->cop0[i]);
  for (int i = 0; i < 32; ++i)
    bad |= reg("gte_d", i, diff.postCtx.cop2d[i], ctx->cop2d[i]);
  for (int i = 0; i < 32; ++i)
    bad |= reg("gte_c", i, diff.postCtx.cop2c[i], ctx->cop2c[i]);
  if (std::memcmp(ram, diff.postRam.data(), kRamSize) != 0) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < kRamSize; i += 4) {
      uint32_t a, b, was;
      std::memcpy(&a, diff.postRam.data() + i, 4);
      std::memcpy(&b, ram + i, 4);
      if (a != b && count++ < 3) {
        std::memcpy(&was, diff.preRam.data() + i, 4);
        what += fmt::format(" RAM 0x{:08X}: interp=0x{:08X} recomp=0x{:08X} (was 0x{:08X});",
                            0x80000000u | i, a, b, was);
      }
    }
    what += fmt::format(" {} RAM words differ;", count);
    bad = true;
  }
  if (std::memcmp(mem->scratchpadPtr(), diff.postScratch, Memory::SCRATCHPAD_SIZE) != 0) {
    what += " scratchpad differs;";
    bad = true;
  }
  if (threw)
    ++diff.recompThrew;
  if (bad) {
    ++diff.diverged;
    if (diff.divergedAt.insert(key).second && diff.divergedAt.size() <= 64)
      fmt::print("[diff] DIVERGED at call #{} of 0x{:08X} (RA=0x{:08X}, a0..a3 0x{:08X} 0x{:08X} "
                 "0x{:08X} 0x{:08X}):{}\n",
                 n, key, diff.preCtx.r[31], diff.preCtx.r[4], diff.preCtx.r[5], diff.preCtx.r[6],
                 diff.preCtx.r[7], what);
  }
  // 4. Back to the state before the call; the interpreter now runs it for real.
  diffRestore();
  diffReport(false);
}

// ---- public -----------------------------------------------------------------

Interpreter::Interpreter() : p_(std::make_unique<Impl>()) {}
Interpreter::~Interpreter() = default;

Interpreter &Interpreter::instance() {
  static Interpreter s;
  return s;
}

void Interpreter::call(recomp_context *ctx, uint32_t addr) {
  Impl &I = *p_;
  if (I.ctx != ctx || I.mem != ctx->mem)
    I.attach(ctx);
  I.callGuest(addr);
}

bool Interpreter::atSafePoint() const {
  const Impl &I = *p_;
  return I.depth == 1 && I.yieldDepth == 1 && !I.sandbox && !I.diff.busy;
}
uint32_t Interpreter::resumePc() const { return p_->yieldPc; }
uint8_t Interpreter::resumeVia() const { return p_->yieldVia; }
int Interpreter::depth() const { return p_->depth; }

void Interpreter::resume(recomp_context *ctx, uint32_t pc, uint8_t via) {
  Impl &I = *p_;
  if (I.ctx != ctx || I.mem != ctx->mem)
    I.attach(ctx);
  // Whatever was cached came from the RAM before the load.
  if (I.depth == 0)
    I.flushNow();
  else
    I.requestFlush();
  // The outermost call's frame as callGuest sets it up, except $ra: the
  // loaded one is the game's own (its stack frames hold the sentinel).
  struct Frame {
    Impl &I;
    ~Frame() { --I.depth; }
  } frame{I};
  ZoneGuard zone(kZGuest);
  ++I.depth;
  I.taken = false;
  I.jtarget = 0;
  I.ldVal = 0;
  I.retPc = kReturnSentinel;
  I.retSp = 0;
  I.retInPlace = false;
  I.yieldDepth = 0;
  I.run(pc, via <= static_cast<uint8_t>(Via::BranchBack) ? static_cast<Via>(via) : Via::Jump);
}

void Interpreter::noteExternalWrite(uint32_t phys, uint32_t len) {
  Impl &I = *p_;
  std::lock_guard<std::mutex> lk(I.extMu);
  I.extRanges.emplace_back(phys, len);
  I.attention.store(true, std::memory_order_seq_cst);
}

void Interpreter::flushAll() {
  Impl &I = *p_;
  if (I.depth > 0)
    I.requestFlush();
  else
    I.flushNow();
}

Interpreter::Stats Interpreter::stats() const { return p_->st; }

void Interpreter::setDifferential(uint32_t perTarget, uint32_t every) {
  p_->diff.on = perTarget > 0;
  p_->diff.perTarget = perTarget;
  p_->diff.every = every;
}

Interpreter::DiffStats Interpreter::diffStats() const {
  const auto &d = p_->diff;
  DiffStats s;
  s.calls = d.calls;
  s.tests = d.tests;
  s.compared = d.pure;
  s.diverged = d.diverged;
  for (uint64_t n : d.aborted)
    s.skipped += n;
  s.noRecomp = d.noRecomp;
  return s;
}
size_t Interpreter::cachedBlocks() const { return p_->liveBlocks; }

void Interpreter::addHle(uint32_t addr, const std::string &name) {
  p_->hooks[normAddr(addr)].hle = name;
  flushAll();
}
void Interpreter::addEntryHook(uint32_t addr, const std::string &name) {
  p_->hooks[normAddr(addr)].entries.push_back(EntryHook{name, "", {}});
  flushAll();
}
void Interpreter::addIdleLoop(uint32_t a) {
  p_->idle.insert(normAddr(a));
  flushAll();
}
void Interpreter::addPumpOnly(uint32_t a) {
  p_->pump.insert(normAddr(a));
  flushAll();
}
void Interpreter::addPatch(uint32_t addr, uint32_t expected, uint32_t replacement,
                           const std::string &flag) {
  p_->patches[normAddr(addr)].push_back(PatchInfo{expected, replacement, flag});
  flushAll();
}
void Interpreter::clearMetadata() {
  p_->hooks.clear();
  p_->idle.clear();
  p_->pump.clear();
  p_->patches.clear();
  flushAll();
}

bool Interpreter::loadMetadata(const std::string &path, std::string &err) {
  Impl &I = *p_;
  toml::value cfg;
  try {
    cfg = toml::parse(path);
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
  auto addrOf = [](const toml::value &v) -> uint32_t {
    if (v.is_string())
      return static_cast<uint32_t>(std::stoul(v.as_string(), nullptr, 16));
    return static_cast<uint32_t>(v.as_integer());
  };
  auto arr = [&](const char *key) -> std::vector<toml::value> {
    if (!cfg.contains(key))
      return {};
    return toml::find<std::vector<toml::value>>(cfg, key);
  };
  size_t nHle = 0, nHooks = 0, nPatches = 0, nFp = 0;
  try {
    // Overlays: name -> (ram base, binary) for module-scoped hooks.
    struct Ovl {
      uint32_t base;
      std::string binary;
    };
    std::unordered_map<std::string, Ovl> ovl;
    const std::filesystem::path dir = std::filesystem::path(path).parent_path();
    for (const auto &o : arr("overlays")) {
      if (!o.contains("name") || !o.contains("ram_base"))
        continue;
      Ovl x{addrOf(o.at("ram_base")), ""};
      if (o.contains("binary_path"))
        x.binary = (dir / toml::find<std::string>(o, "binary_path")).string();
      ovl[toml::find<std::string>(o, "name")] = x;
    }
    for (const auto &h : arr("hle_functions")) {
      if (!h.contains("hle") || !toml::find<bool>(h, "hle"))
        continue;
      I.hooks[normAddr(addrOf(h.at("address")))].hle = toml::find<std::string>(h, "name");
      ++nHle;
    }
    for (const auto &h : arr("entry_hooks")) {
      EntryHook e;
      e.name = toml::find<std::string>(h, "name");
      const uint32_t a = addrOf(h.at("address"));
      if (h.contains("module")) {
        e.module = toml::find<std::string>(h, "module");
        // Residency: the hook fires only while this overlay's code is at the
        // address, as the archived recompiled path ran it only in that overlay's copy.
        auto it = ovl.find(e.module);
        bool ok = false;
        if (it != ovl.end() && !it->second.binary.empty() && a >= it->second.base) {
          std::ifstream f(it->second.binary, std::ios::binary);
          f.seekg(a - it->second.base);
          uint32_t w[4];
          if (f.read(reinterpret_cast<char *>(w), sizeof(w))) {
            e.fingerprint.assign(w, w + 4);
            ok = true;
            ++nFp;
          }
        }
        if (!ok)
          fmt::print(stderr,
                     "[interp] entry hook {} ({} 0x{:08X}): no overlay binary to tell it is "
                     "resident; it fires for any code there\n",
                     e.name, e.module, a);
      }
      I.hooks[normAddr(a)].entries.push_back(std::move(e));
      ++nHooks;
    }
    for (const auto &x : arr("idle_loops"))
      I.idle.insert(normAddr(addrOf(x.at("address"))));
    for (const auto &x : arr("pump_only"))
      I.pump.insert(normAddr(addrOf(x.at("address"))));
    // Dispatch-table stubs: the recompiled function looked up by address
    // there isn't the game's code, so the differential test skips them.
    for (const auto &x : arr("stubs"))
      I.diff.stubs.insert(normAddr(addrOf(x.at("address"))));
    for (const auto &x : arr("patches")) {
      PatchInfo pt{addrOf(x.at("expected")), addrOf(x.at("replacement")),
                   x.contains("flag") ? toml::find<std::string>(x, "flag") : ""};
      I.patches[normAddr(addrOf(x.at("address")))].push_back(pt);
      ++nPatches;
    }
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
  flushAll();
  fmt::print("[interp] metadata {}: {} HLE functions, {} entry hooks ({} with a residency "
             "fingerprint), {} idle loops, {} pump-only, {} patches\n",
             path, nHle, nHooks, nFp, I.idle.size(), I.pump.size(), nPatches);
  return true;
}

} // namespace ps1::interp
