// ps1Runtime -- PS1 Hardware Simulation Runtime
// Full system integration: CPU, GPU, SPU, CD-ROM, DMA, Input, MDEC, Timers
// Game code runs in separate thread; main thread handles SDL events + rendering

#include "runtime/cpu_exec.h"
#include "runtime/interp/interpreter.h"
#include "runtime/profile.h"
#include "runtime/ps1_runtime_macros.h"
#define SDL_MAIN_HANDLED // we own main(); no SDL2main shim needed
#include <SDL2/SDL.h>
#if defined(_WIN32)
// Only Windows reads the native window handle. On Linux this header pulls in
// Xlib, whose macros (None, Bool, Status, ...) break the port's enums.
#include <SDL2/SDL_syswm.h>
#endif
#include "ui/app_icon_64.h"
#include "second_screen_host.h"
#include "bestiary_host.h"
#include <array>
#include <atomic>
#include <chrono>
#include <optional>
#include <climits>
#include <csignal>
#include <runtime/platform_compat.h>
#if PS1_HAVE_POSIX_SIGNALS
#include <pthread.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <variant>
#include <iterator>
#include <memory>
#include <fmt/format.h>
#include <iostream>
#include <ps1recomp/elf_parser.h>
#include <runtime/bios/bios.h>
#include <runtime/psyq/psyq_hle.h>
#include <runtime/psyq/psyq_registry.h>
#include <runtime/psyq/psyq_state.h>
#include <runtime/cdrom/cdrom_controller.h>
#include <runtime/cdrom/disc_verify.h>
#include <runtime/cdrom/virtual_fs.h>
#include <runtime/cdrom/libcrypt.h>
#include <runtime/cpu_context.h>
#include <runtime/dma/dma.h>
#include <runtime/emuptr.h>
#include <runtime/gpu/gpu.h>
#include <runtime/gpu/presenter.h>
#include <algorithm>
#include <runtime/input/input.h>
#include <runtime/input/active_device.h>
#include <runtime/input/bindings.h>
#include <runtime/input/confirm_swap.h>
#include <runtime/input/ff_gate.h>
#include <runtime/input/host_bindings.h>
#include <runtime/gpu/icon_swap.h>
#include <runtime/gpu/vram_dump.h>
#include <runtime/input/input_script.h>
#include <runtime/debug/bug_report.h>
#include <runtime/input/menu_hold.h>
#include <runtime/input/late_poll.h>
#include <runtime/input/load_confirm.h>
#include <runtime/input/state_chord.h>
#include <runtime/debug/log_level.h>
#include <runtime/debug/crash_prompt.h>
#include <runtime/debug/log_ring.h>
#include <runtime/debug/cheats.h>
#include <runtime/gpu/osd.h>
#include <runtime/save_state.h>
#include <runtime/gpu/host_screen.h>
#include <runtime/cdrom/game_files.h>
#include <runtime/ui/first_boot.h>
#include <runtime/release.h>
#include <runtime/ui/strings.h>
#include <runtime/ui/jp_disc_font.h>
#include <runtime/ui/game_files_page.h>
#include <runtime/ui/native_file_dialog.h>
#if defined(__ANDROID__)
#include <runtime/platform/android.h>
#endif
#include <runtime/ui/debug_menu.h>
#include <runtime/ui/controls_menu.h>
#include <runtime/ui/texture_packs_menu.h>
#include <runtime/ui/settings_menu.h>
#include <runtime/ui/filter_preview.h>
#include <runtime/gpu/screen_filter.h>
#include <runtime/gpu/widescreen.h>
#include <runtime/mdec/mdec.h>
#include <runtime/memory.h>
#include <runtime/config.h>
#include <runtime/input/rumble.h>
#include <runtime/settings.h>
#include <runtime/metrics.h>
#include <runtime/spu/spu.h>
#include <runtime/step_control.h>
#include <runtime/timers/timers.h>
#include <string>
#include <thread>
#include <stdexcept>
#include <sstream>
#include <toml.hpp>
#include <vector>

// SDL2 Audio Callback
static ps1::spu::SPU *g_spu = nullptr;

// ---------------------------------------------------------------------------
// Write guard (`PS1_WRITE_GUARD=<guest addr>[,<pages>]`)
//
// Makes a span of guest RAM read-only and reports the *host* stack of whoever
// writes it.  Unlike a polled canary or a printf probe, this costs nothing
// until a write to the span happens, so it does not perturb the timing of the
// bug it is hunting -- which matters here, because every active probe tried so
// far suppressed the corruption instead of catching it.
//
// N-shot.  The span is re-protected after each offending store, so legitimate
// writers no longer consume the whole instrument before the interesting one
// runs.  Re-arming works by letting the store retry with the x86 trap flag
// set: the store completes, the resulting SIGTRAP re-protects the span.
//
// Reports are deduplicated by faulting host PC, so a writer in a loop is
// reported once and counted thereafter.  Two budgets bound the cost:
//   PS1_WRITE_GUARD_SHOTS=<n>   distinct PCs to report with a stack (def. 8)
//   PS1_WRITE_GUARD_FAULTS=<n>  total faults before the guard gives up and
//                               unprotects for good (def. 20000)
//   PS1_WRITE_GUARD_BYTES=<n>   report only writes landing in the first <n>
//                               bytes from the requested address.  mprotect
//                               works a page at a time, so watching one word
//                               inside a busy page otherwise drowns in its
//                               neighbours' traffic (def. the whole span).
// ---------------------------------------------------------------------------
#if PS1_HAVE_POSIX_SIGNALS && defined(__x86_64__) // the write guard single-steps with EFLAGS.TF
namespace {
uint8_t *g_guardBase = nullptr;
std::size_t g_guardLen = 0;
uint8_t *g_guardRamBase = nullptr;

constexpr int kGuardMaxPcs = 64;
struct GuardWriter {
  uintptr_t pc;
  uint32_t firstOffset;
  unsigned long count;
  uint32_t lastValue; // word left behind by this writer's most recent store
};
GuardWriter g_guardWriters[kGuardMaxPcs];
volatile sig_atomic_t g_guardWriterCount = 0;
volatile sig_atomic_t g_guardStepping = 0;
// Set by the SIGSEGV handler so the SIGTRAP handler, which runs once the
// store has actually completed, can read back what was written.
volatile sig_atomic_t g_guardPendingSlot = -1;
uint8_t *g_guardPendingAddr = nullptr;
unsigned long g_guardFaults = 0;
unsigned g_guardShotLimit = 8;
unsigned long g_guardFaultBudget = 20000;
unsigned g_guardShots = 0;
uint8_t *g_guardWatchLo = nullptr; // reported window inside the guarded span
uint8_t *g_guardWatchHi = nullptr;
unsigned long g_guardIgnored = 0;

// Re-protect the span once the offending store has completed.  The SIGSEGV
// handler sets the trap flag before returning, so exactly one guest
// instruction runs before this fires.
void guardSigtrap(int sig, siginfo_t * /*info*/, void *ctx) {
  if (!g_guardStepping) {
    signal(sig, SIG_DFL);
    return;
  }
  g_guardStepping = 0;
  auto *uc = static_cast<ucontext_t *>(ctx);
  uc->uc_mcontext.gregs[REG_EFL] &= ~static_cast<greg_t>(0x100);

  const int slot = g_guardPendingSlot;
  g_guardPendingSlot = -1;
  if (slot >= 0 && g_guardPendingAddr != nullptr) {
    uint32_t v;
    memcpy(&v, g_guardPendingAddr, sizeof v);
    g_guardWriters[slot].lastValue = v;
    // A guest pointer outside the 2 MB of main RAM cannot be a valid target,
    // so shout about it even when this writer's stack was already reported.
    const uint32_t phys = v & 0x1FFFFFFFu;
    if (v >= 0x80000000u && phys >= 0x200000u) {
      char buf[128];
      int n = snprintf(buf, sizeof buf,
                       "[WGUARD] !! valor fora da RAM: 0x%08X escrito em "
                       "0x8%07X por pc=%p\n",
                       v, static_cast<uint32_t>(g_guardPendingAddr - g_guardRamBase),
                       reinterpret_cast<void *>(g_guardWriters[slot].pc));
      ssize_t ignored = write(2, buf, n);
      (void)ignored;
    }
  }
  mprotect(g_guardBase, g_guardLen, PROT_READ);
}

// Census of everyone who wrote the span, in a form usable from a signal
// handler.  The run that matters is the one that crashes, and a crash never
// reaches the orderly shutdown path.
void guardCensusToStderr() {
  char buf[192];
  int n = snprintf(buf, sizeof buf,
                   "[WGUARD] censo: %d escritor(es), %lu falta(s), "
                   "%lu fora da janela\n",
                   static_cast<int>(g_guardWriterCount), g_guardFaults,
                   g_guardIgnored);
  ssize_t ignored = write(2, buf, n);
  for (int i = 0; i < g_guardWriterCount; i++) {
    n = snprintf(buf, sizeof buf,
                 "[WGUARD]   pc=%p 1a em 0x8%07X x%lu ultimo=0x%08X\n",
                 reinterpret_cast<void *>(g_guardWriters[i].pc),
                 g_guardWriters[i].firstOffset, g_guardWriters[i].count,
                 g_guardWriters[i].lastValue);
    ignored = write(2, buf, n);
  }
  (void)ignored;
}

void guardSigsegv(int sig, siginfo_t *info, void *ctx) {
  uint8_t *fault = static_cast<uint8_t *>(info->si_addr);
  if (fault < g_guardBase || fault >= g_guardBase + g_guardLen) {
    // Not ours -- this is the crash we are hunting, or an unrelated one.
    // Report what the guard saw before the default action kills us.
    guardCensusToStderr();
    signal(sig, SIG_DFL);
    return;
  }
  mprotect(g_guardBase, g_guardLen, PROT_READ | PROT_WRITE);

  auto *uc = static_cast<ucontext_t *>(ctx);
  const uintptr_t pc = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
  const uint32_t off = static_cast<uint32_t>(fault - g_guardRamBase);
  g_guardFaults++;

  if (fault < g_guardWatchLo || fault >= g_guardWatchHi) {
    // Same page, different word.  Count it and re-arm without reporting.
    g_guardIgnored++;
    if (g_guardFaults < g_guardFaultBudget) {
      uc->uc_mcontext.gregs[REG_EFL] |= static_cast<greg_t>(0x100);
      g_guardStepping = 1;
    }
    return;
  }

  int slot = -1;
  for (int i = 0; i < g_guardWriterCount; i++) {
    if (g_guardWriters[i].pc == pc) {
      slot = i;
      break;
    }
  }
  if (slot < 0 && g_guardWriterCount < kGuardMaxPcs) {
    slot = g_guardWriterCount;
    g_guardWriters[slot] = GuardWriter{pc, off, 0, 0};
    g_guardWriterCount = slot + 1;

    if (g_guardShots < g_guardShotLimit) {
      g_guardShots++;
      // write(2) and backtrace() are the async-signal-safe-ish pair; fmt and
      // printf are deliberately not used here.
      char buf[160];
      int n = snprintf(buf, sizeof buf,
                       "\n[WGUARD] #%u escrita em 0x8%07X (phys 0x%X) "
                       "pc=%p -- pilha do host:\n",
                       g_guardShots, off, off, reinterpret_cast<void *>(pc));
      ssize_t ignored = write(2, buf, n);
      (void)ignored;
      void *bt[32];
      int frames = backtrace(bt, 32);
      backtrace_symbols_fd(bt, frames, 2);
    }
  }
  if (slot >= 0) {
    g_guardWriters[slot].count++;
    g_guardPendingSlot = slot;
    g_guardPendingAddr = fault;
  }

  if (g_guardFaults >= g_guardFaultBudget) {
    const char msg[] = "[WGUARD] orcamento de faltas esgotado -- guarda desligada\n";
    ssize_t ignored = write(2, msg, sizeof msg - 1);
    (void)ignored;
    return; // leave the span writable
  }

  // Re-arm: let the store retry, then trap on the next instruction.
  uc->uc_mcontext.gregs[REG_EFL] |= static_cast<greg_t>(0x100);
  g_guardStepping = 1;
}

} // namespace
#endif // PS1_HAVE_POSIX_SIGNALS

namespace {
// Presented frames, guest VBlanks and wall time, side by side.
//
// The two clocks are separate: the render loop is paced by the compositor and
// has been measured between 32 and 54 frames per second during play, while the
// guest advances on its own 60 Hz pump.  Printing both is what turns "the game
// feels slow" into a number, and tells which of the two is behind.
std::chrono::steady_clock::time_point g_runStart;
// Hardware ticks actually issued: CDROM state machine plus the root counters.
std::atomic<uint64_t> g_hwTicks{0};

void reportClocks(uint64_t renderFrames) {
  using namespace std::chrono;
  const double secs =
      duration_cast<milliseconds>(steady_clock::now() - g_runStart).count() /
      1000.0;
  if (secs <= 0.0)
    return;
  const uint32_t vsyncs =
      ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
  const uint64_t hw = g_hwTicks.load(std::memory_order_relaxed);
  fmt::print("[clocks] {:.1f}s  render {} ({:.1f}/s)  guest vblank {} ({:.1f}/s)"
             "  hw tick {} ({:.1f}/s)\n",
             secs, renderFrames, renderFrames / secs, vsyncs, vsyncs / secs, hw,
             hw / secs);
}

} // namespace

#if PS1_HAVE_POSIX_SIGNALS && defined(__x86_64__) // the write guard single-steps with EFLAGS.TF
namespace {
// Called at shutdown so a run that caught several writers still reports the
// full census, not only the ones whose stack fit in the shot budget.
void dumpWriteGuard() {
  if (g_guardBase == nullptr)
    return;
  mprotect(g_guardBase, g_guardLen, PROT_READ | PROT_WRITE);
  if (g_guardWriterCount == 0) {
    fmt::print(stderr,
               "[WGUARD] nenhuma escrita na janela ({} falta(s) na pagina)\n",
               g_guardFaults);
    return;
  }
  guardCensusToStderr();
}

// Arming is deferred to `PS1_WRITE_GUARD_AT=<vsync>` so that boot-time writes
// by legitimate owners do not consume the one-shot before the game reaches the
// state under investigation.
uint32_t g_guardArmAt = 0;
bool g_guardArmed = false;

void armWriteGuard() {
  if (g_guardArmed || g_guardBase == nullptr) return;
  g_guardArmed = true;
  if (mprotect(g_guardBase, g_guardLen, PROT_READ) != 0) {
    fmt::print(stderr, "[WGUARD] mprotect falhou ao armar\n");
    return;
  }
  fmt::print(stderr, "[WGUARD] armada em phys 0x{:X}..0x{:X}\n",
             static_cast<uint32_t>(g_guardBase - g_guardRamBase),
             static_cast<uint32_t>(g_guardBase - g_guardRamBase + g_guardLen));
}

void installWriteGuard(uint8_t *ramPtr) {
  const char *spec = std::getenv("PS1_WRITE_GUARD");
  if (!spec || !*spec) return;
  if (const char *at = std::getenv("PS1_WRITE_GUARD_AT"))
    g_guardArmAt = std::strtoul(at, nullptr, 10);
  if (const char *n = std::getenv("PS1_WRITE_GUARD_SHOTS"))
    g_guardShotLimit = std::strtoul(n, nullptr, 10);
  if (const char *n = std::getenv("PS1_WRITE_GUARD_FAULTS"))
    g_guardFaultBudget = std::strtoul(n, nullptr, 10);
  unsigned long watchBytes = 0;
  if (const char *n = std::getenv("PS1_WRITE_GUARD_BYTES"))
    watchBytes = std::strtoul(n, nullptr, 0);
  char *end = nullptr;
  const uint32_t guest = std::strtoul(spec, &end, 0);
  unsigned pages = 1;
  if (end && *end == ',') pages = std::strtoul(end + 1, nullptr, 0);
  if (pages == 0) pages = 1;

  const long ps = sysconf(_SC_PAGESIZE);
  const uint32_t phys = guest & 0x1FFFFFFFu;
  uint8_t *want = ramPtr + phys;
  uint8_t *aligned = reinterpret_cast<uint8_t *>(
      reinterpret_cast<uintptr_t>(want) & ~static_cast<uintptr_t>(ps - 1));

  g_guardRamBase = ramPtr;
  g_guardBase = aligned;
  g_guardLen = static_cast<std::size_t>(ps) * pages;
  if (watchBytes > 0) {
    g_guardWatchLo = want;
    g_guardWatchHi = want + watchBytes;
    if (g_guardWatchHi > g_guardBase + g_guardLen)
      g_guardWatchHi = g_guardBase + g_guardLen;
  } else {
    g_guardWatchLo = g_guardBase;
    g_guardWatchHi = g_guardBase + g_guardLen;
  }

  struct sigaction sa {};
  sa.sa_sigaction = guardSigsegv;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, nullptr);

  struct sigaction st {};
  st.sa_sigaction = guardSigtrap;
  st.sa_flags = SA_SIGINFO;
  sigemptyset(&st.sa_mask);
  sigaction(SIGTRAP, &st, nullptr);

  // The dispatcher aborts on an unmapped target, which is exactly the failure
  // this guard is usually chasing.  Print the census on the way out.
  struct sigaction sab {};
  sab.sa_handler = [](int) {
    guardCensusToStderr();
    signal(SIGABRT, SIG_DFL);
    raise(SIGABRT);
  };
  sigemptyset(&sab.sa_mask);
  sigaction(SIGABRT, &sab, nullptr);

  fmt::print(stderr, "[WGUARD] alvo phys 0x{:X}..0x{:X} ({} pagina(s)), "
                     "armar em vsync {}, {} tiro(s), {} falta(s), "
                     "janela 0x{:X}..0x{:X}\n",
             static_cast<uint32_t>(g_guardBase - ramPtr),
             static_cast<uint32_t>(g_guardBase - ramPtr + g_guardLen), pages,
             g_guardArmAt, g_guardShotLimit, g_guardFaultBudget,
             static_cast<uint32_t>(g_guardWatchLo - ramPtr),
             static_cast<uint32_t>(g_guardWatchHi - ramPtr));
  if (g_guardArmAt == 0)
    armWriteGuard();
}
} // namespace
#else
// Write guard relies on mprotect + SIGSEGV/SIGTRAP; not available on Windows.
namespace {
uint32_t g_guardArmAt = 0;
bool g_guardArmed = false;
void armWriteGuard() {}
void dumpWriteGuard() {}
void installWriteGuard(uint8_t *) {
  if (std::getenv("PS1_WRITE_GUARD"))
    fmt::print(stderr, "[WGUARD] not supported on this platform\n");
}
} // namespace
#endif

// Lockstep mode advances the SPU from the VBlank tick instead, so voice state
// depends on VBlanks, not on wall time the client spends thinking.
static std::atomic<bool> g_spuOnGameThread{false};

// ---------------------------------------------------------------------------
// Emulation speed (fast forward)
//
// Guest time follows the wall clock in three places: the VBlank schedule, the
// scanline clock VSync(1) reads, and the CD drive's time slices. All three are
// scaled by the current speed, so the game runs N times faster with its
// timing intact. Input scripts are keyed to VBlank counts and stay in step.
//
//   --speed <x> / PS1_SPEED=<x>   base speed (default 1; e.g. 4, 0.5, max)
//   --skipintro / PS1_SKIP_INTRO=1  only the fade-out of each logo (flagged
//                                   patch "skipintro"), and START pressed
//                                   once the intro movie is playing
//   PS1_FF_SPEED=<x>              speed while Tab or controller R3 is held: 2, 3, 4
//                                 (default) or 8; another value snaps to those
//
// For --speed, `max` means 64x: in practice as fast as the host can run the game. Sound
// is pulled by the audio device in real time and doesn't speed up.
// ---------------------------------------------------------------------------
static double parseSpeed(const char *s, double fallback) {
  if (!s || !*s)
    return fallback;
  if (std::string(s) == "max")
    return 64.0;
  const double v = std::strtod(s, nullptr);
  return (v >= 0.1 && v <= 64.0) ? v : fallback;
}
static double g_baseSpeed = 1.0;
// Debug mode (`--debug` / PS1_DEBUG=1): enables the game's [[debug.cheats]],
// which PS1_CHEATS=<name,...|all> switches on at start and the debug menu
// (runtime/ui/debug_menu.h) live.
static bool g_debug = false;
static ps1::debug::Cheats g_cheats;
// The debug menu: asked for by the hotkey, the pad chord or the input
// script's `debug` (any thread); the game thread pauses at its next VBlank
// (vblankTick) and the main thread shows the menu. 0 running, 1 the game
// waits, 2 let go (as g_settingsPause).
static std::atomic<bool> g_debugMenuRequest{false};
static std::atomic<int> g_debugPause{0};
// Save states (runtime/save_state.h, docs/notes/save-states.md): F5 / F7 and
// the pad chords ask (any thread); the game thread saves at the end of a
// VBlank's work when the interpreter is at a safe point, and loads by
// unwinding to the thread's top (StateLoadRestart) and resuming there.
static std::atomic<int> g_stateSlot{1};
static std::atomic<int> g_stateSaveRequest{-1}; // slot; -1 none
static std::atomic<int> g_stateLoadRequest{-1};
static std::atomic<bool> g_stateWriting{false};
// Pad buttons (PS1 bits) of a closed save-state chord, held back from the game
// until the chord's buttons are all let go (the pad filter applies it).
static std::atomic<uint16_t> g_stateChordMask{0};
static std::atomic<uint16_t> g_statePulseMask{0}; // a lead Select tap, given late
static std::string g_stateDir = "savestates";
static std::string g_stateGame;     // the disc's serial (or the config's name)
static bool g_stateResyncFrame = false, g_stateResyncCd = false; // game thread
// VBlanks a load moved the counter back by, summed: test scripts and the
// filmstrip run on the counter plus this, so they never go back in time.
static std::atomic<uint32_t> g_stateVblankShift{0};
// Rolling states for bug reports (docs/notes/bug-reports.md): a raw capture
// every PS1_REPORT_STATE_EVERY VBlanks (default 9000 = 2.5 minutes, 0 = off),
// the last two kept (~4 MB each, game thread only). A report takes the oldest
// one its input ring still reaches, so inputs.txt replays from that state.
struct RollState {
  uint32_t vblank = 0;
  std::shared_ptr<std::vector<uint8_t>> body;
};
static RollState g_roll[2];
static int g_rollN = 0;
static uint32_t g_rollNext = 0;
static bool g_rollReset = true; // a state load starts a new timeline
struct StateLoadRestart {
  std::vector<uint8_t> body;
  int slot = -1;
  std::string path;
  uint32_t vblank = 0; // the VSync counter the state was taken at
};
// A slot's banner: its date and thumbnail, or "empty".
static void showStateSlot(ps1::gpu::OsdBanner banner, int slot, uint32_t ms) {
  ps1::savestate::Info info;
  std::string err;
  const std::string path = ps1::savestate::slotPath(g_stateDir, g_stateGame, slot);
  if (ps1::savestate::readInfo(path, info, err) != ps1::savestate::Problem::None) {
    ps1::gpu::osd().showState(banner == ps1::gpu::OsdBanner::StateSlot ||
                                      banner == ps1::gpu::OsdBanner::StateConfirm
                                  ? ps1::gpu::OsdBanner::StateEmpty
                                  : banner,
                              slot, ms);
    return;
  }
  char when[32] = {};
  const std::time_t t = static_cast<std::time_t>(info.time);
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &t);
#else
  localtime_r(&t, &local);
#endif
  std::strftime(when, sizeof when, "%m-%d %H:%M", &local);
  ps1::gpu::osd().showState(banner, slot, ms, when, std::move(info.thumb),
                            ps1::savestate::kThumbW, ps1::savestate::kThumbH);
}
static void requestStateSave(const char *why) {
  const int slot = g_stateSlot.load(std::memory_order_relaxed);
  g_stateSaveRequest.store(slot, std::memory_order_release);
  fmt::print("[state] save to slot {} requested ({})\n", slot, why);
}
static void requestStateLoad(const char *why) {
  const int slot = g_stateSlot.load(std::memory_order_relaxed);
  // A player's load (F7, the pad chord) asks to be pressed again within 2 s;
  // scripts and the PS1_STATE_* test hooks don't (PS1_STATE_CONFIRM=0: nor
  // the keys).
  static const bool skipAll = [] {
    const char *e = std::getenv("PS1_STATE_CONFIRM");
    return e && std::string(e) == "0";
  }();
  const bool interactive = std::string(why) == "F7" || std::string(why) == "controller";
  if (interactive && !skipAll) {
    static ps1::input::LoadConfirm confirm;
    if (!confirm.press(slot, SDL_GetTicks())) {
      showStateSlot(ps1::gpu::OsdBanner::StateConfirm, slot, ps1::input::LoadConfirm::kWindowMs);
      fmt::print("[state] load from slot {}: press again to confirm ({})\n", slot, why);
      return;
    }
  }
  g_stateLoadRequest.store(slot, std::memory_order_release);
  fmt::print("[state] load from slot {} requested ({})\n", slot, why);
}
static void stepStateSlot(int delta) {
  const int n = ps1::savestate::kSlots;
  const int slot = ((g_stateSlot.load(std::memory_order_relaxed) + delta) % n + n) % n;
  g_stateSlot.store(slot, std::memory_order_relaxed);
  showStateSlot(ps1::gpu::OsdBanner::StateSlot, slot, 2500);
  fmt::print("[state] slot {}\n", slot);
}
static double g_ffSpeed = 4.0;
static std::atomic<bool> g_fastForwardHeld{false};
static std::atomic<bool> g_fastForwardScript{false}; // PS1_INPUT_SCRIPT `ff`
// Host menus open (runHostMenu: Settings and what it opens, First Boot, the
// debug menu). Fast forward is off for as long as one is: its input is
// ignored and a script's hold waits for the menu to close.
static ps1::input::FastForwardGate g_ffGate;
static bool fastForwardActive() {
  return g_ffGate.active(g_fastForwardHeld.load(std::memory_order_relaxed) ||
                         g_fastForwardScript.load(std::memory_order_relaxed));
}
// [prompts] follow, live (a ps1::input::PromptMode): the Settings menu sets it,
// the SDL loop hands it to its ActiveDeviceTracker.
static std::atomic<int> g_promptMode{0};
// The icon-set menu index of g_bindings.promptStyle (settings_menu.h promptIcons).
static const char *const kIconStyles[] = {"auto", "xbox", "playstation", "nintendo", "generic"};
static std::atomic<bool> g_fastForwardMute{false}; // controls.toml [fast_forward] audio
// Which button icons the game thread paints into VRAM: -1 the game's own,
// 0 keyboard, 1 + PadFamily for a pad. Written by the event loop.
static std::atomic<int> g_promptIcons{0};
// The confirm/cancel swap (controls.toml [menus] confirm, PS1_CONFIRM) is in
// effect: a menu owns the pad and the modern layout is on. Prompt icons follow.
static std::atomic<bool> g_confirmSwapped{false};
// The layout the pad filter applies (game thread); the Settings menu changes
// it live. Set from g_bindings.confirmSwap and PS1_CONFIRM at start-up.
static std::atomic<bool> g_confirmModern{true};
// The map shortcut's settings as the pad filter reads them, live
// (g_holdMenuForMap / g_holdMenuForMapMs after PS1_HOLD_MAP*).
static std::atomic<bool> g_holdMapLive{true};
static std::atomic<uint32_t> g_holdMapMsLive{500};
// The map shortcut (runtime/input/menu_hold.h): the dedicated map button
// (controls.toml map: M, touchpad; PS1_INPUT_SCRIPT `map`) is down.
static std::atomic<bool> g_mapKeyDown{false}, g_mapPadDown{false}, g_mapScriptDown{false};
static bool g_skipIntro = false;
static uint64_t g_cdClippedUs = 0; // wall time the VBlank schedule dropped (resyncs)
// Load turbo (`[load_turbo]` in the game TOML, PS1_LOAD_TURBO=<speed|0>):
// while the game's own file-load state says a blocking load is in progress,
// the guest runs at `speed` x. Root-counter events (Vagrant Story's sound
// driver tick) and the audio device stay on real time, so music keeps its
// tempo. Sampled once per VBlank on the game thread (loadTurboUpdate).
struct LoadTurboConfig {
  double speed = 0.0;            // 0: off
  uint32_t busyWord = 0;         // u32, non-zero while files are queued
  uint32_t stateByte = 0;        // u8 drive state machine
  std::vector<uint32_t> busyStates;
  // While every [addr, value] code word matches (an interactive module is
  // resident), a load also needs gateWord's u32 to be one of gateValues.
  std::vector<std::pair<uint32_t, uint32_t>> moduleWords;
  uint32_t gateWord = 0;
  uint32_t tickWord = 0;        // u16 sound-driver tick counter (log only)
  std::vector<uint32_t> gateValues;
  int enterFrames = 2, releaseFrames = 16;
};
static LoadTurboConfig g_loadTurboCfg;
static std::atomic<bool> g_loadTurbo{false};
static bool loadTurboActive() {
  return g_loadTurbo.load(std::memory_order_relaxed) && !fastForwardActive();
}
static double currentSpeed() {
  if (fastForwardActive())
    return g_ffSpeed;
  if (loadTurboActive())
    return std::max(g_baseSpeed, g_loadTurboCfg.speed);
  return g_baseSpeed;
}

// The state ring's record for this VBlank (report_rings.h for the addresses).
// Reads guest RAM through the plain accessors; no allocation.
static ps1::debug::StateRecord sampleGameState(ps1::Memory &mem, uint32_t vblank) {
  ps1::debug::StateRecord r;
  r.vblank = vblank;
  r.zone = static_cast<uint16_t>(mem.read32(0x800F1880));
  r.room = static_cast<uint8_t>(mem.read32(0x800F18B4));
  r.control = mem.read32(0x800F196C);
  r.menu = mem.read8(0x800F51C0);
  r.transition = mem.read8(0x800F1A48);
  r.event = mem.read8(0x800F4C34);
  auto isRam = [](uint32_t a) { return (a & 0x1FFFFFFFu) < 0x200000u; };
  const uint32_t actor = mem.read32(0x800F1928);
  const uint32_t stats = isRam(actor) ? mem.read32(actor + 0x3C) : 0;
  if (isRam(stats) && isRam(stats + 0x24)) {
    r.hasStats = true;
    r.hp = mem.read16(stats + 0x18);
    r.hpMax = mem.read16(stats + 0x1A);
    r.mp = mem.read16(stats + 0x1C);
  }
  const uint32_t ent = isRam(actor) ? mem.read32(actor + 0x44) : 0;
  if (isRam(ent) && isRam(ent + 0x28)) {
    r.hasPos = true;
    r.posX = static_cast<int16_t>(mem.read16(ent + 0x1C));
    r.posY = static_cast<int16_t>(mem.read16(ent + 0x1E));
    r.posZ = static_cast<int16_t>(mem.read16(ent + 0x20));
    r.facing = static_cast<int16_t>(mem.read16(ent + 0x26));
  }
  return r;
}

// The plain title of a room for a report's summary, from the disc (the map
// screen's scene names); read once. Game thread, or the main thread when the
// game thread is stuck.
static void fillRoomTitle(ps1::debug::ReportSummary &s, ps1::cdrom::VirtualFs *fs,
                          bool gameThread) {
  if (s.zone < 0)
    return;
  static std::vector<VsWarpRoom> rooms;
  static std::atomic<bool> ready{false};
  if (!ready.load(std::memory_order_acquire)) {
    // The disc is only read on the game thread; the hang path (main thread)
    // uses the table only if a game-thread report already made it.
    if (!gameThread)
      return;
    rooms = vs_warp_rooms(fs);
    ready.store(true, std::memory_order_release);
  }
  for (const auto &r : rooms)
    if (r.zone == s.zone && r.map == s.room) {
      s.roomName = r.name ? r.name : "";
      s.areaTitle = r.area ? r.area : "";
      return;
    }
}

// Gameplay bug reports (runtime/debug/bug_report.h, docs/notes/bug-reports.md).
// The host asks (F12, the L3+R3 chord, the input script's `report`); the game
// thread copies the state at its next VBlank and hands it to the writer.
enum BugReportTrigger : int { kReportNone, kReportKey, kReportPad, kReportScript };
static std::atomic<int> g_bugReportRequest{kReportNone};
static ps1::debug::BugReportWriter g_bugReports;
static std::string g_controlsPath; // the controls.toml in use, if any

#if !defined(_WIN32)
extern char **environ;
#endif
// The command line and every PS1_* variable: how this run was set up.
static std::string runSetupText(int argc, char **argv) {
  std::string s = "command line:";
  for (int i = 0; i < argc; ++i)
    s += fmt::format(" \"{}\"", argv[i]);
  s += "\n\nenvironment (PS1_*):\n";
#if defined(_WIN32)
  char **env = _environ;
#else
  char **env = environ;
#endif
  for (char **e = env; e && *e; ++e)
    if (std::strncmp(*e, "PS1_", 4) == 0)
      s += std::string(*e) + "\n";
  return s;
}

// `PS1_WAV=<path>`: record the mixer's output (44.1 kHz stereo S16) to a WAV
// file, so a run's sound can be listened to or measured afterwards. The
// header's sizes are patched on every write, so a killed run leaves a
// playable file.
static void recordAudio(const uint8_t *data, int len) {
  static const char *path = std::getenv("PS1_WAV");
  if (!path || !*path)
    return;
  static std::FILE *f = nullptr;
  static uint32_t bytes = 0;
  if (!f) {
    f = std::fopen(path, "wb");
    if (!f) {
      path = nullptr;
      return;
    }
    const uint8_t header[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
                                'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                                0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 16, 0,
                                'd', 'a', 't', 'a', 0, 0, 0, 0};
    std::fwrite(header, 1, sizeof header, f);
  }
  std::fwrite(data, 1, len, f);
  bytes += static_cast<uint32_t>(len);
  const uint32_t riff = bytes + 36;
  std::fseek(f, 4, SEEK_SET);
  std::fwrite(&riff, 4, 1, f);
  std::fseek(f, 40, SEEK_SET);
  std::fwrite(&bytes, 4, 1, f);
  std::fseek(f, 0, SEEK_END);
  std::fflush(f);
}

// `PS1_SPU_TRACE=<path>`: every SPU register write the game makes, and its
// reads of the registers the hardware updates (envelope level, repeat
// address, ENDX, SPUSTAT), one line each: "<tick> W|R <offset> <value>" in
// hex, offset from 1F801C00h. `PS1_SPU_TRACE_TICK=<addr>` names a u16 in
// guest RAM to stamp each line with (VS: the sound driver's tick counter
// 0x8002F54C), so the stream lines up with a reference emulator's
// (tools/sfx_compare.py). A data capture like PS1_WAV, not a log: it goes
// straight to its file (opt-in, never on by default), flushed every few
// thousand lines, so a killed run keeps nearly all of it.
static std::FILE *g_spuTraceFile = nullptr;
static uint32_t g_spuTraceTickAddr = 0;
static void spuTrace(char kind, uint32_t offset, uint16_t value, uint64_t sample) {
  static std::atomic<uint32_t> lines{0};
  if (kind == 'K') { // mixer thread: the sample at which a key-on/off was heard
    fmt::print(g_spuTraceFile, "{:X} K {:03X} {:04X}\n", sample, offset, value);
    return;
  }
  uint32_t tick = 0;
  if (g_spuTraceTickAddr && ps1::detail::g_emuptr_ram)
    std::memcpy(&tick, ps1::emuptr_translate(g_spuTraceTickAddr), 2);
  fmt::print(g_spuTraceFile, "{:04X} {} {:03X} {:04X}\n", tick, kind, offset, value);
  if (++lines % 4096 == 0)
    std::fflush(g_spuTraceFile);
}
static void setupSpuTrace(ps1::spu::SPU &spu) {
  const char *path = std::getenv("PS1_SPU_TRACE");
  if (!path || !*path)
    return;
  g_spuTraceFile = std::fopen(path, "w");
  if (!g_spuTraceFile)
    return;
  if (const char *t = std::getenv("PS1_SPU_TRACE_TICK"))
    g_spuTraceTickAddr = static_cast<uint32_t>(std::strtoul(t, nullptr, 0));
  spu.setAccessTrace(&spuTrace);
}

// Output volume, 0..256 (256 = the SPU's own level): [audio] volume (0..1)
// in controls.toml or settings.toml, default 0.5 (the faithful level was too
// loud for the user, 2026-12-06); PS1_VOLUME (0..1) overrides. The menus
// change it live.
static std::atomic<int32_t> g_volume{128};
static int32_t volumeFromUnit(double v) {
  return static_cast<int32_t>(std::lround(std::clamp(v, 0.0, 1.0) * 256));
}
// A short soft tone the menus play when the volume changes (samples left;
// the audio thread counts it down), so the level can be heard before the
// game makes any sound.
static std::atomic<int32_t> g_previewTone{0};
static std::atomic<bool> g_previewToneRestart{false}; // set by the menus, taken here
static void mixPreviewTone(int16_t *pcm, uint32_t frames) {
  if (g_previewToneRestart.exchange(false, std::memory_order_relaxed))
    g_previewTone.store(44100 / 5, std::memory_order_relaxed);
  int32_t left = g_previewTone.load(std::memory_order_relaxed);
  if (left <= 0)
    return;
  static uint32_t phase = 0;
  const int32_t total = 44100 / 5; // the tone's length, as startPreviewTone sets it
  for (uint32_t i = 0; i < frames && left > 0; ++i, --left) {
    // 440 Hz triangle, faded in and out over 10 ms so it doesn't click.
    phase = (phase + 440u * 65536u / 44100u) & 0xFFFFu;
    const int32_t tri = phase < 32768 ? static_cast<int32_t>(phase) - 16384
                                      : 49152 - static_cast<int32_t>(phase);
    const int32_t age = total - left, fade = 441;
    const int32_t env = std::min({age, left, fade});
    const int32_t s = tri * env / fade / 2; // about -18 dBFS before the volume
    for (int c = 0; c < 2; ++c)
      pcm[i * 2 + c] = static_cast<int16_t>(std::clamp(pcm[i * 2 + c] + s, -32768, 32767));
  }
  g_previewTone.store(left, std::memory_order_relaxed);
}
// Only the audio thread writes g_previewTone, so a restart is never lost.
static void startPreviewTone() { g_previewToneRestart.store(true, std::memory_order_relaxed); }

// The Settings menu has the game paused: the sound driver's ticks stop with
// it, so the SPU would hold its notes; play silence (and the preview tone).
static std::atomic<bool> g_audioPaused{false};
// The app is in the background (Android: home, app switch, the screen off).
// Set from SDL's app events as they are queued (appEventWatch, any thread):
// the game thread holds at its next VBlank (vblankTick) and the audio plays
// silence until the app is back. The VBlank schedule and the CD's slices drop
// the time away (their resync), so there is no catch-up sprint afterwards.
static std::atomic<bool> g_appBackground{false};

// The prompts before any input. Android: the on-screen touch buttons (PS1
// shapes, android/.../TouchControls.java) or a gamepad, never the keyboard.
static ps1::input::PromptDevice initialPromptDevice(bool pads) {
#if defined(__ANDROID__)
  (void)pads;
  return ps1::input::PromptDevice::Gamepad;
#else
  return pads ? ps1::input::PromptDevice::Gamepad : ps1::input::PromptDevice::Keyboard;
#endif
}
// The on-screen touch buttons (Android; TouchControls.java draws them and
// hands over what the fingers hold). settings.toml [touch] enabled / opacity.
static bool g_touchEnabled = true;
static int g_touchOpacity = 60; // percent, 10..100
static uint32_t hostTouchButtons() {
#if defined(__ANDROID__)
  return ps1::platform::touchButtons();
#else
  return 0;
#endif
}
static void applyTouchControls() {
#if defined(__ANDROID__)
  ps1::platform::setTouchControls(g_touchEnabled, g_touchOpacity,
                                  ps1::gpu::wideWidth() * 100 / 240);
#endif
}
// No gamepad (left): on Android the prompts show the touch buttons' shapes.
static void touchPrompts(ps1::input::ActiveDeviceTracker &t, uint64_t nowMs) {
#if defined(__ANDROID__)
  t.onPadButton(ps1::input::PadFamily::PlayStation, nowMs);
#else
  (void)t, (void)nowMs;
#endif
}
static std::atomic<bool> g_appTerminating{false};
static int appEventWatch(void *, SDL_Event *e) {
  // Android quits a backgrounded app by resuming its event loop: the game
  // stays held through the teardown.
  if (e->type == SDL_QUIT || e->type == SDL_APP_TERMINATING)
    g_appTerminating.store(true, std::memory_order_release);
  if (e->type == SDL_APP_WILLENTERBACKGROUND || e->type == SDL_APP_DIDENTERBACKGROUND) {
    if (!g_appBackground.exchange(true, std::memory_order_acq_rel))
      fmt::print("[app] in the background: the game is paused\n");
  } else if (e->type == SDL_APP_DIDENTERFOREGROUND &&
             !g_appTerminating.load(std::memory_order_acquire)) {
    if (g_appBackground.exchange(false, std::memory_order_acq_rel))
      fmt::print("[app] back in the foreground: the game carries on\n");
  }
  return 1;
}

static void audioCallback(void * /*userdata*/, uint8_t *stream, int len) {
  if (!g_spu || g_spuOnGameThread.load(std::memory_order_relaxed) ||
      g_audioPaused.load(std::memory_order_relaxed) ||
      g_appBackground.load(std::memory_order_relaxed)) {
    std::memset(stream, 0, len);
    // The menus' volume tone plays before the game starts, too.
    const uint32_t frames = len / (2 * sizeof(int16_t));
    mixPreviewTone(reinterpret_cast<int16_t *>(stream), frames);
    const int32_t volume = g_volume.load(std::memory_order_relaxed);
    auto *pcm = reinterpret_cast<int16_t *>(stream);
    for (uint32_t i = 0; i < frames * 2; ++i)
      pcm[i] = static_cast<int16_t>((pcm[i] * volume) >> 8);
    return;
  }
  uint32_t numSamples = len / (2 * sizeof(int16_t)); // stereo S16
  g_spu->generateSamples(reinterpret_cast<int16_t *>(stream), numSamples);
  recordAudio(stream, len);
  mixPreviewTone(reinterpret_cast<int16_t *>(stream), numSamples);
  // Output volume, after the hardware-accurate mix (and after the WAV
  // capture, which keeps the SPU's own level): g_volume.
  const int32_t volume = g_volume.load(std::memory_order_relaxed);
  if (volume != 256) {
    auto *pcm = reinterpret_cast<int16_t *>(stream);
    for (uint32_t i = 0; i < numSamples * 2; ++i)
      pcm[i] = static_cast<int16_t>((pcm[i] * volume) >> 8);
  }
  // Muted fast forward still runs the mixer, so voices and envelopes stay
  // in step for when it is let go.
  if (g_fastForwardMute.load(std::memory_order_relaxed) &&
      fastForwardActive())
    std::memset(stream, 0, len);
}

// SDL2 Key Mapping. The player's bindings (runtime/input/bindings.h): the
// built-in layout, overlaid by controls.toml next to the executable, or the
// file `PS1_CONTROLS` names. Format: configs/controls.example.toml.
static ps1::input::Bindings g_bindings = ps1::input::Bindings::defaults();
// What the Controls screen resets to: the built-in layout plus the game's own
// defaults, before the player's controls.toml (set after loadGameControls).
static ps1::input::Bindings g_baselineBindings = ps1::input::Bindings::defaults();

// The game's own defaults come first: `[input.controls]` in its --config TOML,
// in controls.toml's format (VS moves its first-person view, the PS1's R3, to
// the L3 click). The player's controls.toml then overrides them.
static void loadGameControls(const std::string &configPath) {
  if (configPath.empty())
    return;
  try {
    const auto cfg = toml::parse(configPath);
    if (!cfg.contains("input") || !cfg.at("input").contains("controls"))
      return;
    std::vector<std::string> errors;
    const int applied =
        g_bindings.applyToml(toml::format(cfg.at("input").at("controls")), errors);
    fmt::print("[input] game defaults: {} change{}\n", applied, applied == 1 ? "" : "s");
    for (const auto &e : errors)
      fmt::print(stderr, "[input] [input.controls]: {}\n", e);
  } catch (const std::exception &e) {
    fmt::print(stderr, "[input] [input.controls]: {}\n", e.what());
  }
}

// [game] storage_chest: "instant" (default) or "classic". PS1_CHEST overrides.
static std::string g_storageChest = "instant";
// [game] storage_chest_limits: "classic" (default until the First Boot menu
// asks) or "modern" (a second chest half kept in a sidecar file beside the
// card, src/psyq/vs_chest.cpp). PS1_CHEST_LIMITS overrides.
static std::string g_chestLimits = "classic";
// [game] save_list: "list" (default; one list of 50 slots over 10 card
// files, src/psyq/vs_savelist.cpp) or "classic" (the two-card picker).
// PS1_SAVE_LIST overrides.
static std::string g_saveList = "list";
// [game] hold_menu_for_map: holding the menu button (Triangle) in the field
// opens the map; hold_menu_for_map_ms is how long a hold is (default 500).
// PS1_HOLD_MAP=0|1 and PS1_HOLD_MAP_MS override.
static bool g_holdMenuForMap = true;
static uint32_t g_holdMenuForMapMs = 500;
// [game] list_paging: L2/R2 page through the menus' item lists
// (src/psyq/vs_listpage.cpp); default true. PS1_LIST_PAGING=0/1 overrides.
static bool g_listPaging = true;
static bool g_edgeWrap = true; // [widescreen] edge_wrap
// [input] late_poll: drain host input events as late as possible before the
// guest's pad latch instead of right after the last refresh (display-paced
// presentation only; runtime/input/late_poll.h). Default false.
// PS1_LATE_POLL=0|1 overrides; PS1_LATE_POLL_LEAD_US (default 1500) is how
// long before the predicted latch the drain runs.
static bool g_latePoll = false;
static int64_t g_latePollLeadNs = 1'500'000;
// Latency probe (PS1_LATENCY=1): how stale host input is at each pad latch.
static ps1::input::PollProbe g_pollProbe;
// [game] forest_map: "modern" (default; Snowfly Forest exits on the map
// screen and minimap are labelled, src/psyq/vs_forestmap.cpp) or "classic".
// PS1_FOREST_MAP overrides.
static std::string g_forestMap = "modern";

static void parseGameOptions(const std::string &text) {
  try {
    std::istringstream in(text);
    const auto doc = toml::parse(in, "controls.toml");
    if (doc.contains("game") && doc.at("game").contains("storage_chest"))
      g_storageChest = toml::find<std::string>(doc.at("game"), "storage_chest");
    if (doc.contains("game") && doc.at("game").contains("storage_chest_limits"))
      g_chestLimits = toml::find<std::string>(doc.at("game"), "storage_chest_limits");
    if (doc.contains("game") && doc.at("game").contains("save_list"))
      g_saveList = toml::find<std::string>(doc.at("game"), "save_list");
    if (doc.contains("game") && doc.at("game").contains("hold_menu_for_map"))
      g_holdMenuForMap = toml::find<bool>(doc.at("game"), "hold_menu_for_map");
    if (doc.contains("game") && doc.at("game").contains("hold_menu_for_map_ms"))
      g_holdMenuForMapMs = static_cast<uint32_t>(
          std::clamp<int64_t>(toml::find<int64_t>(doc.at("game"), "hold_menu_for_map_ms"), 100, 3000));
    if (doc.contains("input") && doc.at("input").contains("late_poll"))
      g_latePoll = toml::find<bool>(doc.at("input"), "late_poll");
    if (doc.contains("game") && doc.at("game").contains("list_paging"))
      g_listPaging = toml::find<bool>(doc.at("game"), "list_paging");
    if (doc.contains("widescreen") && doc.at("widescreen").contains("edge_wrap"))
      g_edgeWrap = toml::find<bool>(doc.at("widescreen"), "edge_wrap");
    if (doc.contains("game") && doc.at("game").contains("forest_map"))
      g_forestMap = toml::find<std::string>(doc.at("game"), "forest_map");
    if (doc.contains("audio") && doc.at("audio").contains("volume")) {
      const auto &v = doc.at("audio").at("volume");
      if (v.is_floating() || v.is_integer())
        g_volume = volumeFromUnit(v.is_floating() ? v.as_floating()
                                                  : static_cast<double>(v.as_integer()));
      else
        fmt::print(stderr, "[audio] volume: expected a number from 0 to 1\n");
    }
  } catch (const std::exception &e) {
    fmt::print(stderr, "[game] controls.toml: {}\n", e.what());
  }
}

// The instant storage chest (src/psyq/vs_chest.cpp) runs while the flag
// "instantchest" is set; "classic" keeps the original card screens.
static void applyStorageChest() {
  if (const char *e = std::getenv("PS1_CHEST"); e && *e)
    g_storageChest = e;
  if (g_storageChest != "instant" && g_storageChest != "classic") {
    fmt::print(stderr, "[game] storage_chest: unknown \"{}\" (instant, classic); using instant\n",
               g_storageChest);
    g_storageChest = "instant";
  }
  recomp_set_flag("instantchest", g_storageChest == "instant");
  fmt::print("[game] storage chest: {}\n", g_storageChest);
  if (const char *e = std::getenv("PS1_CHEST_LIMITS"); e && *e)
    g_chestLimits = e;
  if (g_chestLimits != "classic" && g_chestLimits != "modern") {
    fmt::print(stderr,
               "[game] storage_chest_limits: unknown \"{}\" (classic, modern); using classic\n",
               g_chestLimits);
    g_chestLimits = "classic";
  }
  recomp_set_flag("chestmodern", g_chestLimits == "modern");
  fmt::print("[game] storage chest limits: {}\n", g_chestLimits);
  if (const char *e = std::getenv("PS1_SAVE_LIST"); e && *e)
    g_saveList = e;
  if (g_saveList != "list" && g_saveList != "classic") {
    fmt::print(stderr, "[game] save_list: unknown \"{}\" (list, classic); using list\n",
               g_saveList);
    g_saveList = "list";
  }
  recomp_set_flag("savelist", g_saveList == "list");
  fmt::print("[game] save list: {}\n", g_saveList);
  if (const char *e = std::getenv("PS1_LIST_PAGING"); e && *e)
    g_listPaging = std::string(e) != "0" && std::string(e) != "false" && std::string(e) != "off";
  recomp_set_flag("listpaging", g_listPaging);
  fmt::print("[game] list paging (L2/R2): {}\n", g_listPaging ? "on" : "off");
  if (const char *e = std::getenv("PS1_FOREST_MAP"); e && *e)
    g_forestMap = e;
  if (g_forestMap != "modern" && g_forestMap != "classic") {
    fmt::print(stderr, "[game] forest_map: unknown \"{}\" (modern, classic); using modern\n",
               g_forestMap);
    g_forestMap = "modern";
  }
  recomp_set_flag("forestmap", g_forestMap == "modern");
  fmt::print("[game] forest map: {}\n", g_forestMap);
}

// One folder for everything the game writes: `--data DIR`, else
// RECOMPLAUNCHER_DATA (set by RecompLauncher). main() makes it the working
// folder, so memcards/, settings.toml, controls.toml, savestates/,
// game_assets/, texture_packs/, bug_reports/ and the logs all land there; the
// release's own files (configs/, generated/) are then read from g_installDir,
// the executable's folder. Both stay empty without a data folder, and nothing
// changes.
static std::filesystem::path g_dataDir;
static std::filesystem::path g_installDir;

static std::filesystem::path executableDir() {
  std::filesystem::path dir;
  if (char *base = SDL_GetBasePath()) {
    dir = std::filesystem::u8path(base);
    SDL_free(base);
  }
  return dir;
}

// A relative path the release ships (configs/..., generated/...): from the
// install folder when the working folder is the data folder.
static std::string fromInstall(const std::string &p) {
  if (g_installDir.empty() || p.empty())
    return p;
  const std::filesystem::path rel = std::filesystem::u8path(p);
  return rel.is_relative() ? (g_installDir / rel).string() : p;
}

static void loadControls() {
  std::string path;
  if (const char *p = std::getenv("PS1_CONTROLS")) {
    path = p;
  } else if (!g_dataDir.empty()) {
    path = (g_dataDir / "controls.toml").string();
  } else if (char *base = SDL_GetBasePath()) {
    path = std::string(base) + "controls.toml";
    SDL_free(base);
  }
  std::ifstream f(path);
  if (path.empty() || !f) {
    fmt::print("[input] controls: built-in layout ({} not found; see "
               "configs/controls.example.toml)\n",
               path.empty() ? "controls.toml" : path);
    return;
  }
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<std::string> errors;
  const int applied = g_bindings.applyToml(text, errors);
  g_controlsPath = path;
  fmt::print("[input] controls: {} ({} change{})\n", path, applied, applied == 1 ? "" : "s");
  for (const auto &e : errors)
    fmt::print(stderr, "[input] controls.toml: {}\n", e);
  // [display]: the screen filter (runtime/gpu/screen_filter.h).
  errors.clear();
  ps1::gpu::applyDisplayToml(text, ps1::gpu::filterSettings(), errors);
  for (const auto &e : errors)
    fmt::print(stderr, "[display] controls.toml: {}\n", e);
  parseGameOptions(text);
}

// The memory-card folder: `memcards/` beside the config; `[paths]
// memcard_dir` overrides it, and PS1_MEMCARD_DIR overrides both (test runs
// use a fresh directory). False (logged) when the config can't be parsed.
static bool memcardDirFor(const std::string &configPath, std::filesystem::path &cardDir) {
  cardDir = "memcards";
  const char *cardEnv = std::getenv("PS1_MEMCARD_DIR");
  if (cardEnv && *cardEnv) {
    cardDir = cardEnv;
  } else if (!configPath.empty()) {
    try {
      auto cfg = toml::parse(configPath);
      if (cfg.contains("paths")) {
        auto &paths = toml::find(cfg, "paths");
        if (paths.contains("memcard_dir"))
          cardDir = toml::find<std::string>(paths, "memcard_dir");
      }
    } catch (const std::exception &e) {
      fmt::print(stderr, "Failed to parse config: {}\n", e.what());
      return false;
    }
  }
  return true;
}

// The player's settings file (runtime/settings.h): beside the memory-card
// folder, or PS1_SETTINGS. Read after controls.toml, through the same
// parsers, so a key the menus wrote wins over controls.toml; the command line
// and PS1_* variables are applied after it and still win.
static ps1::SettingsFile g_settings;
// Rumble: the game's DualShock motor bytes (runtime/input/rumble.h) go to the
// open pads. settings.toml [controller] rumble (bool) and rumble_strength
// (0-100); PS1_RUMBLE=0|1 and PS1_RUMBLE_STRENGTH override them.
static ps1::input::RumbleState *g_rumbleState = nullptr; // for the Settings menu
static void configureRumble(ps1::input::RumbleState &r) {
  g_rumbleState = &r;
  bool on = g_settings.getBool("controller", "rumble", true);
  int pct = static_cast<int>(g_settings.getNumber("controller", "rumble_strength", 100));
  if (const char *e = std::getenv("PS1_RUMBLE"); e && *e)
    on = std::string(e) != "0";
  if (const char *e = std::getenv("PS1_RUMBLE_STRENGTH"); e && *e)
    pct = std::atoi(e);
  r.configure(on, pct);
  fmt::print("[rumble] {} at {}%\n", r.enabled() ? "on" : "off", r.strength());
}

// libpad never runs its SIO exchange here (docs/notes/input.md), so the
// actuator bytes it would send are read where the game keeps them: port 1's
// record at 0x80050190 (stride 11) holds the pair at +8 (small motor) and +9
// (large motor); PadSetAct(port, record+8, 2) registered it with the
// alignment table 00 01 FF FF FF FF at 0x8004A51C. Called each VBlank, which
// is the refresh the timeout in RumbleState counts on. A pad that is not a
// DualShock (the record's mode byte 0) gets 40 00, which decodes to off.
// `actuators` is the game TOML's [input] rumble_actuator_addr (0 = none).
static void pumpGameRumble(ps1::Memory &mem, ps1::input::InputController &input,
                           uint32_t actuators) {
  using ps1::input::PadType;
  if (!actuators)
    return; // the game's TOML names no actuator pair: the SIO path alone
  // The emulated pad is reported as plain (nothing sets another type), yet
  // the game still drives its actuator record, so only "no pad" gates the
  // pump; the SIO path keeps its stricter analog/DualShock check.
  if (input.getPadType(0) == PadType::None)
    return;
  input.rumble().setMotors(mem.read8(actuators), mem.read8(actuators + 1),
                           ps1::input::rumbleNowMs());
}

// Once per host loop: the motor levels go to every open pad when they change
// or every 60 ms (each call runs the motors for 150 ms, so a stopped game
// stops them). A change is logged, pad or no pad.
static void serviceRumble(const ps1::input::RumbleState &r,
                          const std::vector<SDL_GameController *> &pads) {
  static ps1::input::RumbleLevels last{};
  static uint64_t lastSend = 0;
  const uint64_t now = ps1::input::rumbleNowMs();
  const auto lv = r.levels(now);
  const bool changed = !(lv == last);
  if (changed)
    fmt::print("[rumble] t={}ms small={:02X} large={:02X} -> low={} high={}\n", now, r.small(),
               r.large(), lv.low, lv.high);
  if (!changed && !(lv.any() && now - lastSend >= 60))
    return;
  last = lv;
  lastSend = now;
  for (SDL_GameController *pad : pads)
    SDL_GameControllerRumble(pad, lv.low, lv.high, 150);
}

static void loadSettingsFile(const std::string &configPath) {
  std::filesystem::path cardDir;
  if (!memcardDirFor(configPath, cardDir))
    cardDir = "memcards";
  g_settings.setPath(ps1::settingsPathFor(cardDir, std::getenv("PS1_SETTINGS")));
  std::string err;
  if (!g_settings.load(err)) {
    fmt::print(stderr, "[settings] {}: {} (ignored; the menus will rewrite it)\n",
               g_settings.path().string(), err);
    return;
  }
  for (const auto &w : g_settings.warnings())
    fmt::print(stderr, "[settings] {}: {}\n", g_settings.path().string(), w);
  if (!g_settings.existed()) {
    fmt::print("[settings] {} (not written yet)\n", g_settings.path().string());
    return;
  }
  g_touchEnabled = g_settings.getBool("touch", "enabled", true);
  g_touchOpacity =
      std::clamp(static_cast<int>(g_settings.getNumber("touch", "opacity", 60)) / 10 * 10, 10, 100);
  const std::string text = g_settings.text();
  std::vector<std::string> errors;
  int applied = g_bindings.applyToml(text, errors);
  applied += ps1::gpu::applyDisplayToml(text, ps1::gpu::filterSettings(), errors);
  for (const auto &e : errors)
    fmt::print(stderr, "[settings] {}: {}\n", g_settings.path().string(), e);
  parseGameOptions(text);
  fmt::print("[settings] {} (first boot {})\n", g_settings.path().string(),
             g_settings.firstBootDone() ? "done" : "not done");
}

// Writes g_settings, logging a failure (the choice still applies this run).
static void saveSettingsFile() {
  std::string err;
  if (!g_settings.save(err))
    fmt::print(stderr, "[settings] not saved: {}\n", err);
}

// The host handles these keys before the bindings (the SDL event loop), so a
// pad button or fast forward bound to one never fires: say so at start-up.
static void warnReservedKeys() {
  struct Reserved {
    SDL_Keycode key;
    const char *use;
  };
  static constexpr Reserved kReserved[] = {
      {SDLK_ESCAPE, "quit"},          {SDLK_F1, "settings (title screen)"},
      {SDLK_F3, "screen filter"},     {SDLK_F4, "scanline strength"},
      {SDLK_F5, "save state; Ctrl: CRT curvature"},
      {SDLK_F6, "state slot; Ctrl: video signal"},
      {SDLK_F7, "load state; Ctrl: scaling"},
      {SDLK_F8, "brightness"},
      {SDLK_F10, "gamma"},
      {SDLK_F11, "full screen"},
  };
  auto use = [](SDL_Keycode k) -> const char * {
    for (const auto &r : kReserved)
      if (r.key == k)
        return r.use;
    return nullptr;
  };
  for (const auto &b : g_bindings.keys())
    if (const char *u = use(b.key))
      fmt::print(stderr,
                 "[input] controls.toml: {} is reserved ({}); its binding to {} is ignored\n",
                 SDL_GetKeyName(b.key), u, ps1::input::padButtonName(b.button));
  if (const char *u = use(g_bindings.fastForwardKey))
    fmt::print(stderr,
               "[input] controls.toml: {} is reserved ({}); fast forward on it is ignored\n",
               SDL_GetKeyName(g_bindings.fastForwardKey), u);
  if (g_bindings.bugReportKey != SDLK_UNKNOWN &&
      g_bindings.bugReportKey == g_bindings.fastForwardKey)
    fmt::print(stderr, "[input] controls.toml: {} saves a bug report; fast forward on it is "
                       "ignored\n",
               SDL_GetKeyName(g_bindings.fastForwardKey));
  if (const char *u = use(g_bindings.bugReportKey))
    fmt::print(stderr,
               "[input] controls.toml: {} is reserved ({}); bug reports on it are ignored\n",
               SDL_GetKeyName(g_bindings.bugReportKey), u);
  for (const auto &b : g_bindings.keys())
    if (b.key == g_bindings.bugReportKey)
      fmt::print(stderr,
                 "[input] controls.toml: {} saves a bug report; its binding to {} is ignored\n",
                 SDL_GetKeyName(b.key), ps1::input::padButtonName(b.button));
}

static void printControllerBindings() {
  fmt::print("[pad] controller layout (by position, SDL names){}:\n",
             g_bindings.nintendoSwap ? ", Nintendo A/B and X/Y swapped" : "");
  for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) {
    const auto button = static_cast<SDL_GameControllerButton>(b);
    const char *name = SDL_GameControllerGetStringForButton(button);
    const uint16_t pad = g_bindings.pad(static_cast<uint8_t>(b));
    if (b == g_bindings.fastForwardButton && pad)
      fmt::print("[pad]   {:<14} -> {} (tap); hold = fast forward\n", name,
                 ps1::input::padButtonName(pad));
    else if (b == g_bindings.fastForwardButton)
      fmt::print("[pad]   {:<14} -> fast forward (held)\n", name);
    else if (pad)
      fmt::print("[pad]   {:<14} -> {}\n", name, ps1::input::padButtonName(pad));
  }
  fmt::print("[pad]   {:<14} -> l2 / r2\n"
             "[pad]   {:<14} -> d-pad\n"
             "[pad]   {:<14} -> l1 / r1 (camera); d-pad in first person\n",
             "triggers", "left stick", "right stick");
  if (!g_bindings.bugReportChord.empty()) {
    std::string chord;
    for (const int b : g_bindings.bugReportChord)
      chord += (chord.empty() ? "" : "+") +
               std::string(SDL_GameControllerGetStringForButton(
                   static_cast<SDL_GameControllerButton>(b)));
    fmt::print("[pad]   {:<14} -> save a bug report (held together)\n", chord);
  }
}

// The presenter's window (Vulkan or OpenGL; there may be no GL context).
static SDL_Window *g_hostWindow = nullptr;
// The second screen (dual-screen handhelds; on PC a second window):
// second_screen_host.h.
static ps1::host::SecondScreen g_secondScreen;
// The Bestiary (COMMAND menu row, second-screen page): bestiary_host.h.
static ps1::host::Bestiary g_bestiary;
// settings.toml [display] dual_screen, then PS1_DUAL_SCREEN. Default: on
// Android, a second display is used when there is one; on PC it is off (the
// debug flag PS1_DUAL_SCREEN=window shows it as a window).
static ps1::ui::DualScreenMode configuredDualScreen() {
#if defined(__ANDROID__)
  auto mode = ps1::ui::DualScreenMode::Auto;
#else
  auto mode = ps1::ui::DualScreenMode::Off;
#endif
  const std::string saved = g_settings.getString("display", "dual_screen", "");
  if (!saved.empty() && !ps1::ui::parseDualScreenMode(saved, mode))
    fmt::print(stderr, "[second-screen] settings.toml dual_screen: expected off, auto or window, "
                       "got '{}'\n", saved);
  if (const char *e = std::getenv("PS1_DUAL_SCREEN"); e && *e) {
    if (!ps1::ui::parseDualScreenMode(e, mode))
      fmt::print(stderr, "[second-screen] PS1_DUAL_SCREEN: expected off, auto or window, got "
                         "'{}'\n", e);
  }
  return mode;
}
// settings.toml [display] hide_minimap (on/off), then PS1_HIDE_MINIMAP=0/1:
// the field minimap is hidden while the second screen is showing (it has the
// map). Off by default.
static std::atomic<bool> g_hideMinimap{false};
static bool configuredHideMinimap() {
  bool on = g_settings.getString("display", "hide_minimap", "off") == "on";
  if (const char *e = std::getenv("PS1_HIDE_MINIMAP"); e && *e)
    on = std::string(e) != "0" && std::string(e) != "off";
  return on;
}

// settings.toml [startup] skip_logos / skip_intro_movie (on/off), then
// PS1_SKIP_LOGOS / PS1_SKIP_INTRO_MOVIE=0/1. Off by default.
//  - logos: flag "skiplogos" (configs/patches.txt) cuts both of TITLE's
//    publisher-logo loops to one black frame each; read as the boot reaches
//    them, so a change shows at the next start.
//  - movie: START is tapped once the intro movie plays while TITLE is
//    resident (the game's own skip), so never the ending's movie; also when
//    the idle title replays it.
static std::atomic<bool> g_skipLogos{false}, g_skipIntroMovie{false};
static bool envOnOff(const char *name, bool fallback) {
  if (const char *e = std::getenv(name); e && *e)
    return std::string(e) != "0" && std::string(e) != "off";
  return fallback;
}
static void applyStartupSkips() {
  g_skipLogos.store(envOnOff("PS1_SKIP_LOGOS",
                             g_settings.getString("startup", "skip_logos", "off") == "on"));
  g_skipIntroMovie.store(envOnOff(
      "PS1_SKIP_INTRO_MOVIE", g_settings.getString("startup", "skip_intro_movie", "off") == "on"));
  recomp_set_flag("skiplogos", g_skipLogos.load());
  fmt::print("[startup] skip logos: {}, skip intro movie: {}\n", g_skipLogos.load() ? "on" : "off",
             g_skipIntroMovie.load() ? "on" : "off");
}

// Full screen (borderless, desktop-sized, on the window's display) or
// windowed (the PS1_WINDOW_SCALE size set at start-up, which SDL restores on
// leaving full screen). The presenters re-fit the picture from the drawable
// size every frame. The cursor hides in full screen (handhelds have no
// mouse). Returns false (and logs) when SDL refuses.
// The window's display scale (1.0 = 100%). SDL2 on Windows (per-monitor DPI
// aware) reports the display's DPI; 96 is 100%.
static double displayScaleOf(SDL_Window *w) {
  float ddpi = 0, hdpi = 0, vdpi = 0;
  const int idx = std::max(0, SDL_GetWindowDisplayIndex(w));
  if (SDL_GetDisplayDPI(idx, &ddpi, &hdpi, &vdpi) == 0 && hdpi > 0)
    return std::clamp(static_cast<double>(hdpi) / 96.0, 1.0, 4.0);
  return 1.0;
}

// Windowed size for the window's current display (see chooseWindowSize);
// `userScale` is PS1_WINDOW_SCALE, `leftThird` the test tools' placement.
static ps1::gpu::WindowSize windowSizeFor(SDL_Window *w, double userScale, bool leftThird,
                                          double *scaleOut = nullptr) {
  const double dpi = displayScaleOf(w);
  if (scaleOut)
    *scaleOut = dpi;
  SDL_Rect usable{};
  int areaW = 0, areaH = 0;
  if (SDL_GetDisplayUsableBounds(std::max(0, SDL_GetWindowDisplayIndex(w)), &usable) == 0 &&
      usable.w > 0 && usable.h > 0) {
    areaW = static_cast<int>(leftThird ? usable.w / 3.0 : 0.9 * usable.w);
    areaH = static_cast<int>(leftThird ? usable.h : 0.9 * usable.h);
  }
  ps1::gpu::WindowSize ws = ps1::gpu::chooseWindowSize(userScale, dpi, areaW, areaH);
  // Widescreen: the same height, as wide as the wide picture's box (both
  // axes shrink together if that doesn't fit).
  if (const int wide = ps1::gpu::wideWidth(); wide > 320) {
    ws.w = ws.w * wide / 320;
    if (areaW > 0 && ws.w > areaW) {
      ws.h = ws.h * areaW / ws.w;
      ws.w = areaW;
    }
  }
  return ws;
}

static double g_windowUserScale = 2.0;
static double g_windowDpiScale = 1.0;
static bool g_windowLeftThird = false;

static bool applyWindowMode(SDL_Window *w, ps1::gpu::WindowMode mode) {
  if (!w)
    return false;
#if defined(__ANDROID__)
  mode = ps1::gpu::WindowMode::Fullscreen; // no windows: the app owns the screen
#endif
  const bool full = mode == ps1::gpu::WindowMode::Fullscreen;
  if (SDL_SetWindowFullscreen(w, full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) != 0) {
    fmt::print(stderr, "[display] {} failed: {}\n", ps1::gpu::windowModeName(mode),
               SDL_GetError());
    return false;
  }
  SDL_ShowCursor(full ? SDL_DISABLE : SDL_ENABLE);
  ps1::gpu::filterSettings().setWindowMode(mode);
  return true;
}

// The window title doubles as the "controller connected" notice: the
// runtime has no on-screen overlay.
static void announceController(SDL_GameController *pad) {
  const char *name = SDL_GameControllerName(pad);
  fmt::print("[Input] GameController: {} ({} layout)\n", name ? name : "?",
             ps1::input::padFamilyName(
                 ps1::input::padFamilyFromSdlType(SDL_GameControllerGetType(pad))));
  printControllerBindings();
  SDL_SetWindowTitle(g_hostWindow,
                     fmt::format("Itinerant Tale - controller: {}",
                                 name ? name : "connected")
                         .c_str());
}

static void printPadBindings() {
  fmt::print("[pad] keyboard layout:\n");
  for (const auto &b : g_bindings.keys())
    fmt::print("[pad]   {:<12} -> {}\n", SDL_GetKeyName(b.key),
               ps1::input::padButtonName(b.button));
  if (g_bindings.fastForwardKey != SDLK_UNKNOWN)
    fmt::print("[pad]   {:<12} -> {}\n", SDL_GetKeyName(g_bindings.fastForwardKey),
               "fast forward (hold)");
  fmt::print("[pad]   {:<12} -> {}\n", "Esc", "quit");
  fmt::print("[pad]   {:<12} -> {}\n", "F7", "scaling: integer, fit");
  fmt::print("[pad]   {:<12} -> {}\n", "F11", "full screen on/off (also Alt+Enter)");
  if (g_bindings.bugReportKey != SDLK_UNKNOWN)
    fmt::print("[pad]   {:<12} -> {}\n", SDL_GetKeyName(g_bindings.bugReportKey),
               "save a bug report");
}

// An address or count from a game TOML: an integer, or a string such as
// "0x8005494C".  Absent is 0; anything else is a config error, not a silent 0.
static uint32_t readConfigU32(const toml::value &table, const char *section,
                              const char *key) {
  if (!table.contains(key))
    return 0;
  const auto &v = toml::find(table, key);
  if (v.is_integer() && v.as_integer() >= 0 && v.as_integer() <= 0xFFFFFFFF)
    return static_cast<uint32_t>(v.as_integer());
  if (v.is_string())
    if (auto n = ps1::parseConfigU32(v.as_string()))
      return *n;
  throw std::runtime_error(fmt::format(
      "[{}] {}: expected a 32-bit integer or a \"0x...\" string", section, key));
}

// Constants
static constexpr uint32_t CPU_CLOCK = 33868800;              // 33.8688 MHz
static constexpr uint32_t CYCLES_PER_FRAME = CPU_CLOCK / 60; // ~564480
static constexpr uint32_t CYCLES_PER_SCANLINE = 3413; // ~3413 cycles per hblank
static constexpr uint32_t SCANLINES_PER_FRAME = 263;  // NTSC
// A PAL disc at 50 Hz (Settings > Motion > PAL 50 Hz, [display] pal_50hz; off
// by default, so PAL discs run at the NTSC 60 Hz). Only ever true on a PAL
// release. VBlanks, the line clock and the CD's per-frame time follow it.
// palRateUpdate() sets it once a VBlank (docs/notes/pal-timing.md).
static std::atomic<bool> g_pal50{false};
static bool g_palDisc = false;   // the running release is PAL
static std::atomic<bool> g_pal50Wanted{false}; // the setting (shown only for PAL discs)
// [timing] pal_ending_words: [address, value] pairs that are all true while
// the ending (credits) module is resident. Its timeline was scaled for 50 Hz in
// the PAL build, in data the "pal60" patches can't reach, so a PAL disc at
// 60 Hz plays the ending at 50 Hz.
static std::vector<std::pair<uint32_t, uint32_t>> g_palEndingWords;
static uint32_t cyclesPerFrame() {
  return g_pal50.load(std::memory_order_relaxed) ? CPU_CLOCK / 50 : CYCLES_PER_FRAME;
}
static int64_t frameUs() { return g_pal50.load(std::memory_order_relaxed) ? 20000 : 16667; }
static uint32_t linesPerFrame() {
  return g_pal50.load(std::memory_order_relaxed) ? 314u : SCANLINES_PER_FRAME;
}
// Once a VBlank on the game thread: the PAL disc's rate, 50 Hz when the player
// chose it or while the ending runs, else 60 Hz. At 60 Hz the "pal60" patches
// (generated/<serial>.toml) put back the USA values of the VBlank-counted
// timers the PAL build scaled by 5/6: the play-time clock and the title's logo
// and movie timings. The flag follows the rate the VBlanks really come at, so
// the play-time clock is right in the 50 Hz ending too.
static void palRateUpdate(const ps1::Memory &mem) {
  if (!g_palDisc)
    return;
  const bool wanted = g_pal50Wanted.load(std::memory_order_relaxed);
  bool ending = !wanted && !g_palEndingWords.empty();
  for (const auto &[addr, value] : g_palEndingWords)
    ending = ending && mem.read32(addr) == value;
  const bool at50 = wanted || ending;
  if (at50 != g_pal50.load(std::memory_order_relaxed)) {
    g_pal50.store(at50, std::memory_order_relaxed);
    fmt::print("[video] PAL disc runs at {} Hz{}\n", at50 ? 50 : 60,
               ending ? " (ending)" : "");
  }
  static int flag = -1;
  if (flag != (at50 ? 0 : 1)) {
    flag = at50 ? 0 : 1;
    recomp_set_flag("pal60", !at50);
  }
}

// SIGTERM/SIGINT raises this so `tools/smoke_test.py` (and `timeout`) can
// stop the runtime gracefully -- giving the main loop a chance to dump VRAM
// before the OS reaps us.
// Stall sampler (PS1_STALL_SAMPLE)
// No gdb/perf here, so a backtrace taken on the game thread names the host
// (interpreter) functions it is stuck in.  A watchdog thread pokes SIGPROF at it and
// prints what the handler captured.
#if PS1_HAVE_POSIX_SIGNALS
static void *g_stallFrames[32];
static int g_stallDepth = 0;
static std::atomic<bool> g_stallCaptured{false};

static void stallSampler(int) {
  g_stallDepth = backtrace(g_stallFrames, 32);
  g_stallCaptured.store(true, std::memory_order_release);
}

#endif
#if defined(_WIN32) && defined(__x86_64__)
// Game thread stack bounds, for the Windows stall sampler.
static std::atomic<ULONG_PTR> g_gameStackLo{0}, g_gameStackHi{0};
#endif
static volatile std::sig_atomic_t g_shutdown_requested = 0;
static void onTerminate(int) { g_shutdown_requested = 1; }

// Follow goolobj->local (an nsentry) for the fields the GOOL render gate
// reads.  Returns 0 when the pointer is not plausible RAM, so a bad entry
// shows up as zeros rather than as a crash.
static uint32_t nsw(ps1::Memory &mem, uint32_t obj, uint32_t off) {
  const uint32_t local = mem.read32(obj + 32);
  if ((local & 0x1FFFFFFFu) >= 0x200000u)
    return 0;
  return mem.read32(local + off);
}
// Is the game in a blocking file load? (see LoadTurboConfig). Called once a
// VBlank on the game thread; switches on after enterFrames loading VBlanks in
// a row and off after releaseFrames idle ones (a load leaves short gaps
// between files). Each switch is logged with the wall time since the last.
static void loadTurboUpdate(const ps1::Memory &mem) {
  const auto &c = g_loadTurboCfg;
  if (!c.busyWord && !c.stateByte)
    return; // at speed 0 it still detects, for the [load-turbo] timings
  bool busy = c.busyWord && mem.read32(c.busyWord) != 0;
  if (!busy && c.stateByte) {
    const uint32_t st = mem.read8(c.stateByte);
    busy = std::find(c.busyStates.begin(), c.busyStates.end(), st) != c.busyStates.end();
  }
  bool interactive = !c.moduleWords.empty();
  for (const auto &[addr, value] : c.moduleWords)
    interactive = interactive && mem.read32(addr) == value;
  // In an interactive module, only while the gate word says "transition":
  // once it clears the player has control again, and the turbo stops at once.
  const bool gateOpen =
      !interactive || std::find(c.gateValues.begin(), c.gateValues.end(),
                                c.gateWord ? mem.read32(c.gateWord) : 0) != c.gateValues.end();
  // Step 3 (zone entry) also counts after the last file: the game still waits
  // out frame-counted VBlanks of black screen with no I/O (~0.5 s at 1x). Steps
  // 1, 2 and 4 are the visible fades and stay at 1x. The extension only holds
  // at most kNoIoCap VBlanks
  // after the last busy one (step 3 also spans the room-entry event script; the
  // event state 0x800F4C34 is 4 there even in New Game, so it can't gate this).
  // PS1_LOAD_TURBO_IO_ONLY=1: only while reading.
  static const bool ioOnly = std::getenv("PS1_LOAD_TURBO_IO_ONLY") != nullptr;
  constexpr uint32_t kNoIoCap = 60;
  const uint32_t vsNow = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  static uint32_t lastBusyVs = 0;
  if (busy && gateOpen)
    lastBusyVs = vsNow;
  const bool step3 = interactive && !ioOnly && c.gateWord && mem.read32(c.gateWord) == 3 &&
                     vsNow - lastBusyVs <= kNoIoCap;
  const bool loading = gateOpen && (busy || step3);
  if (std::getenv("PS1_LOAD_TRACE")) {
    static uint32_t extStart = 0;
    const bool ext = step3 && !busy;
    if (ext && !extStart)
      extStart = vsNow;
    else if (!ext && extStart) {
      fmt::print("[load-trace] step3 no-IO extension: {} VBlanks (vsync {}-{}) ev={} ticks={}\n",
                 vsNow - extStart, extStart, vsNow, mem.read8(0x800F4C34),
                 c.tickWord ? mem.read16(c.tickWord) : 0);
      extStart = 0;
    }
  }
  const auto now = std::chrono::steady_clock::now();
  using std::chrono::duration_cast;
  using std::chrono::milliseconds;
  static const auto t0 = now; // log times, for placing loads in a recording
  // Whole transitions (the gate open in an interactive module), start to end.
  {
    static bool inTransition = false;
    static std::chrono::steady_clock::time_point began;
    const bool t = interactive && gateOpen;
    if (t && !inTransition)
      began = now;
    else if (!t && inTransition)
      fmt::print("[load-turbo] transition t={} ms: {} ms\n",
                 duration_cast<milliseconds>(began - t0).count(),
                 duration_cast<milliseconds>(now - began).count());
    inTransition = t;
  }
  // PS1_LOAD_TRACE=1: every change of the inputs, to tune the predicate.
  static const bool trace = std::getenv("PS1_LOAD_TRACE") != nullptr;
  if (trace && c.busyWord && c.stateByte) {
    static uint64_t prev = ~0ull;
    const uint32_t gate = c.gateWord ? mem.read32(c.gateWord) : 0;
    const uint64_t key = (uint64_t{busy} << 40) | (uint64_t{interactive} << 39) |
                         (uint64_t{mem.read8(c.stateByte)} << 32) | gate |
                         (uint64_t{interactive ? mem.read8(0x800F4C34) : 0u} << 44);
    if (key != prev)
      fmt::print("[load-trace] vsync={} queue=0x{:08X} disk={} battle={} step={} ev={}\n",
                 ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed),
                 mem.read32(c.busyWord), mem.read8(c.stateByte), interactive, gate,
                 interactive ? mem.read8(0x800F4C34) : 0);
    prev = key;
  }
  static int run = 0; // VBlanks in a row that disagree with the current state
  static bool on = false;
  // Wall time of the first and the latest loading VBlank of this load.
  static std::chrono::steady_clock::time_point first, last;
  if (loading) {
    if (!on && run == 0)
      first = now;
    last = now;
  }
  run = (loading == on) ? 0 : run + 1;
  if (run < (on ? c.releaseFrames : c.enterFrames) && !(on && !gateOpen))
    return;
  on = !on;
  run = 0;
  g_loadTurbo.store(on && c.speed > 0.0, std::memory_order_relaxed);
  const uint32_t vs = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  // With `tick_u16` (a counter the sound driver bumps every tick), how fast
  // it ran in wall time while the turbo was on: the music's tempo check.
  static uint16_t tick0 = 0;
  static std::chrono::steady_clock::time_point onAt;
  const uint16_t tick = c.tickWord ? mem.read16(c.tickWord) : 0;
  if (on) {
    tick0 = tick;
    onAt = now;
    fmt::print("[load-turbo] load start at vsync={} t={} ms ({}x)\n", vs,
               duration_cast<milliseconds>(first - t0).count(), c.speed);
  } else {
    const auto ms = duration_cast<milliseconds>(now - onAt).count();
    const uint16_t ticks = static_cast<uint16_t>(tick - tick0);
    fmt::print("[load-turbo] load end at vsync={} t={} ms: {} ms; sound ticks {} in {} ms "
               "({:.0f}/s)\n",
               vs, duration_cast<milliseconds>(last - t0).count(),
               duration_cast<milliseconds>(last - first).count(), ticks, ms,
               ms > 0 ? ticks * 1000.0 / ms : 0.0);
  }
}

// assets/icons beside the executable (a shipped build), or in the working
// directory or a few levels up (a build tree); PS1_ICONS_DIR first.
static std::vector<std::string> iconDirCandidates() {
  std::vector<std::string> dirs;
  if (const char *e = std::getenv("PS1_ICONS_DIR"))
    dirs.push_back(e);
  std::string base;
  if (char *b = SDL_GetBasePath()) {
    base = b;
    SDL_free(b);
  }
  for (const char *up : {"", "../", "../../", "../../../", "../../../../"})
    dirs.push_back(base + up + "assets/icons");
  dirs.push_back("assets/icons");
  return dirs;
}

// --- First Boot menu (runtime/ui/first_boot.h) -----------------------------

static bool g_forceFirstBoot = false; // --first-boot

// The settings the First Boot menu asks about, as the runtime has them now.
static ps1::ui::FirstBootChoices currentChoices() {
  const auto &fs = ps1::gpu::filterSettings();
  ps1::ui::FirstBootChoices c;
  c.windowMode = fs.currentWindowMode();
  c.scaling = fs.currentScaling();
  // A filter counts as chosen only once the player chose one in a menu
  // (settings.toml): the menu offers no default.
  if (g_settings.has("display", "filter"))
    c.filter = fs.current();
  c.signal = fs.currentSignal();
  c.crtCurvature = fs.crtCurvature.load(std::memory_order_relaxed);
  c.crtGlow = fs.crtGlow.load(std::memory_order_relaxed);
  c.aspect = fs.aspectRatio.load(std::memory_order_relaxed);
  c.confirmModern = g_bindings.confirmSwap;
  c.chestModern = g_chestLimits == "modern";
  c.brightness = fs.brightness.load(std::memory_order_relaxed);
  c.gamma = fs.gamma.load(std::memory_order_relaxed);
  c.volumePercent =
      std::clamp(static_cast<int>(std::lround(g_volume.load() * 10.0 / 256.0)) * 10, 0, 100);
  c.language = ps1::ui::strings::language();
  return c;
}

// What the runtime had before the menu opened, where currentChoices() can't
// say it exactly: the filter (no filter counts as chosen until the player
// picks one, but --filter / PS1_FILTER still show until then) and the exact
// volume (the menu steps in tens of percent).
struct ChoicesOrigin {
  ps1::ui::FirstBootChoices initial;
  ps1::gpu::ScreenFilter filter = ps1::gpu::ScreenFilter::None;
  int32_t volume = 128;
};

// Applies `c` to the running host. `moveWindow`: also switch full screen /
// windowed (off in scripted captures, which must not take over the desktop).
static void applyChoices(const ps1::ui::FirstBootChoices &c, const ChoicesOrigin &origin,
                         bool moveWindow) {
  auto &fs = ps1::gpu::filterSettings();
  // Tried once per choice: a failed switch isn't retried every frame.
  static ps1::gpu::WindowMode lastTried = fs.currentWindowMode();
  if (moveWindow && c.windowMode != lastTried && g_hostWindow) {
    lastTried = c.windowMode;
    if (c.windowMode != fs.currentWindowMode() && applyWindowMode(g_hostWindow, c.windowMode))
      fmt::print("[display] {}\n", ps1::gpu::windowModeName(c.windowMode));
  }
  fs.setScaling(c.scaling);
  fs.aspectRatio.store(c.aspect, std::memory_order_relaxed); // applied when First Boot ends
  fs.set(c.filter.value_or(origin.filter));
  fs.setSignal(c.signal);
  fs.crtCurvature.store(c.crtCurvature, std::memory_order_relaxed);
  fs.crtGlow.store(c.crtGlow, std::memory_order_relaxed);
  fs.brightness.store(c.brightness, std::memory_order_relaxed);
  fs.gamma.store(c.gamma, std::memory_order_relaxed);
  g_volume = c.volumePercent == origin.initial.volumePercent
                 ? origin.volume
                 : volumeFromUnit(c.volumePercent / 100.0);
  g_bindings.confirmSwap = c.confirmModern;
  g_chestLimits = c.chestModern ? "modern" : "classic";
  recomp_set_flag("chestmodern", c.chestModern);
  // The language page: every menu's text follows the cursor at once.
  if (c.language != ps1::ui::strings::language() && ps1::ui::strings::setLanguage(c.language))
    fmt::print("[lang] {} from First Boot\n", c.language);
}

// Writes the settings that differ from `before` to settings.toml, in
// controls.toml's keys. Only what the player changed: values that came from
// controls.toml, the command line or PS1_* are never written back.
static void storeChoices(const ps1::ui::FirstBootChoices &c,
                         const ps1::ui::FirstBootChoices &before) {
  auto num = [](float v) { return std::round(static_cast<double>(v) * 10.0) / 10.0; };
  if (c.windowMode != before.windowMode)
    g_settings.set("display", "mode", std::string(ps1::gpu::windowModeName(c.windowMode)));
  if (c.scaling != before.scaling)
    g_settings.set("display", "scaling", std::string(ps1::gpu::scalingName(c.scaling)));
  if (c.filter && (c.filter != before.filter))
    g_settings.set("display", "filter", std::string(ps1::gpu::screenFilterName(*c.filter)));
  if (c.aspect != before.aspect)
    g_settings.set("display", "aspect_ratio",
                   std::string(ps1::gpu::aspectName(static_cast<ps1::gpu::AspectRatio>(c.aspect))));
  if (c.signal != before.signal)
    g_settings.set("display", "signal", std::string(ps1::gpu::videoSignalName(c.signal)));
  if (c.crtCurvature != before.crtCurvature)
    g_settings.set("display", "crt_curvature", num(c.crtCurvature));
  if (c.crtGlow != before.crtGlow)
    g_settings.set("display", "crt_glow", num(c.crtGlow));
  if (c.brightness != before.brightness)
    g_settings.set("display", "brightness", num(c.brightness));
  if (c.gamma != before.gamma)
    g_settings.set("display", "gamma", num(c.gamma));
  if (c.confirmModern != before.confirmModern)
    g_settings.set("menus", "confirm", std::string(c.confirmModern ? "modern" : "original"));
  if (c.chestModern != before.chestModern)
    g_settings.set("game", "storage_chest_limits",
                   std::string(c.chestModern ? "modern" : "classic"));
  if (c.volumePercent != before.volumePercent)
    g_settings.set("audio", "volume", c.volumePercent / 100.0);
  if (c.language != before.language) // the one the disc gave stays "follow the disc"
    g_settings.set("ui", "language", c.language);
}

// A host menu drawn with the toolkit (runtime/ui/menu.h) while nothing else
// runs on the main thread: the First Boot menu before the guest starts, the
// Settings menu with the guest paused on the title screen. Each one supplies
// its logic; runHostMenu() does the input, the icons, the drawing and the
// scripted captures.
struct HostMenu {
  const char *tag = "menu";         // the log prefix: "firstboot", "settings"
  const char *scriptEnv = nullptr;  // PS1_FIRST_BOOT_SCRIPT, PS1_SETTINGS_SCRIPT
  const char *shotsEnv = nullptr;   // where shots go: PS1_FIRST_BOOT_SHOTS, ...
  const char *shotPrefix = "menu";  // unnamed shots: <prefix>_NN.png
  std::function<void(ps1::ui::Action)> handle; // one action (saves, tones, ...)
  std::function<bool()> finished;
  /// The controller-check page: true while pad buttons are being tested
  /// (they light up instead of acting; only Start continues).
  std::function<bool()> capturesButtons;
  /// Each frame: the pad found and the PS1 buttons held now.
  std::function<void(const ps1::ui::ControllerInfo &, uint16_t held)> pad;
  /// The confirm/cancel layout the menu shows now.
  std::function<bool()> confirmModern;
  /// After each frame's actions: apply what the menu shows to the runtime.
  /// `scripted`: a capture (never move the window).
  std::function<void(bool scripted)> apply;
  std::function<ps1::ui::View(const ps1::ui::FirstBootIcons &, const ps1::ui::IconAtlas &,
                              const std::string &family)>
      view;
  /// Draws the whole picture itself, in place of drawView(view()) (the
  /// in-game live preview paints a panel over the paused game).
  std::function<void(ps1::ui::Canvas &, const ps1::ui::FirstBootIcons &,
                     const ps1::ui::IconAtlas &, const std::string &family)>
      draw;
  /// The script itself, in place of `scriptEnv` (the debug menu's Nth
  /// opening takes the Nth part of its variable).
  std::optional<std::string> script;
  /// The menu may write settings.toml: a scripted run needs PS1_SETTINGS.
  bool writesSettings = true;
  /// The canvas width: 320, or the wide picture's (wideMenuW()) for menus
  /// that fill the widescreen picture.
  int canvasW = ps1::ui::kCanvasW;
  /// The Controls screen: while true, a raw key or controller button goes to
  /// rawKey / rawPad (not translated to an Action by the bindings), and the
  /// script's `key:<name>` and `pad:<name>` steps push such a press.
  std::function<bool()> capturesRaw;
  std::function<void(SDL_Keycode)> rawKey;
  std::function<void(int sdlButton, ps1::input::PadFamily)> rawPad;
};

// The device and pad family the open host menu shows icons for (the Controls
// screen draws the pad cells in the family, and starts on the device in use).
static ps1::input::PadFamily g_menuPadFamily = ps1::input::PadFamily::Xbox;
static bool g_menuOnKeyboard = false;

// The prompt-icon atlases, loaded once.
static const ps1::ui::IconAtlas &menuIconAtlas(const char *tag) {
  static ps1::ui::IconAtlas atlas;
  static bool tried = false;
  if (!tried) {
    tried = true;
    std::string err = "no assets/icons directory found";
    bool loaded = false;
    for (const auto &d : iconDirCandidates())
      if (std::filesystem::exists(d + "/icons.toml")) {
        loaded = atlas.load(d, err);
        break;
      }
    if (!loaded)
      fmt::print(stderr, "[{}] button icons unavailable: {}\n", tag, err);
  }
  return atlas;
}

// Runs `menu` until it is finished (true) or the window is closed (false).
//
// `scriptEnv` drives it without a person, for captures: comma-separated up,
// down, left, right, confirm, back, l1, r1, helpup, helpdown, wait, shot[:name] (the window's
// picture, through the filter, as <shotsEnv dir>/<name>.png at 640x480) and
// quit; one step every few frames. A scripted menu never switches the window
// to full screen, and needs PS1_SETTINGS (a scratch settings file).
// Black frame insertion / Classic Framerate in the host menus (defined
// after PacedPresenting): before a menu frame, true when it is paced (the
// refresh was waited for and planned); `hostV` is the menu's 60 Hz clock,
// standing in for the guest's VBlank (the game is paused): paced, it
// advances by the 60 Hz slots the display went through, so it stays locked
// to the refreshes.
static bool menuPaceBefore(ps1::gpu::Presenter &r, uint32_t &hostV);
static void menuPaceAfter(ps1::gpu::Presenter &r, uint32_t hostV);
// The open host menu's 60 Hz clock (the Motion page's preview moves by it).
static uint32_t g_menuClock = 0;

// The Settings menu's canvas width (and its Controls and Texture packs
// screens'): the wide picture's in widescreen, so the menu fills the same
// screen the game's wide picture does instead of sitting pillarboxed in it;
// 320 at 4:3. The aspect is a start-up setting, so this holds for the run.
static int wideMenuW() {
  return ps1::gpu::widescreenOn() ? ps1::gpu::wideWidth() : ps1::ui::kCanvasW;
}

static bool runHostMenu(ps1::gpu::Presenter &renderer,
                        std::vector<SDL_GameController *> &gamepads, HostMenu &menu) {
  using ps1::ui::Action;
  const ps1::ui::IconAtlas &atlas = menuIconAtlas(menu.tag);

  // Fast forward drops out for as long as a host menu is open (and resumes,
  // if its input is still held, once the last one closes).
  struct MenuOpen {
    const char *tag;
    MenuOpen(const char *t) : tag(t) {
      const bool wasOn = fastForwardActive();
      if (g_ffGate.menuOpened() && wasOn)
        fmt::print(stderr, "[{}] fast forward off while the menu is open\n", tag);
      // The ">>" glyph is set by the main loop, which a menu holds up: clear it
      // here or the menu would draw the last picture's.
      if (ps1::gpu::osd().fastForward.exchange(false, std::memory_order_relaxed))
        fmt::print(stderr, "[{}] fast forward glyph hidden\n", tag);
    }
    ~MenuOpen() {
      g_ffGate.menuClosed();
      ps1::gpu::osd().fastForward.store(fastForwardActive(), std::memory_order_relaxed);
      if (!g_ffGate.menuOpen() && g_fastForwardScript.load(std::memory_order_relaxed))
        fmt::print(stderr, "[{}] menu closed: a scripted fast forward is held again\n", tag);
    }
  } menuOpen(menu.tag);
  g_fastForwardHeld.store(false, std::memory_order_relaxed);

  // The script (captures).
  std::vector<std::string> script;
  const char *scriptText = menu.scriptEnv ? std::getenv(menu.scriptEnv) : nullptr;
  if (menu.script)
    scriptText = menu.script->c_str();
  if (const char *s = scriptText; s && *s) {
    std::string t = s;
    for (size_t p = 0; p <= t.size();) {
      const size_t q = std::min(t.find(',', p), t.size());
      if (q > p)
        script.push_back(t.substr(p, q - p));
      p = q + 1;
    }
  }
  // A capture must not write the player's own settings: only with
  // PS1_SETTINGS naming a file of its own.
  if (!script.empty() && menu.writesSettings &&
      !(std::getenv("PS1_SETTINGS") && *std::getenv("PS1_SETTINGS"))) {
    fmt::print(stderr, "[{}] {} needs PS1_SETTINGS (a scratch file); script ignored\n", menu.tag,
               menu.scriptEnv);
    script.clear();
  }
  const bool scripted = !script.empty();
  const char *shotEnv = menu.shotsEnv ? std::getenv(menu.shotsEnv) : nullptr;
  const std::string shotDir = shotEnv && *shotEnv ? shotEnv : ".";

  menu.apply(scripted);

  ps1::input::ActiveDeviceTracker device(g_bindings.prompts, initialPromptDevice(!gamepads.empty()));
  if (!gamepads.empty())
    device.onPadButton(
        ps1::input::padFamilyFromSdlType(SDL_GameControllerGetType(gamepads.front())), 0);
  else
    touchPrompts(device, 0);
  auto familyOf = [](SDL_JoystickID which) {
    SDL_GameController *c = SDL_GameControllerFromInstanceID(which);
    return ps1::input::padFamilyFromSdlType(c ? SDL_GameControllerGetType(c)
                                              : SDL_CONTROLLER_TYPE_UNKNOWN);
  };
  const std::string promptsEnv = std::getenv("PS1_PROMPTS") ? std::getenv("PS1_PROMPTS") : "";

  // Held directions repeat (the d-pad, the stick, the arrow keys' own
  // repeat aside): after 350 ms, every 90 ms.
  Action heldDir = Action::None;
  uint64_t heldNextMs = 0;
  int stickX = 0, stickY = 0; // -1, 0, +1 past half tilt
  // The right stick scrolls the help text a line at a time (held: after
  // 350 ms, every 120 ms); a finger swipe or the mouse wheel does too.
  int rstickY = 0;
  uint64_t rstickNextMs = 0;
  float swipeLines = 0; // a finger's travel not yet turned into lines
  bool triggerL = false, triggerR = false;
  uint32_t touchPrev = hostTouchButtons(); // held as the menu opened: no press
  uint16_t heldMask = 0; // PS1 buttons held (keyboard, pad): the controller check
  uint16_t scriptHeld = 0;
  auto capturing = [&] { return menu.capturesButtons && menu.capturesButtons(); };

  ps1::ui::Canvas canvas(menu.canvasW);
  size_t scriptPos = 0;
  int frame = 0, shotNo = 0;
  uint32_t hostV = 0; // the menu's 60 Hz clock
  bool live = true;
  while (live && !menu.finished()) {
    if (g_shutdown_requested) { // SIGTERM (a timed run ending): as a closed window
      live = false;
      break;
    }
    const uint64_t now = SDL_GetTicks64();
    const bool modernNow = menu.confirmModern();
    std::vector<Action> actions;
    auto press = [&](Action a) {
      if (a != Action::None)
        actions.push_back(a);
    };
    auto hold = [&](Action a) {
      if (a == heldDir)
        return;
      heldDir = a;
      heldNextMs = now + 350;
      press(a);
    };
    auto isDir = [](Action a) {
      return a == Action::Up || a == Action::Down || a == Action::Left || a == Action::Right;
    };
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      switch (ev.type) {
      case SDL_QUIT: live = false; break;
      case SDL_KEYDOWN: {
        const SDL_Keycode k = ev.key.keysym.sym;
        if (menu.capturesRaw && menu.capturesRaw()) { // the Controls screen awaits a key
          if (k != SDLK_AC_BACK)
            device.onKeyPress(now);
          if (!ev.key.repeat)
            menu.rawKey(k);
          break;
        }
        if (k == SDLK_AC_BACK) { // Android's Back (gesture or button): not a keyboard
          if (!ev.key.repeat)
            press(Action::Back);
          break;
        }
        device.onKeyPress(now);
        if (g_bindings.fastForwardKey != SDLK_UNKNOWN && k == g_bindings.fastForwardKey) {
          if (!ev.key.repeat) // no fast forward in a menu, and it is no menu button either
            fmt::print(stderr, "[{}] fast forward ignored (key {})\n", menu.tag, SDL_GetKeyName(k));
          break;
        }
        heldMask |= g_bindings.key(k);
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
          if (!ev.key.repeat && !(ev.key.keysym.mod & KMOD_ALT))
            press(Action::Confirm);
          break;
        }
        if (k == SDLK_ESCAPE) {
          if (!ev.key.repeat)
            press(Action::Back);
          break;
        }
        if (k == SDLK_DELETE) { // fixed: the Controls screen's clear (no binding can take it)
          if (!ev.key.repeat)
            press(Action::Clear);
          break;
        }
        Action a = k == SDLK_UP ? Action::Up : k == SDLK_DOWN ? Action::Down
                 : k == SDLK_LEFT ? Action::Left : k == SDLK_RIGHT ? Action::Right
                 : k == SDLK_PAGEUP ? Action::PrevPage : k == SDLK_PAGEDOWN ? Action::NextPage
                 : ps1::ui::actionForButton(g_bindings.key(k), modernNow);
        if (!ev.key.repeat || isDir(a)) // the OS repeats arrows
          press(a);
        break;
      }
      case SDL_KEYUP:
        heldMask &= static_cast<uint16_t>(~g_bindings.key(ev.key.keysym.sym));
        break;
      case SDL_CONTROLLERBUTTONDOWN: {
        const auto fam = familyOf(ev.cbutton.which);
        device.onPadButton(fam, now);
        if (menu.capturesRaw && menu.capturesRaw()) { // the Controls screen awaits a button
          menu.rawPad(ev.cbutton.button, fam);
          break;
        }
        const uint16_t psBtn = g_bindings.pad(ev.cbutton.button, fam);
        if (!psBtn && g_bindings.isFastForwardButton(ev.cbutton.button, fam)) {
          fmt::print(stderr, "[{}] fast forward ignored (pad {})\n", menu.tag,
                     SDL_GameControllerGetStringForButton(
                         static_cast<SDL_GameControllerButton>(ev.cbutton.button)));
          break; // (one shared with a game button acts as that button, a tap)
        }
        heldMask |= psBtn;
        if (capturing()) { // the controller check: buttons light, Start continues
          if (psBtn == ps1::input::BTN_START)
            press(Action::Confirm);
          break;
        }
        // Square clears a binding on the Controls screen (and does nothing elsewhere).
        const Action a = psBtn == ps1::input::BTN_SQUARE && std::string_view(menu.tag) == "controls"
                             ? Action::Clear
                             : ps1::ui::actionForButton(psBtn, modernNow);
        if (isDir(a))
          hold(a);
        else
          press(a);
        break;
      }
      case SDL_CONTROLLERBUTTONUP: {
        heldMask &= static_cast<uint16_t>(
            ~g_bindings.pad(ev.cbutton.button, familyOf(ev.cbutton.which)));
        const Action a = ps1::ui::actionForButton(
            g_bindings.pad(ev.cbutton.button, familyOf(ev.cbutton.which)), modernNow);
        if (a == heldDir)
          heldDir = Action::None;
        break;
      }
      case SDL_CONTROLLERAXISMOTION: {
        device.onPadAxis(familyOf(ev.caxis.which), ev.caxis.value, now);
        const int v = ev.caxis.value > 16384 ? 1 : ev.caxis.value < -16384 ? -1 : 0;
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ||
            ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
          const uint16_t bit = ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT
                                   ? ps1::input::BTN_L2 : ps1::input::BTN_R2;
          heldMask = static_cast<uint16_t>(ev.caxis.value > 8000 ? (heldMask | bit) : (heldMask & ~bit));
        }
        if (capturing())
          break; // the controller check: the sticks and triggers do nothing here
        // The triggers are axes in SDL: L2/R2 flip a preview's still, once
        // per pull past the bindings' trigger threshold.
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ||
            ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
          const bool left = ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT;
          bool &held = left ? triggerL : triggerR;
          const bool pulled = ev.caxis.value > 8000;
          if (pulled && !held)
            press(left ? Action::PrevStill : Action::NextStill);
          held = pulled;
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX && v != stickX) {
          stickX = v;
          if (v)
            hold(v < 0 ? Action::Left : Action::Right);
          else if (heldDir == Action::Left || heldDir == Action::Right)
            heldDir = Action::None;
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY && v != stickY) {
          stickY = v;
          if (v)
            hold(v < 0 ? Action::Up : Action::Down);
          else if (heldDir == Action::Up || heldDir == Action::Down)
            heldDir = Action::None;
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_RIGHTY && v != rstickY) {
          rstickY = v;
          if (v) {
            press(v < 0 ? Action::HelpUp : Action::HelpDown);
            rstickNextMs = now + 350;
          }
        }
        break;
      }
      case SDL_MOUSEWHEEL:
        if (ev.wheel.y)
          press(ev.wheel.y > 0 ? Action::HelpUp : Action::HelpDown);
        break;
      case SDL_FINGERMOTION: {
        // A drag scrolls the help as a page does: up shows what comes next.
        // One line per 1/24 of the window's height (a line of the 240-line
        // picture, at its ten-pixel pitch).
        swipeLines += -ev.tfinger.dy * 24.0f;
        while (swipeLines >= 1.0f) {
          press(Action::HelpDown);
          swipeLines -= 1.0f;
        }
        while (swipeLines <= -1.0f) {
          press(Action::HelpUp);
          swipeLines += 1.0f;
        }
        break;
      }
      case SDL_FINGERUP:
        swipeLines = 0;
        break;
      case SDL_CONTROLLERDEVICEADDED: {
        const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(ev.cdevice.which);
        if (SDL_GameControllerFromInstanceID(id))
          break;
        if (SDL_GameController *pad = SDL_GameControllerOpen(ev.cdevice.which)) {
          gamepads.push_back(pad);
          announceController(pad);
        }
        break;
      }
      case SDL_CONTROLLERDEVICEREMOVED: {
        auto it = std::find_if(gamepads.begin(), gamepads.end(), [&](SDL_GameController *c) {
          return SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)) == ev.cdevice.which;
        });
        if (it != gamepads.end()) {
          SDL_GameControllerClose(*it);
          gamepads.erase(it);
        }
        if (gamepads.empty()) {
          device.onAllPadsRemoved(now);
          touchPrompts(device, now);
        }
        heldDir = Action::None;
        break;
      }
      default: break;
      }
    }
    // The touch buttons (Android), as a gamepad's: a press acts, a held
    // direction repeats.
    if (const uint32_t t = hostTouchButtons(); t != touchPrev) {
      for (uint32_t bit = 1; bit <= 0x8000u; bit <<= 1) {
        if (!((t ^ touchPrev) & bit))
          continue;
        const Action a = bit == ps1::input::BTN_L2   ? Action::PrevStill
                         : bit == ps1::input::BTN_R2 ? Action::NextStill
                         : ps1::ui::actionForButton(static_cast<uint16_t>(bit), modernNow);
        if (t & bit) {
          if (isDir(a))
            hold(a);
          else
            press(a);
        } else if (a == heldDir) {
          heldDir = Action::None;
        }
      }
      touchPrev = t;
    }
    if (heldDir != Action::None && now >= heldNextMs) {
      press(heldDir);
      heldNextMs = now + 90;
    }
    if (rstickY && now >= rstickNextMs) {
      press(rstickY < 0 ? Action::HelpUp : Action::HelpDown);
      rstickNextMs = now + 120;
    }
#if defined(__ANDROID__)
    // A swipe over the touch buttons' overlay (on no button): it takes every
    // touch, so it hands the travel over itself.
    swipeLines += ps1::platform::takeTouchSwipe() * 24.0f;
    while (swipeLines >= 1.0f) {
      press(Action::HelpDown);
      swipeLines -= 1.0f;
    }
    while (swipeLines <= -1.0f) {
      press(Action::HelpUp);
      swipeLines += 1.0f;
    }
#endif

    // One script step every 4 frames (a few for the presenter to show it).
    if (scripted && scriptPos < script.size() && frame % 4 == 3) {
      const std::string step = script[scriptPos++];
      const std::string verb = step.substr(0, step.find(':'));
      if (verb == "up") press(Action::Up);
      else if (verb == "down") press(Action::Down);
      else if (verb == "left") press(Action::Left);
      else if (verb == "right") press(Action::Right);
      else if (verb == "confirm") press(Action::Confirm);
      else if (verb == "back") press(Action::Back);
      else if (verb == "clear") press(Action::Clear);
      else if (verb == "l1") press(Action::PrevPage);
      else if (verb == "r1") press(Action::NextPage);
      else if (verb == "l2") press(Action::PrevStill);
      else if (verb == "helpup") press(Action::HelpUp);
      else if (verb == "helpdown") press(Action::HelpDown);
      else if (verb == "r2") press(Action::NextStill);
      else if (verb == "quit") live = false;
      else if (verb == "key" || verb == "pad") {
        // key:<SDL key name> / pad:<SDL controller button>: a real press (and
        // release) pushed into the event queue, so it takes the same route as
        // one by hand (the Controls screen's capture; simulated: no device).
        const std::string name = step.find(':') != std::string::npos ? step.substr(step.find(':') + 1) : "";
        SDL_Event pe{};
        if (verb == "key") {
          const SDL_Keycode k = SDL_GetKeyFromName(name.c_str());
          if (k == SDLK_UNKNOWN) {
            fmt::print(stderr, "[{}] unknown key '{}'\n", menu.tag, name);
          } else {
            pe.type = SDL_KEYDOWN;
            pe.key.state = SDL_PRESSED;
            pe.key.keysym.sym = k;
            pe.key.keysym.scancode = SDL_GetScancodeFromKey(k);
            SDL_PushEvent(&pe);
            pe.type = SDL_KEYUP;
            pe.key.state = SDL_RELEASED;
            SDL_PushEvent(&pe);
          }
        } else {
          const auto b = SDL_GameControllerGetButtonFromString(name.c_str());
          if (b == SDL_CONTROLLER_BUTTON_INVALID) {
            fmt::print(stderr, "[{}] unknown controller button '{}'\n", menu.tag, name);
          } else {
            pe.type = SDL_CONTROLLERBUTTONDOWN;
            pe.cbutton.which = -1; // no real pad
            pe.cbutton.button = static_cast<Uint8>(b);
            pe.cbutton.state = SDL_PRESSED;
            SDL_PushEvent(&pe);
            pe.type = SDL_CONTROLLERBUTTONUP;
            pe.cbutton.state = SDL_RELEASED;
            SDL_PushEvent(&pe);
          }
        }
      }
      else if (verb == "hold") { // hold:cross+l1 (the controller check); hold: lets go
        scriptHeld = 0;
        const std::string names = step.find(':') != std::string::npos ? step.substr(step.find(':') + 1) : "";
        static const std::pair<const char *, uint16_t> kNames[] = {
            {"select", ps1::input::BTN_SELECT}, {"l3", ps1::input::BTN_L3}, {"r3", ps1::input::BTN_R3},
            {"start", ps1::input::BTN_START}, {"up", ps1::input::BTN_UP}, {"right", ps1::input::BTN_RIGHT},
            {"down", ps1::input::BTN_DOWN}, {"left", ps1::input::BTN_LEFT}, {"l2", ps1::input::BTN_L2},
            {"r2", ps1::input::BTN_R2}, {"l1", ps1::input::BTN_L1}, {"r1", ps1::input::BTN_R1},
            {"triangle", ps1::input::BTN_TRIANGLE}, {"circle", ps1::input::BTN_CIRCLE},
            {"cross", ps1::input::BTN_CROSS}, {"square", ps1::input::BTN_SQUARE}};
        for (size_t q = 0; q < names.size();) {
          const size_t e = std::min(names.find('+', q), names.size());
          for (const auto &[n, b] : kNames)
            if (names.substr(q, e - q) == n)
              scriptHeld |= b;
          q = e + 1;
        }
      } else if (verb == "shot") {
        const std::string name = step.find(':') != std::string::npos
                                     ? step.substr(step.find(':') + 1)
                                     : fmt::format("{}_{:02}", menu.shotPrefix, shotNo);
        ++shotNo;
        std::vector<std::vector<uint8_t>> images;
        if (renderer.capture({ps1::gpu::filterSettings().params()}, 640, 480, images) &&
            !images.empty() && !images[0].empty()) {
          const auto png = ps1::debug::encodePng(images[0].data(), 640, 480);
          std::filesystem::create_directories(shotDir);
          std::ofstream(std::filesystem::path(shotDir) / (name + ".png"), std::ios::binary)
              .write(reinterpret_cast<const char *>(png.data()),
                     static_cast<std::streamsize>(png.size()));
          fmt::print("[{}] shot {}\n", menu.tag, name);
        } else {
          fmt::print(stderr, "[{}] shot {} failed\n", menu.tag, name);
        }
      } else if (verb != "wait") {
        fmt::print(stderr, "[{}] unknown script step '{}'\n", menu.tag, step);
      }
    }

    for (const Action a : actions)
      menu.handle(a);
    menu.apply(scripted);

    // The icons: the device used last, in the family the prompts setting
    // picks (as the in-game prompts do).
    bool keyboard = device.device() == ps1::input::PromptDevice::Keyboard ||
                    promptsEnv == "keyboard";
    auto padFamily = device.padFamily();
    for (auto f : {ps1::input::PadFamily::Generic, ps1::input::PadFamily::Xbox,
                   ps1::input::PadFamily::PlayStation, ps1::input::PadFamily::Nintendo}) {
      if (g_bindings.promptStyle == ps1::input::iconFamily(f))
        padFamily = f;
      if (promptsEnv == ps1::input::iconFamily(f)) { // PS1_PROMPTS fixes one set
        padFamily = f;
        keyboard = false;
      }
    }
    if (g_bindings.promptStyle == "game") // the game's own icons are PlayStation ones
      padFamily = ps1::input::PadFamily::PlayStation;
    const std::string family = keyboard ? "keyboard" : ps1::input::iconFamily(padFamily);
    g_menuPadFamily = padFamily;
    g_menuOnKeyboard = keyboard;
    auto iconFor = [&](uint16_t button) {
      return ps1::input::promptIconName(g_bindings, button, keyboard, padFamily);
    };
    ps1::ui::FirstBootIcons icons;
    const bool modern = menu.confirmModern();
    icons.confirm = iconFor(ps1::ui::confirmButton(modern));
    icons.back = iconFor(ps1::ui::backButton(modern));
    icons.left = keyboard ? "key_left" : "dpad_left";
    icons.right = keyboard ? "key_right" : "dpad_right";
    icons.cross = iconFor(ps1::input::BTN_CROSS);
    icons.circle = iconFor(ps1::input::BTN_CIRCLE);
    icons.pageL = iconFor(ps1::input::BTN_L1);
    icons.pageR = iconFor(ps1::input::BTN_R1);
    icons.stillL = iconFor(ps1::input::BTN_L2);
    icons.stillR = iconFor(ps1::input::BTN_R2);
    for (const uint16_t b : {ps1::input::BTN_UP, ps1::input::BTN_DOWN, ps1::input::BTN_LEFT,
                             ps1::input::BTN_RIGHT, ps1::input::BTN_TRIANGLE, ps1::input::BTN_CIRCLE,
                             ps1::input::BTN_CROSS, ps1::input::BTN_SQUARE, ps1::input::BTN_L1,
                             ps1::input::BTN_R1, ps1::input::BTN_L2, ps1::input::BTN_R2,
                             ps1::input::BTN_L3, ps1::input::BTN_R3, ps1::input::BTN_START,
                             ps1::input::BTN_SELECT})
      icons.pad.emplace_back(b, iconFor(b));
    if (keyboard) { // Enter and Esc always work, and every keyboard has them
      icons.confirm = "key_enter";
      icons.back = "key_esc";
    }
    if (menu.pad) {
      ps1::ui::ControllerInfo info;
      if (!gamepads.empty()) {
        info.present = true;
        const char *n = SDL_GameControllerName(gamepads.front());
        info.name = n && *n ? n : "?";
        // The family the prompts show for it (Xbox for a pad SDL can't place).
        info.family = ps1::input::iconFamily(
            ps1::input::padFamilyFromSdlType(SDL_GameControllerGetType(gamepads.front())));
      }
      menu.pad(info, static_cast<uint16_t>(heldMask | scriptHeld));
    }

    // Paced (black frame insertion, Classic Framerate: they apply live from
    // the Settings menu), once per display refresh with the menu's own
    // 60 Hz clock as the picture clock; otherwise about 60 frames a second,
    // one clock tick each. Drawn after the wait, by the clock of the
    // refresh it is shown at.
    const bool pacedNow = menuPaceBefore(renderer, hostV);
    if (!pacedNow)
      ++hostV;
    g_menuClock = hostV;
    if (menu.draw)
      menu.draw(canvas, icons, atlas, family);
    else {
      ps1::ui::View v = menu.view(icons, atlas, family);
      v.width = canvas.w;
      ps1::ui::drawView(canvas, v, atlas, family);
    }
    ps1::gpu::hostScreen().show(canvas.rgb, static_cast<uint32_t>(canvas.w),
                                static_cast<uint32_t>(canvas.h));
    renderer.renderFrame();
    if (pacedNow)
      menuPaceAfter(renderer, hostV);
    ++frame;
    if (!pacedNow)
      SDL_Delay(16);
  }
  ps1::gpu::hostScreen().hide();
  return menu.finished();
}

// The First Boot previews' game stills (runtime/ui/first_boot_stills.h),
// from the player's disc: read from the cache in game_assets/first_boot/
// (never shipped, ignored by git) or rendered from the disc and cached.
// Empty without a readable disc: the menu shows its own procedural scene.
// PS1_STILLS_ROOM=ZONEnnn:MAPnnn picks another room (measuring; not cached).
static std::string g_firstBootDisc; // the image the guest will mount

// The language of the port's own text (assets/lang/<code>.toml, strings.h).
// PS1_LANG=fr or settings.toml [ui] language = "fr" wins; otherwise the disc's
// language (the release the serial names: FR and DE discs show French and
// German, the US and EU discs English); English when that has no table (yet).
// "auto" or an empty value in either place means "follow the disc". Called
// before First Boot, again when its game-files page takes a disc, and when the
// Settings Language row changes.
static std::string g_discLanguage = "en"; // what "follow the disc" gives (Settings shows it)
static std::string g_discLanguageOf;      // the image g_discLanguage was read from
static std::string g_discLanguageDisc;    // the disc's own language, even one with no table ("ja")
static void chooseLanguage(const std::string &discPath) {
  std::string want;
  const char *how = "";
  if (const char *e = std::getenv("PS1_LANG"); e && *e) {
    want = e;
    how = "PS1_LANG";
  } else if (const std::string s = g_settings.getString("ui", "language", ""); !s.empty()) {
    want = s;
    how = "settings.toml [ui] language";
  }
  if (want == "auto")
    want.clear();
  // The disc's language, read once per image (the Settings row names it even
  // when an override is set).
  if (discPath != g_discLanguageOf) {
    g_discLanguageOf = discPath;
    std::string disc;
    std::error_code ec;
    if (!discPath.empty() && std::filesystem::is_regular_file(discPath, ec)) {
      try {
        std::string err;
        if (auto img = ps1::cdrom::DiscImage::open(discPath, &err)) {
          const auto id = ps1::cdrom::identify(*img);
          if (id.filesystem && !id.serial.empty())
            disc = ps1::release::languageOf(id.serial);
        }
      } catch (const std::exception &) {
      }
    }
    const auto known = ps1::ui::strings::languages();
    g_discLanguage = std::find(known.begin(), known.end(), disc) != known.end() ? disc : "en";
    g_discLanguageDisc = disc;
  }
  if (want.empty() && !g_discLanguageDisc.empty()) {
    want = g_discLanguageDisc;
    how = "the disc";
  }
  if (want.empty())
    want = "en";
  if (!ps1::ui::strings::setLanguage(want)) {
    if (*how)
      fmt::print("[lang] no text for '{}' ({}); English\n", want, how);
    ps1::ui::strings::setLanguage("en");
    return;
  }
  fmt::print("[lang] {}{}{}\n", ps1::ui::strings::language(), *how ? " from " : "", how);
}
static std::vector<ps1::ui::Still> firstBootStills(const std::string &discPath) {
  std::vector<ps1::ui::Still> stills;
  std::error_code ec;
  if (discPath.empty() || !std::filesystem::is_regular_file(discPath, ec))
    return stills;
  const char *roomEnv = std::getenv("PS1_STILLS_ROOM");
  const std::string room = roomEnv ? roomEnv : "";
  // The cache key: the renderer's version and the image's name, size and
  // modification time.
  const uint64_t size = std::filesystem::file_size(discPath, ec);
  const auto mtime = std::filesystem::last_write_time(discPath, ec).time_since_epoch().count();
  uint64_t key = 0xCBF29CE484222325ull ^ ps1::ui::kStillsVersion;
  for (char ch : std::filesystem::path(discPath).filename().string() + std::to_string(size) +
                     ":" + std::to_string(static_cast<long long>(mtime)))
    key = (key ^ static_cast<uint8_t>(ch)) * 0x100000001B3ull;
  const auto cache = std::filesystem::path("game_assets") / "first_boot" / "stills.bin";
  if (room.empty() && ps1::ui::loadStills(cache, key, stills)) {
    fmt::print("[firstboot] {} game stills from {}\n", stills.size(), cache.string());
    return stills;
  }
  // A second GPU would truncate a GPU recording (PS1_GPU_RECORD).
  if (const char *rec = std::getenv("PS1_GPU_RECORD"); rec && *rec)
    return stills;
  const uint64_t t0 = SDL_GetTicks64();
  ps1::cdrom::VirtualFs disc;
  if (!disc.loadDisc(discPath))
    return stills;
  std::string log;
  try {
    stills = ps1::ui::renderFirstBootStills(
        [&](const std::string &file) { return disc.readFile(file); }, log, room);
  } catch (const std::exception &e) { // a bad image: the procedural scene
    fmt::print(stderr, "[firstboot] stills failed: {}\n", e.what());
    return {};
  }
  for (size_t p = 0, q; p < log.size(); p = q + 1) {
    q = log.find('\n', p);
    if (q == std::string::npos)
      q = log.size();
    if (q > p)
      fmt::print("[firstboot] stills: {}\n", log.substr(p, q - p));
  }
  fmt::print("[firstboot] rendered {} game stills in {} ms\n", stills.size(),
             SDL_GetTicks64() - t0);
  if (room.empty() && !stills.empty() && !ps1::ui::saveStills(cache, key, stills))
    fmt::print(stderr, "[firstboot] can't write {}\n", cache.string());
  return stills;
}

// The known-good dumps ([disc] known_dumps in the game config), for the
// game-files page's check; nullopt without a table.
static std::optional<ps1::cdrom::DumpDb> loadDumpDb(const std::string &configPath) {
  if (configPath.empty())
    return std::nullopt;
  std::string dbPath;
  try {
    auto cfg = toml::parse(configPath);
    if (cfg.contains("disc"))
      dbPath = toml::find_or<std::string>(toml::find(cfg, "disc"), "known_dumps", "");
  } catch (const std::exception &) {
  }
  if (dbPath.empty())
    return std::nullopt;
  dbPath = fromInstall(dbPath);
  std::string err;
  auto db = ps1::cdrom::DumpDb::load(dbPath, &err);
  if (!db)
    fmt::print(stderr, "[disc] can't read the known-dump table: {}\n", err);
  return db;
}
static std::optional<ps1::cdrom::DumpDb> g_gameFilesDb;
// Warn on the game-files page about an image already known to be a bad dump
// ([disc] verify = false and PS1_DISC_VERIFY=0 turn it off).
static bool g_discVerifyOnChoose = true;

// Why the game-files page is up, and where its browser starts.
struct GameFilesNeed {
  std::string message;
  std::filesystem::path startDir;
};

// The window's HWND for the native file dialog (null elsewhere).
static void *nativeWindowHandle() {
#ifdef _WIN32
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (g_hostWindow && SDL_GetWindowWMInfo(g_hostWindow, &info))
    return info.info.win.window;
#endif
  return nullptr;
}

// Shows the First Boot menu until it is finished (true) or the window is
// closed or Quit chosen (false). Runs on the main thread, before the guest
// starts or with it paused, drawing through gpu::hostScreen() and the
// presenter. PS1_FIRST_BOOT_SCRIPT (with --first-boot) drives it for
// captures, shots in PS1_FIRST_BOOT_SHOTS (runHostMenu).
//
// `files`: the game files are missing or wrong, so the game-files page comes
// first (runtime/ui/game_files_page.h); the image chosen there is saved as
// settings.toml [disc] path and becomes g_firstBootDisc. `firstBoot`: then
// the setup pages (false: only the game-files page, then into the game).
static bool runFirstBoot(ps1::gpu::Presenter &renderer,
                         std::vector<SDL_GameController *> &gamepads,
                         const GameFilesNeed *files = nullptr, bool firstBoot = true,
                         bool midGame = false) {
  fmt::print("[firstboot] showing the First Boot menu ({})\n", g_settings.path().string());
  const ps1::ui::FirstBootChoices initial = currentChoices();
  ps1::ui::FirstBootMenu fb(initial);
  if (midGame) // the wide buffers are set at start-up: Settings' own note
    fb.setActiveAspect(static_cast<int>(ps1::gpu::widescreen()));
  std::vector<ps1::ui::Still> stills;
  if (!files) {
    stills = firstBootStills(g_firstBootDisc);
    fb.setStills(&stills);
  }
  ps1::ui::FirstBootChoices saved = initial;
  ChoicesOrigin origin;
  origin.initial = initial;
  origin.filter = ps1::gpu::filterSettings().current();
  origin.volume = g_volume.load();

  std::optional<ps1::ui::GameFilesPage> page;
  if (files) {
    ps1::ui::GameFilesPage::Hooks hooks;
    hooks.check = [](const std::filesystem::path &p) {
      fmt::print("[disc] checking {}\n", p.string());
      auto check = ps1::cdrom::checkGameFiles(p, g_gameFilesDb ? &*g_gameFilesDb : nullptr);
      // A readable image of the right game: the dump check, if this file was
      // hashed before (game_assets/disc_verify.txt). A bad dump is a warning
      // the player can go on past. A new image is not hashed here: that reads
      // the whole disc (18 s on an Odin 2 Portal: a black screen after the
      // Android file picker). The background check hashes it once the game
      // has mounted it, and shows the same warning in game.
      if (check.ok && g_gameFilesDb && !g_gameFilesDb->dumps.empty() && check.message.empty() &&
          g_discVerifyOnChoose) {
        ps1::cdrom::VerifyOptions options;
        options.cachedOnly = true;
        const auto r = ps1::cdrom::verifyImageNow(
            p, *g_gameFilesDb, std::filesystem::path("game_assets") / "disc_verify.txt", options);
        if (r) {
          fmt::print("[disc] dump check: {}\n", r->summary);
          if (r->verdict == ps1::cdrom::Verdict::BadDump)
            check.message = ps1::ui::tr("game_files.check.bad_dump",
                                        {{"name", p.filename().string()},
                                         {"game", g_gameFilesDb->game}});
        }
      }
      return check;
    };
#ifdef _WIN32
    hooks.drives = ps1::ui::systemDrives;
#endif
    hooks.dialog = ps1::ui::nativeFileDialogAvailable();
    if (g_gameFilesDb && !g_gameFilesDb->game.empty())
      hooks.game = g_gameFilesDb->game;
    page.emplace(std::move(hooks), files->startDir, files->message);
  }
  // The language page comes first, even before the game-files page.
  auto onFilesPage = [&] {
    return page && !page->accepted() &&
           !(firstBoot && fb.page() == ps1::ui::FirstBootMenu::Page::Language);
  };
  const uint32_t openedMs = SDL_GetTicks();
  bool scriptedMenu = false;

  HostMenu menu;
  menu.tag = "firstboot";
  menu.scriptEnv = "PS1_FIRST_BOOT_SCRIPT";
  menu.shotsEnv = "PS1_FIRST_BOOT_SHOTS";
  menu.shotPrefix = "first_boot";
  menu.handle = [&](ps1::ui::Action a) {
    if (onFilesPage()) {
      page->handle(a);
      if (page->takeDialogRequest()) {
        if (scriptedMenu)
          fmt::print("[firstboot] file dialog skipped in a scripted run\n");
        else if (auto p = ps1::ui::openNativeFileDialog(nativeWindowHandle(), page->dir()))
          page->choose(*p);
      }
      if (!page->accepted())
        return; // a failed check's reason stays on the page
      g_firstBootDisc = page->acceptedPath();
      fmt::print("[disc] game files: {}{}{}\n", g_firstBootDisc,
                 page->message().empty() ? "" : " -- ", page->message());
      g_settings.set("disc", "path", g_firstBootDisc);
      saveSettingsFile();
      chooseLanguage(g_firstBootDisc);
      if (firstBoot) { // the setup pages, their previews from this disc
        stills = firstBootStills(g_firstBootDisc);
        fb.setStills(&stills);
      }
      return;
    }
    fb.handle(a);
    if (fb.takeSaveRequest()) {
      storeChoices(fb.chosen(), saved);
      saved = fb.chosen();
      saveSettingsFile();
    }
  };
  menu.finished = [&] {
    if (page && page->quit())
      return true;
    if (onFilesPage())
      return false;
    return !firstBoot || fb.finished();
  };
  menu.confirmModern = [&] { return fb.chosen().confirmModern; };
  menu.apply = [&](bool scripted) {
    scriptedMenu = scripted;
    fb.setClock(static_cast<uint32_t>((SDL_GetTicks() - openedMs) * 60ull / 1000));
    applyChoices(fb.live(), origin, !scripted);
  };
  menu.view = [&](const ps1::ui::FirstBootIcons &icons, const ps1::ui::IconAtlas &atlas,
                  const std::string &family) {
    if (onFilesPage())
      return page->view(icons);
    return fb.view(icons, &atlas, family);
  };
  const bool ran = runHostMenu(renderer, gamepads, menu);
  if (page && page->quit()) {
    fmt::print("[firstboot] quit on the game-files page\n");
    return false;
  }
  if (!ran) {
    fmt::print("[firstboot] closed before the end; it shows again next time\n");
    return false;
  }
  if (!firstBoot)
    return true; // only the game files were needed
  storeChoices(fb.chosen(), saved);
  g_settings.setFirstBootDone(true);
  saveSettingsFile();
  fmt::print("[firstboot] done: settings saved to {}\n", g_settings.path().string());
  return true;
}

// Sleeps until `t` to within ~0.1 ms: Windows' high-resolution waitable
// timer (not bound to the process timer resolution), elsewhere sleep_until.
static void preciseSleepUntil(std::chrono::steady_clock::time_point t) {
#if defined(_WIN32)
  static thread_local HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* ..._HIGH_RESOLUTION */,
                             TIMER_ALL_ACCESS);
  const auto now = std::chrono::steady_clock::now();
  if (t <= now)
    return;
  if (timer) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t - now).count() / 100);
    if (due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, INFINITE);
      return;
    }
  }
#endif
  std::this_thread::sleep_until(t);
}

// --- Display-paced presentation (runtime/gpu/frame_pacing.h) ---------------
//
// The main loop's side of black frame insertion and Classic Framerate: reads
// the settings and the display, switches the presenter between paced (one
// present per display refresh) and unpaced, plans each refresh, locks the
// guest's VBlanks to the display's 60 Hz periods, and keeps the numbers:
//   - every 10 s while paced, a "[pace]" line (RAM log): refreshes, lit,
//     black, new pictures, missed refreshes, how many 60 Hz periods each
//     picture held;
//   - PS1_PRESENT_LOG=<file>: one line per presented refresh (wake-up ns,
//     present-done ns, refresh index, refreshes elapsed, lit, new picture,
//     guest VBlank, beam sub-frame), appended in blocks every 10 s (a test
//     tool, opt-in);
//   - PS1_LATENCY=1: the latency probe, paced or not: guest VBlank (pad
//     latch and display snapshot) -> photon, per new picture, summarised
//     every 10 s. Paced, the photon is the refresh after the present (FIFO,
//     one frame queued); unpaced, the present call's return (a lower bound).
// Off/off leaves everything as before: no pacing, no lock.
class PacedPresenting {
public:
  PacedPresenting() {
    const char *lat = std::getenv("PS1_LATENCY");
    latency_ = lat && *lat && std::strcmp(lat, "0") != 0;
    ps1::gpu::pacingShared().latency.store(latency_, std::memory_order_relaxed);
    const char *vrr = std::getenv("PS1_VRR");
    forceVrr_ = vrr && *vrr && std::strcmp(vrr, "0") != 0;
    // PS1_FRAME_CAP_UNCLAMPED=1: a test hook, the cap is not clamped to the display.
    if (const char *u = std::getenv("PS1_FRAME_CAP_UNCLAMPED"))
      capUnclamped_ = *u && std::strcmp(u, "0") != 0;
    if (const char *p = std::getenv("PS1_PRESENT_LOG"))
      logPath_ = p;
    if (const char *e = std::getenv("PS1_LATE_POLL"); e && *e)
      g_latePoll = std::string(e) != "0" && std::string(e) != "false" && std::string(e) != "off";
    if (const char *e = std::getenv("PS1_LATE_POLL_LEAD_US"); e && *e)
      g_latePollLeadNs = std::clamp<int64_t>(std::atoll(e), 200, 8000) * 1000;
    latePoll_ = g_latePoll;
    fmt::print("[input] late poll: {} (lead {} us)\n", latePoll_ ? "on" : "off",
               g_latePollLeadNs / 1000);
  }

  // Late input polling (runtime/input/late_poll.h): called at the top of the
  // host loop, before the SDL event drain. Paced, it sleeps until just before
  // the next predicted guest VBlank (the pad latch), so the drain brings in
  // what arrived while the loop waited. Unpaced the loop already drains every
  // millisecond; nothing to gain, nothing done.
  void latePollWait(ps1::gpu::Presenter &r) {
    if (!latePoll_)
      return;
    if (!latePollChecked_) { // only a presenter that acquires at the refresh
      latePollChecked_ = true;
      if (std::strcmp(r.name(), "Vulkan") != 0) {
        latePoll_ = false;
        fmt::print("[input] late poll: unsupported on {}\n", r.name());
        return;
      }
    }
    if (!r.paced() || fastForwardActive() || wakeNs_ == 0 ||
        !ps1::input::latePollAllowed(
            ps1::gpu::pacingShared().lock.load(std::memory_order_relaxed), currentSpeed(), true))
      return;
    const int64_t now = ps1::gpu::steadyNowNs();
    const uint32_t v = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
    const int64_t wait = ps1::input::latePollWaitNs(
        now, ps1::gpu::vblankTime(v),
        ps1::gpu::pacingShared().slotPeriodNs.load(std::memory_order_relaxed), g_latePollLeadNs,
        clock_.periodNs(), wakeNs_ + clock_.periodNs() - kLatePollMarginNs);
    if (wait > 0)
      preciseSleepUntil(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(now + wait)));
  }
  ~PacedPresenting() { flushLog(); }

  // Settings and display -> paced or not, for this frame.
  bool update(ps1::gpu::Presenter &r, bool lockstep) {
    namespace g = ps1::gpu;
    auto &fs = g::filterSettings();
    auto &ps = g::pacingShared();
    g::PacingOptions o;
    o.bfi = static_cast<g::BfiMode>(std::clamp(fs.bfi.load(std::memory_order_relaxed), 0, 2));
    o.classic = fs.classicFramerate.load(std::memory_order_relaxed);
    o.boost = fs.bfiBoost.load(std::memory_order_relaxed);
    const uint64_t nowMs = SDL_GetTicks64();
    if (r.window() && (queriedMs_ == 0 || nowMs - queriedMs_ >= 1000)) {
      queriedMs_ = nowMs;
      SDL_DisplayMode m{};
      const int idx = SDL_GetWindowDisplayIndex(r.window());
      if (idx >= 0 && SDL_GetCurrentDisplayMode(idx, &m) == 0)
        sdlHz_ = g::refreshFromSdl(m.refresh_rate);
      ps.refreshMilliHz.store(static_cast<int>(std::lround(sdlHz_ * 1000.0)),
                              std::memory_order_relaxed);
    }
    const int k = g::refreshMultiple(sdlHz_);
    const bool vrr = vrr_ || forceVrr_;
    ps.multiple.store(k, std::memory_order_relaxed);
    ps.vrr.store(vrr, std::memory_order_relaxed);
    const bool want = g::wantsPacing(o) && k > 0 && !vrr && !lockstep && r.window();
    if (k != lastK_) {
      // Another display (or mode): the refresh clock starts afresh, and a
      // variable-refresh verdict is tested again.
      lastK_ = k;
      vrr_ = false;
      clock_.reset(static_cast<int64_t>(1e9 / (sdlHz_ > 0 ? sdlHz_ : 60.0)));
      resetStats();
      started_ = false;
    }
    if (want != r.paced()) {
      r.setPaced(want);
      clock_.reset(static_cast<int64_t>(1e9 / (sdlHz_ > 0 ? sdlHz_ : 60.0)));
      fmt::print("[pace] display-paced presentation {} ({:.2f} Hz, {} per 60 Hz; bfi {}, "
                 "classic framerate {})\n",
                 want ? "on" : "off", sdlHz_, k, g::bfiModeName(o.bfi),
                 o.classic ? "on" : "off");
      resetStats();
      started_ = false;
    }
    cadence_.configure(o, want ? k : 0, want && g::bfiUsable(o.bfi, k, o.classic, vrr));
    ps.lock.store(want, std::memory_order_relaxed);
    // The frame-rate cap limits the unpaced path only (BFI / Classic
    // Framerate hold the display's rate), clamped to a known display refresh.
    const int cap = g::snapFrameCap(fs.frameCap.load(std::memory_order_relaxed));
    const double eff = (want || lockstep) ? 0.0 : g::effectiveFrameCap(cap, capUnclamped_ ? 0.0 : sdlHz_);
    if (eff != limiter_.capHz()) {
      limiter_.configure(eff);
      uPresents_ = uGuest_ = uWaited_ = 0;
      uStartNs_ = 0;
      fmt::print("[framecap] cap {} (display {:.2f} Hz, {})\n",
                 cap == 0 ? std::string("display") : fmt::format("{} Hz", cap), sdlHz_,
                 want ? "ignored: paced by BFI / Classic Framerate"
                      : (eff > 0 ? fmt::format("limit {:.0f} Hz", eff) : std::string("no limit")));
    }
    return want;
  }

  // Paced: wait for the refresh, then plan it.
  // `hostV`: a host menu's own 60 Hz clock in place of the guest's VBlank
  // (the game is paused; nothing to wait for), advanced here by the 60 Hz
  // slots this refresh moves into.
  void beforeRender(ps1::gpu::Presenter &r, ps1::gpu::GPU &gpu, uint32_t *hostV = nullptr) {
    namespace g = ps1::gpu;
    int64_t t = r.awaitRefresh();
    if (t == 0) {
      // Nothing to wait on (a minimised window): keep to the refresh grid
      // by the clock instead of spinning.
      const auto due = std::chrono::steady_clock::time_point(
          std::chrono::nanoseconds(wakeNs_ + clock_.periodNs()));
      preciseSleepUntil(due);
      t = g::steadyNowNs();
    }
    uint32_t el = clock_.tick(t);
    if (el == 0)
      el = 1;
    if (pendingPhoton_) { // the picture presented last refresh is on screen now
      pendingPhoton_ = false;
      noteLatency(t - pendingVBlankNs_);
    }
    if (hostV) {
      const uint64_t k = static_cast<uint64_t>(std::max(cadence_.k(), 1));
      *hostV += started_ ? static_cast<uint32_t>((plan_.refresh + el) / k - plan_.refresh / k)
                         : 1u;
    }
    uint32_t v = hostV ? *hostV : ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
    // A 60 Hz period starts: its guest VBlank is locked to come just before
    // (the pump), but a wake-up can come early behind a compositor. Not in
    // yet: wait for it, up to 4 ms, rather than show the last period's
    // picture again.
    const uint64_t nextRefresh = started_ ? plan_.refresh + el : 0;
    if (started_ && nextRefresh % static_cast<uint64_t>(std::max(cadence_.k(), 1)) == 0 &&
        v == slotV_ && g::pacingShared().lock.load(std::memory_order_relaxed) &&
        !fastForwardActive() && !hostV) {
      const int64_t until = g::steadyNowNs() + 4'000'000;
      while (v == slotV_ && g::steadyNowNs() < until) {
        std::this_thread::yield();
        v = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
      }
    }
    if (nextRefresh % static_cast<uint64_t>(std::max(cadence_.k(), 1)) == 0)
      slotV_ = v;
    started_ = true;
    const bool flipped = flippedAt(v, gpu);
    const g::RefreshPlan plan = cadence_.next(el, v, flipped);
    // How long before this refresh the newest guest VBlank came (the phase
    // lock aims at 5 ms), at each 60 Hz period's first refresh.
    vbAgeNs_ = 0;
    if (const int64_t vt = g::vblankTime(v);
        vt && plan.refresh % static_cast<uint64_t>(std::max(cadence_.k(), 1)) == 0) {
      vbAgeNs_ = t - vt;
      ageSum_ += static_cast<double>(vbAgeNs_) / 1e6;
      ageMax_ = std::max(ageMax_, static_cast<double>(vbAgeNs_) / 1e6);
      ++ageN_;
    }
    const int k = std::max(cadence_.k(), 1);
    auto &ps = g::pacingShared();
    ps.slotStartNs.store(clock_.phaseNs() - static_cast<int64_t>(plan.refresh % k) *
                                                clock_.periodNs(),
                         std::memory_order_relaxed);
    ps.slotPeriodNs.store(clock_.periodNs() * k, std::memory_order_relaxed);
    if (!vrr_ && !forceVrr_ && clock_.unsteadyFraction() > 0.25) {
      vrr_ = true; // FIFO wake-ups off the refresh grid: a variable refresh
      fmt::print("[pace] the display's refresh is not steady ({:.0f}% of wake-ups off the "
                 "grid): treated as variable refresh, pacing off\n",
                 clock_.unsteadyFraction() * 100.0);
    }
    r.setPlan(plan);
    plan_ = plan;
    wakeNs_ = t;
    elapsed_ = el;
  }

  // Frame-rate cap, unpaced: wait until a present is due (the newest guest
  // frame is shown then). True when it waited, so the caller re-reads the
  // guest's VBlank. Costs nothing at cap off.
  bool limitUnpaced() {
    if (limiter_.capHz() <= 0)
      return false;
    bool waited = false;
    // Loop: an early timer wake must not turn into a second present.
    while (!limiter_.admit(ps1::gpu::steadyNowNs())) {
      preciseSleepUntil(std::chrono::steady_clock::time_point(
          std::chrono::nanoseconds(limiter_.dueNs())));
      waited = true;
    }
    if (waited)
      ++uWaited_;
    return waited;
  }

  // Classic Framerate, unpaced: true to keep the picture on screen (no
  // present) for this new guest VBlank.
  bool holdUnpaced(uint32_t v, uint32_t presented, ps1::gpu::GPU &gpu) {
    if (!cadence_.options().classic || v == presented)
      return false;
    const bool flipped = flippedAt(v, gpu);
    return !cadence_.next(v - presented, v, flipped).newPicture;
  }

  void afterRender(ps1::gpu::Presenter &r, uint32_t vblank) {
    const int64_t done = ps1::gpu::steadyNowNs();
    if (r.paced()) {
      ++refreshes_;
      missed_ += elapsed_ - 1;
      (plan_.lit ? lit_ : black_)++;
      if (plan_.newPicture) {
        ++pictures_;
        if (lastPictureSlot_ != UINT64_MAX) {
          const uint64_t held = plan_.slot - lastPictureSlot_;
          ++heldHist_[std::min<uint64_t>(held, 4)];
        }
        lastPictureSlot_ = plan_.slot;
        if (latency_) {
          pendingPhoton_ = true;
          pendingVBlankNs_ = ps1::gpu::vblankTime(plan_.vblank);
          if (!pendingVBlankNs_)
            pendingPhoton_ = false;
        }
      }
      if (!logPath_.empty())
        log_.push_back({wakeNs_, done, plan_.refresh, elapsed_, plan_.lit, plan_.newPicture,
                        plan_.vblank, plan_.beam ? plan_.beamPhase : -1, vbAgeNs_});
    } else if (limiter_.capHz() > 0) {
      // The cap's numbers: presents against the guest's VBlanks.
      if (uStartNs_ == 0) {
        uStartNs_ = done;
        uLastV_ = vblank;
      } else {
        ++uPresents_;
        uGuest_ += vblank - uLastV_;
        uLastV_ = vblank;
        if (done - uStartNs_ >= 10'000'000'000LL) {
          const double s = static_cast<double>(done - uStartNs_) / 1e9;
          fmt::print("[framecap] 10 s: cap {:.0f} Hz, {} presents ({:.1f} Hz measured), guest {} "
                     "VBlanks ({:.1f} Hz), waited {}\n",
                     limiter_.capHz(), uPresents_, uPresents_ / s, uGuest_, uGuest_ / s, uWaited_);
          uStartNs_ = done;
          uPresents_ = uGuest_ = uWaited_ = 0;
        }
      }
    }
    if (!r.paced() && latency_ && vblank != lastLatencyV_) {
      lastLatencyV_ = vblank;
      if (const int64_t vt = ps1::gpu::vblankTime(vblank))
        noteLatency(done - vt);
    }
    if (statsStartNs_ == 0)
      statsStartNs_ = done;
    if (done - statsStartNs_ >= 10'000'000'000LL) {
      report(r);
      statsStartNs_ = done;
    }
  }

private:
  struct Rec {
    int64_t wake, done;
    uint64_t refresh;
    uint32_t elapsed;
    bool lit, fresh;
    uint32_t vblank;
    int beam;
    int64_t vbAge; // wake - newest guest VBlank (a period's first refresh; else 0)
  };

  // The game moved its display start (showed a new picture) since the last
  // VBlank looked at.
  bool flippedAt(uint32_t v, ps1::gpu::GPU &gpu) {
    if (v == lastV_)
      return false;
    lastV_ = v;
    const auto ds = gpu.displayStateSnapshot();
    const bool f = ds.x0 != lastX_ || ds.y0 != lastY_;
    lastX_ = ds.x0;
    lastY_ = ds.y0;
    return f;
  }

  void noteLatency(int64_t ns) {
    if (ns > 0 && ns < 500'000'000)
      lat_.push_back(static_cast<double>(ns) / 1e6);
  }

  void resetStats() {
    refreshes_ = lit_ = black_ = pictures_ = missed_ = 0;
    ageSum_ = ageMax_ = 0;
    ageN_ = 0;
    for (auto &h : heldHist_)
      h = 0;
    lastPictureSlot_ = UINT64_MAX;
    pendingPhoton_ = false;
  }

  void report(ps1::gpu::Presenter &r) {
    if (r.paced()) {
      fmt::print("[pace] 10 s: {} refreshes ({:.3f} Hz measured, k {}), lit {}, black {}, "
                 "new pictures {}, missed refreshes {} (total {}), pictures held 1/2/3/4+ "
                 "periods: {}/{}/{}/{}, classic realigns {}; guest VBlank {:.2f} ms before the "
                 "period (max {:.2f})\n",
                 refreshes_, 1e9 / static_cast<double>(clock_.periodNs()), cadence_.k(), lit_,
                 black_, pictures_, missed_, clock_.misses(), heldHist_[1], heldHist_[2],
                 heldHist_[3], heldHist_[4], cadence_.realigns(), ageN_ ? ageSum_ / ageN_ : 0.0,
                 ageMax_);
      resetStats();
    }
    if (latency_ && !lat_.empty()) {
      std::sort(lat_.begin(), lat_.end());
      double sum = 0;
      for (double d : lat_)
        sum += d;
      fmt::print("[latency] {}: VBlank (pad latch + snapshot) -> {} over {} pictures: avg "
                 "{:.2f} ms, p50 {:.2f}, p95 {:.2f}, max {:.2f}\n",
                 r.paced() ? "paced" : "unpaced",
                 r.paced() ? "photon (next refresh)" : "present call returned", lat_.size(),
                 sum / lat_.size(), lat_[lat_.size() / 2], lat_[lat_.size() * 95 / 100],
                 lat_.back());
      lat_.clear();
    }
    if (latency_) {
      auto in = g_pollProbe.take();
      if (!in.empty()) {
        auto stat = [&](auto get, double &avg, double &p50, double &p95, double &mx) {
          std::vector<double> v;
          for (const auto &x : in)
            v.push_back(get(x));
          std::sort(v.begin(), v.end());
          double sum = 0;
          for (double d : v)
            sum += d;
          avg = sum / v.size();
          p50 = v[v.size() / 2];
          p95 = v[v.size() * 95 / 100];
          mx = v.back();
        };
        double a1, b1, c1, d1, a2, b2, c2, d2, a3, b3, c3, d3;
        stat([](const auto &x) { return x.drainToLatchMs; }, a1, b1, c1, d1);
        stat([](const auto &x) { return x.expectedMs; }, a2, b2, c2, d2);
        stat([](const auto &x) { return x.worstMs; }, a3, b3, c3, d3);
        fmt::print("[latency] input (late poll {}, {}): over {} pad latches: last event drain -> "
                   "latch avg {:.2f} ms, p50 {:.2f}, p95 {:.2f}, max {:.2f}; expected press -> "
                   "pad read delay avg {:.2f}, p50 {:.2f}, p95 {:.2f}, max {:.2f}; worst-case "
                   "delay avg {:.2f}, p95 {:.2f}\n",
                   latePoll_ ? "on" : "off", r.paced() ? "paced" : "unpaced", in.size(), a1, b1,
                   c1, d1, a2, b2, c2, d2, a3, c3);
      }
    }
    flushLog();
  }

  void flushLog() {
    if (logPath_.empty() || log_.empty())
      return;
    if (std::FILE *f = std::fopen(logPath_.c_str(), logStarted_ ? "a" : "w")) {
      if (!logStarted_)
        std::fprintf(f, "# wake_ns done_ns refresh elapsed lit new vblank beam_phase vblank_age_ns\n");
      logStarted_ = true;
      for (const Rec &x : log_)
        std::fprintf(f, "%lld %lld %llu %u %d %d %u %d %lld\n", static_cast<long long>(x.wake),
                     static_cast<long long>(x.done), static_cast<unsigned long long>(x.refresh),
                     x.elapsed, x.lit ? 1 : 0, x.fresh ? 1 : 0, x.vblank, x.beam,
                     static_cast<long long>(x.vbAge));
      std::fclose(f);
    }
    log_.clear();
  }

  ps1::gpu::Cadence cadence_;
  ps1::gpu::FrameLimiter limiter_;
  bool capUnclamped_ = false;
  uint64_t uPresents_ = 0, uGuest_ = 0, uWaited_ = 0;
  int64_t uStartNs_ = 0;
  uint32_t uLastV_ = 0;
  ps1::gpu::RefreshClock clock_;
  ps1::gpu::RefreshPlan plan_;
  double sdlHz_ = 60.0;
  uint64_t queriedMs_ = 0;
  bool vrr_ = false, forceVrr_ = false, latency_ = false, latePoll_ = false;
  bool latePollChecked_ = false;
  static constexpr int64_t kLatePollMarginNs = 2'000'000; // the wait ends this long before a refresh
  int64_t wakeNs_ = 0;
  uint32_t elapsed_ = 1;
  uint32_t lastV_ = 0, lastX_ = 0xFFFFFFFF, lastY_ = 0xFFFFFFFF, lastLatencyV_ = 0;
  bool pendingPhoton_ = false;
  int64_t pendingVBlankNs_ = 0;
  uint64_t refreshes_ = 0, lit_ = 0, black_ = 0, pictures_ = 0, missed_ = 0;
  uint64_t heldHist_[5] = {};
  uint64_t lastPictureSlot_ = UINT64_MAX;
  int64_t statsStartNs_ = 0;
  bool started_ = false;  // a refresh was planned since pacing began
  int lastK_ = -1;        // the display's refreshes per 60 Hz, as last seen
  uint32_t slotV_ = 0;    // the newest guest VBlank at the last period's start
  int64_t vbAgeNs_ = 0;
  double ageSum_ = 0, ageMax_ = 0;
  uint64_t ageN_ = 0;
  std::vector<double> lat_;
  std::string logPath_;
  std::vector<Rec> log_;
  bool logStarted_ = false;
};

// --- Settings menu (runtime/ui/settings_menu.h) ----------------------------

static ps1::gpu::GPU *g_gpu = nullptr; // for the colour settings (set in main)
static PacedPresenting *g_paced = nullptr; // main's, once it exists (host menus)

static bool menuPaceBefore(ps1::gpu::Presenter &r, uint32_t &hostV) {
  if (!g_paced || !g_gpu || !g_paced->update(r, false))
    return false;
  g_paced->beforeRender(r, *g_gpu, &hostV);
  return true;
}

static void menuPaceAfter(ps1::gpu::Presenter &r, uint32_t hostV) {
  if (g_paced)
    g_paced->afterRender(r, hostV);
}

// The settings the Settings menu shows, as the runtime has them now.
static ps1::ui::PortSettings currentPortSettings() {
  const auto &fs = ps1::gpu::filterSettings();
  ps1::ui::PortSettings s;
  s.windowMode = fs.currentWindowMode();
  s.scaling = fs.currentScaling();
  s.filter = fs.current();
  s.scanlineStrength = fs.scanlineStrength.load(std::memory_order_relaxed);
  s.signal = fs.currentSignal();
  s.crtCurvature = fs.crtCurvature.load(std::memory_order_relaxed);
  s.crtGlow = fs.crtGlow.load(std::memory_order_relaxed);
  s.overscan = fs.overscan.load(std::memory_order_relaxed);
  s.dualScreen = static_cast<int>(g_secondScreen.mode());
  s.hideMinimap = g_hideMinimap.load(std::memory_order_relaxed);
  s.brightness = fs.brightness.load(std::memory_order_relaxed);
  s.gamma = fs.gamma.load(std::memory_order_relaxed);
  s.dithering = fs.currentDitherStyle();
  s.geometryClean = fs.preciseGeometry.load(std::memory_order_relaxed);
  s.textureFilter = fs.textureFilter.load(std::memory_order_relaxed);
  s.internalRes = fs.internalRes.load(std::memory_order_relaxed);
  s.downsample = fs.downsample.load(std::memory_order_relaxed);
  s.gpuRenderer = fs.gpuRenderer.load(std::memory_order_relaxed);
  s.aspectRatio = fs.aspectRatio.load(std::memory_order_relaxed);
  s.cutscene43 = fs.cutscene43.load(std::memory_order_relaxed);
  s.texturePacks = ps1::gpu::texrep::makePackList(
      g_settings.getString("display", "texture_pack_order", ""),
      ps1::gpu::texrep::joinPacks(ps1::gpu::texrep::controller().packs()), "",
      ps1::gpu::texrep::Controller::listPacks(), true);
  s.classicFramerate = fs.classicFramerate.load(std::memory_order_relaxed);
  s.pal50 = g_pal50Wanted.load(std::memory_order_relaxed);
  s.bfi = fs.bfi.load(std::memory_order_relaxed);
  s.bfiBoost = fs.bfiBoost.load(std::memory_order_relaxed);
  s.frameCap = fs.frameCap.load(std::memory_order_relaxed);
  s.volumePercent =
      std::clamp(static_cast<int>(std::lround(g_volume.load() * 10.0 / 256.0)) * 10, 0, 100);
  s.fastForwardMute = g_fastForwardMute.load(std::memory_order_relaxed);
  s.promptsFollow = g_promptMode.load(std::memory_order_relaxed);
  for (int i = 0; i < 5; ++i)
    if (g_bindings.promptStyle == kIconStyles[i])
      s.promptIcons = i;
  // The game's own sound mode and vibration flag (readable on the USA title).
  {
    bool mono = false, vib = true;
    if (vs_title_game_flags(&mono, &vib)) {
      s.monoSound = mono;
      s.vibration = vib;
    }
  }
  if (g_rumbleState)
    s.rumbleStrength = g_rumbleState->strength();
  s.confirmModern = g_confirmModern.load(std::memory_order_relaxed);
  s.chestInstant = g_storageChest == "instant";
  s.chestModern = g_chestLimits == "modern";
  s.saveList = g_saveList == "list";
  s.listPaging = g_listPaging;
  s.forestMap = g_forestMap == "modern";
  s.holdMenuForMap = g_holdMapLive.load(std::memory_order_relaxed);
  s.holdMenuForMapMs = static_cast<int>(g_holdMapMsLive.load(std::memory_order_relaxed));
  // The nearest of the menu's speeds.
  s.fastForwardSpeed = ps1::input::snapFastForwardSpeed(g_ffSpeed);
  s.touchControls = g_touchEnabled;
  s.touchOpacity = g_touchOpacity;
  s.language = g_settings.getString("ui", "language", "");
  if (s.language == "auto")
    s.language.clear();
  s.skipLogos = g_skipLogos.load(std::memory_order_relaxed);
  s.skipIntroMovie = g_skipIntroMovie.load(std::memory_order_relaxed);
  return s;
}

// A save's Modern second chest half beside a card file (src/psyq/vs_chest.cpp:
// <card>.chest-<key>).
static std::filesystem::path g_cardDir = "memcards";
static bool chestHalf2Saved() {
  std::error_code ec;
  for (const auto &e : std::filesystem::directory_iterator(g_cardDir, ec)) {
    const std::string n = e.path().filename().string();
    if (n.find(".mcd.chest-") != std::string::npos && n.find(".tmp") == std::string::npos)
      return true;
  }
  return false;
}

// Applies each setting that differs from `was` to the running host and
// writes it to settings.toml (controls.toml's keys), logging it.
static void applyPortSettings(const ps1::ui::PortSettings &s, const ps1::ui::PortSettings &was,
                              bool moveWindow) {
  auto &fs = ps1::gpu::filterSettings();
  auto num = [](float v) { return std::round(static_cast<double>(v) * 10.0) / 10.0; };
  auto put = [](const char *section, const char *key, ps1::SettingsFile::Value v) {
    std::string shown = std::visit(
        [](const auto &x) -> std::string {
          using T = std::decay_t<decltype(x)>;
          if constexpr (std::is_same_v<T, bool>)
            return x ? "true" : "false";
          else if constexpr (std::is_same_v<T, std::string>)
            return "\"" + x + "\"";
          else
            return fmt::format("{}", x);
        },
        v);
    g_settings.set(section, key, std::move(v));
    fmt::print("[settings] {}.{} = {}\n", section, key, shown);
  };
  if (s.windowMode != was.windowMode) {
    bool ok = true;
    if (moveWindow && g_hostWindow) {
      ok = applyWindowMode(g_hostWindow, s.windowMode);
      if (ok)
        fmt::print("[display] {}\n", ps1::gpu::windowModeName(s.windowMode));
      else
        fmt::print(stderr, "[display] switching to {} failed; not saved\n",
                   ps1::gpu::windowModeName(s.windowMode));
    } else {
      fs.setWindowMode(s.windowMode); // captures: remembered, the window stays
    }
    if (ok)
      put("display", "mode", std::string(ps1::gpu::windowModeName(s.windowMode)));
  }
  if (s.scaling != was.scaling) {
    fs.setScaling(s.scaling);
    put("display", "scaling", std::string(ps1::gpu::scalingName(s.scaling)));
  }
  if (s.filter != was.filter) {
    fs.set(s.filter);
    put("display", "filter", std::string(ps1::gpu::screenFilterName(s.filter)));
  }
  if (s.scanlineStrength != was.scanlineStrength) {
    fs.scanlineStrength.store(s.scanlineStrength, std::memory_order_relaxed);
    put("display", "scanline_strength", num(s.scanlineStrength));
  }
  if (s.signal != was.signal) {
    fs.setSignal(s.signal);
    put("display", "signal", std::string(ps1::gpu::videoSignalName(s.signal)));
  }
  if (s.crtCurvature != was.crtCurvature) {
    fs.crtCurvature.store(s.crtCurvature, std::memory_order_relaxed);
    put("display", "crt_curvature", num(s.crtCurvature));
  }
  if (s.crtGlow != was.crtGlow) {
    fs.crtGlow.store(s.crtGlow, std::memory_order_relaxed);
    put("display", "crt_glow", num(s.crtGlow));
  }
  if (s.overscan != was.overscan) {
    fs.overscan.store(s.overscan, std::memory_order_relaxed);
    put("display", "overscan", std::string(s.overscan ? "on" : "off"));
  }
  if (s.dualScreen != was.dualScreen) {
    const auto m = static_cast<ps1::ui::DualScreenMode>(s.dualScreen);
    g_secondScreen.setMode(m, g_hostWindow);
    put("display", "dual_screen", std::string(ps1::ui::dualScreenModeName(m)));
  }
  if (s.hideMinimap != was.hideMinimap) {
    g_hideMinimap.store(s.hideMinimap, std::memory_order_relaxed);
    put("display", "hide_minimap", std::string(s.hideMinimap ? "on" : "off"));
  }
  if (s.brightness != was.brightness) {
    fs.brightness.store(s.brightness, std::memory_order_relaxed);
    put("display", "brightness", num(s.brightness));
  }
  if (s.gamma != was.gamma) {
    fs.gamma.store(s.gamma, std::memory_order_relaxed);
    put("display", "gamma", num(s.gamma));
  }
  if (s.dithering != was.dithering) {
    // One choice over the GPU's colour options (true colour is debug only).
    fs.setDitherStyle(s.dithering);
    const bool tc = fs.trueColor.load(std::memory_order_relaxed);
    if (g_gpu) {
      g_gpu->setTrueColor(tc);
      g_gpu->setDither(fs.currentDither());
      g_gpu->setHiResDither(fs.hiResDither.load(std::memory_order_relaxed));
    }
    put("display", "dithering", std::string(ps1::gpu::ditherStyleName(s.dithering)));
  }
  if (s.textureFilter != was.textureFilter) {
    fs.textureFilter.store(s.textureFilter, std::memory_order_relaxed);
    if (g_gpu)
      g_gpu->setTextureFilter(s.textureFilter);
    put("display", "texture_filtering", std::string(s.textureFilter ? "bilinear" : "off"));
  }
  if (s.geometryClean != was.geometryClean) {
    fs.preciseGeometry.store(s.geometryClean, std::memory_order_relaxed);
    if (g_gpu)
      g_gpu->setPreciseGeometry(s.geometryClean);
    put("display", "geometry", std::string(s.geometryClean ? "clean" : "original"));
  }
  if (s.internalRes != was.internalRes) {
    // Live: the game thread swaps the shadow buffers at its next GP0 word.
    fs.internalRes.store(s.internalRes, std::memory_order_relaxed);
    put("display", "internal_resolution", static_cast<int64_t>(s.internalRes));
    if (g_gpu)
      g_gpu->requestInternalRes(s.internalRes);
    fmt::print("[display] internal resolution {}x\n", s.internalRes);
  }
  if (s.downsample != was.downsample) {
    // Live: the presenters read it for each new picture.
    fs.downsample.store(s.downsample, std::memory_order_relaxed);
    put("display", "downsample", s.downsample);
  }
  if (s.gpuRenderer != was.gpuRenderer) {
    // Live: the game thread changes over at its next polygon.
    fs.gpuRenderer.store(s.gpuRenderer, std::memory_order_relaxed);
    if (g_gpu)
      g_gpu->setGpuReplay(s.gpuRenderer);
    put("display", "renderer", std::string(s.gpuRenderer ? "gpu" : "cpu"));
  }
  if (s.aspectRatio != was.aspectRatio) {
    // Startup only: the GTE squeeze and the wide buffers are set before the
    // game draws.
    fs.aspectRatio.store(s.aspectRatio, std::memory_order_relaxed);
    const char *name = ps1::gpu::aspectName(static_cast<ps1::gpu::AspectRatio>(s.aspectRatio));
    put("display", "aspect_ratio", std::string(name));
    if (s.aspectRatio != static_cast<int>(ps1::gpu::widescreen()))
      fmt::print("[display] aspect ratio {} from the next start\n", name);
  }
  if (s.cutscene43 != was.cutscene43) {
    // Live: vs_widescreen_frame reads it every frame.
    fs.cutscene43.store(s.cutscene43, std::memory_order_relaxed);
    put("display", "cutscenes_4_3", std::string(s.cutscene43 ? "on" : "off"));
  }
  if (s.texturePacks != was.texturePacks) {
    // Live: the game thread loads the packs' merged index before its next
    // draw; textures decode on workers as they are met.
    const auto active = s.texturePacks.active();
    ps1::gpu::texrep::controller().setPacks(active);
    put("display", "texture_packs", ps1::gpu::texrep::joinPacks(active));
    put("display", "texture_pack_order", ps1::gpu::texrep::joinPacks(s.texturePacks.order));
    g_settings.erase("display", "texture_pack"); // the old single-pack key, migrated
    fmt::print("[texpack] texture packs: {}\n",
               active.empty() ? std::string("none") : ps1::gpu::texrep::joinPacks(active));
  }
  if (s.pal50 != was.pal50) {
    g_pal50Wanted.store(s.pal50, std::memory_order_relaxed); // palRateUpdate applies it
    put("display", "pal_50hz", s.pal50);
  }
  if (s.classicFramerate != was.classicFramerate) {
    fs.classicFramerate.store(s.classicFramerate, std::memory_order_relaxed);
    put("display", "classic_framerate", s.classicFramerate);
  }
  if (s.bfi != was.bfi) {
    fs.bfi.store(s.bfi, std::memory_order_relaxed);
    put("display", "black_frame_insertion",
        std::string(ps1::gpu::bfiModeName(static_cast<ps1::gpu::BfiMode>(s.bfi))));
  }
  if (s.frameCap != was.frameCap) {
    fs.frameCap.store(ps1::gpu::snapFrameCap(s.frameCap), std::memory_order_relaxed);
    put("display", "frame_cap", static_cast<int64_t>(ps1::gpu::snapFrameCap(s.frameCap)));
  }
  if (s.bfiBoost != was.bfiBoost) {
    fs.bfiBoost.store(s.bfiBoost, std::memory_order_relaxed);
    put("display", "bfi_boost", static_cast<int64_t>(s.bfiBoost));
  }
  if (s.volumePercent != was.volumePercent) {
    g_volume = volumeFromUnit(s.volumePercent / 100.0);
    put("audio", "volume", s.volumePercent / 100.0);
  }
  if (s.monoSound != was.monoSound || s.vibration != was.vibration)
    vs_title_set_game_flags(s.monoSound, s.vibration); // the game's RAM, hence its saves
  if (s.rumbleStrength != was.rumbleStrength && g_rumbleState) {
    g_rumbleState->configure(g_rumbleState->enabled(), s.rumbleStrength);
    put("controller", "rumble_strength", static_cast<int64_t>(s.rumbleStrength));
    fmt::print("[rumble] strength {}%\n", g_rumbleState->strength());
  }
  if (s.promptsFollow != was.promptsFollow) {
    static const char *const kFollow[] = {"last", "controller", "keyboard"};
    const int m = std::clamp(s.promptsFollow, 0, 2);
    g_bindings.prompts.mode = static_cast<ps1::input::PromptMode>(m);
    g_promptMode.store(m, std::memory_order_relaxed);
    put("prompts", "follow", std::string(kFollow[m]));
  }
  if (s.promptIcons != was.promptIcons) {
    const int i = std::clamp(s.promptIcons, 0, 4);
    g_bindings.promptStyle = kIconStyles[i]; // the loops publish it when the menu closes
    put("prompts", "icons", std::string(kIconStyles[i]));
  }
  if (s.fastForwardMute != was.fastForwardMute) {
    g_fastForwardMute = s.fastForwardMute;
    put("fast_forward", "audio", std::string(s.fastForwardMute ? "mute" : "play"));
  }
  if (s.fastForwardSpeed != was.fastForwardSpeed) {
    g_ffSpeed = s.fastForwardSpeed;
    put("fast_forward", "speed", static_cast<int64_t>(s.fastForwardSpeed));
  }
  if (s.confirmModern != was.confirmModern) {
    g_confirmModern.store(s.confirmModern, std::memory_order_relaxed);
    g_bindings.confirmSwap = s.confirmModern;
    vs_confirm_set_modern(s.confirmModern);
    put("menus", "confirm", std::string(s.confirmModern ? "modern" : "original"));
  }
  if (s.chestInstant != was.chestInstant) {
    g_storageChest = s.chestInstant ? "instant" : "classic";
    recomp_set_flag("instantchest", s.chestInstant);
    put("game", "storage_chest", g_storageChest);
  }
  if (s.chestModern != was.chestModern) {
    g_chestLimits = s.chestModern ? "modern" : "classic";
    recomp_set_flag("chestmodern", s.chestModern);
    put("game", "storage_chest_limits", g_chestLimits);
  }
  if (s.saveList != was.saveList) {
    g_saveList = s.saveList ? "list" : "classic";
    recomp_set_flag("savelist", s.saveList);
    put("game", "save_list", g_saveList);
  }
  if (s.listPaging != was.listPaging) {
    g_listPaging = s.listPaging;
    recomp_set_flag("listpaging", s.listPaging);
    put("game", "list_paging", s.listPaging);
  }
  if (s.forestMap != was.forestMap) {
    g_forestMap = s.forestMap ? "modern" : "classic";
    recomp_set_flag("forestmap", s.forestMap);
    put("game", "forest_map", g_forestMap);
  }
  if (s.holdMenuForMap != was.holdMenuForMap) {
    g_holdMenuForMap = s.holdMenuForMap;
    g_holdMapLive.store(s.holdMenuForMap, std::memory_order_relaxed);
    put("game", "hold_menu_for_map", s.holdMenuForMap);
  }
  if (s.holdMenuForMapMs != was.holdMenuForMapMs) {
    g_holdMenuForMapMs = static_cast<uint32_t>(s.holdMenuForMapMs);
    g_holdMapMsLive.store(g_holdMenuForMapMs, std::memory_order_relaxed);
    put("game", "hold_menu_for_map_ms", static_cast<int64_t>(s.holdMenuForMapMs));
  }
  if (s.touchControls != was.touchControls || s.touchOpacity != was.touchOpacity) {
    g_touchEnabled = s.touchControls;
    g_touchOpacity = s.touchOpacity;
    put("touch", "enabled", s.touchControls);
    put("touch", "opacity", static_cast<int64_t>(s.touchOpacity));
    applyTouchControls();
  }
  if (s.language != was.language) {
    // Live: every menu builds its text with tr() as it draws. PS1_LANG, when
    // set, still wins (chooseLanguage logs which).
    put("ui", "language", s.language.empty() ? std::string("auto") : s.language);
    chooseLanguage(g_firstBootDisc);
  }
  if (s.skipLogos != was.skipLogos) {
    g_skipLogos.store(s.skipLogos, std::memory_order_relaxed);
    recomp_set_flag("skiplogos", s.skipLogos);
    put("startup", "skip_logos", std::string(s.skipLogos ? "on" : "off"));
  }
  if (s.skipIntroMovie != was.skipIntroMovie) {
    g_skipIntroMovie.store(s.skipIntroMovie, std::memory_order_relaxed);
    put("startup", "skip_intro_movie", std::string(s.skipIntroMovie ? "on" : "off"));
  }
  if (!(s == was))
    saveSettingsFile();
}

// The game thread's side of the pause (src/psyq/vs_title.cpp): called from
// the title wheel's frame, it waits until the main thread has shown the
// Settings menu. 0 running, 1 the game waits, 2 let go.
static std::atomic<int> g_settingsPause{0};
static std::atomic<bool> g_hostQuitting{false}; // the main loop has ended
static void pauseGameForSettings() {
  int idle = 0;
  if (!g_settingsPause.compare_exchange_strong(idle, 1, std::memory_order_acq_rel))
    return; // the host is shutting down (2 stays)
  while (g_settingsPause.load(std::memory_order_acquire) == 1 && !g_shutdown_requested &&
         !g_hostQuitting.load(std::memory_order_acquire))
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  if (!g_hostQuitting.load(std::memory_order_acquire))
    g_settingsPause.store(0, std::memory_order_release);
}

// The title screen's hint, bottom right while the wheel waits: the
// Triangle button's icon (for the device the prompts follow: g_promptIcons)
// and "Settings", in the menus' font.
static ps1::gpu::OsdPicture makeTitleHint(int promptIcons) {
  const bool keyboard = promptIcons == 0;
  const auto fam = promptIcons > 0 ? static_cast<ps1::input::PadFamily>(promptIcons - 1)
                                   : ps1::input::PadFamily::PlayStation;
  const std::string family = keyboard ? "keyboard" : ps1::input::iconFamily(fam);
  const std::string icon =
      ps1::input::promptIconName(g_bindings, ps1::input::BTN_TRIANGLE, keyboard, fam);
  const ps1::ui::IconAtlas &atlas = menuIconAtlas("settings");
  const std::string kLabel = ps1::ui::tr("title.settings_hint");
  const auto size = atlas.size(family, icon);
  ps1::ui::Canvas c;
  c.w = size[0] + 4 + ps1::ui::textWidth(kLabel) + 2;
  c.h = std::max(size[1], ps1::ui::kGlyphH + 1);
  c.rgb.assign(static_cast<size_t>(c.w) * c.h * 3, 0);
  constexpr ps1::ui::Rgb kKey{255, 0, 255}; // transparent
  c.clear(kKey);
  atlas.draw(c, 0, (c.h - size[1]) / 2, family, icon);
  ps1::ui::drawText(c, size[0] + 4, (c.h - ps1::ui::kGlyphH) / 2, kLabel, ps1::ui::kTextColor);
  ps1::gpu::OsdPicture pic;
  pic.w = c.w;
  pic.h = c.h;
  pic.rgba.resize(static_cast<size_t>(c.w) * c.h * 4);
  for (size_t i = 0; i < static_cast<size_t>(c.w) * c.h; ++i) {
    const uint8_t *q = &c.rgb[i * 3];
    const bool key = q[0] == kKey.r && q[1] == kKey.g && q[2] == kKey.b;
    pic.rgba[i * 4 + 0] = q[0];
    pic.rgba[i * 4 + 1] = q[1];
    pic.rgba[i * 4 + 2] = q[2];
    pic.rgba[i * 4 + 3] = key ? 0 : 255;
  }
  return pic;
}

// The bad-dump notice (top centre, over the game, until a key or button is
// pressed): a framed box of wrapped text in the menus' font. `name`: the
// image's file name; `game`: the game's name.
static ps1::gpu::OsdPicture makeDumpNotice(const std::string &name, const std::string &game) {
  constexpr int kMaxTextW = 262, kPad = 8;
  std::vector<std::string> lines;
  lines.push_back(ps1::ui::tr("notice.dump_title"));
  for (auto &l : ps1::ui::wrapText(
           ps1::ui::tr("game_files.check.bad_dump", {{"name", name}, {"game", game}}), kMaxTextW))
    lines.push_back(std::move(l));
  const size_t bodyEnd = lines.size();
  for (auto &l : ps1::ui::wrapText(ps1::ui::tr("notice.dump_dismiss"), kMaxTextW))
    lines.push_back(std::move(l));
  int tw = 0;
  for (const auto &l : lines)
    tw = std::max(tw, ps1::ui::textWidth(l));
  ps1::ui::Canvas c;
  c.w = tw + 2 * kPad;
  c.h = static_cast<int>(lines.size()) * ps1::ui::kLineH + 2 * kPad + 4;
  c.rgb.assign(static_cast<size_t>(c.w) * c.h * 3, 0);
  c.clear({0, 0, 0});
  ps1::ui::drawWindow(c, 0, 0, c.w, c.h);
  int y = kPad;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i == bodyEnd)
      y += 4;
    ps1::ui::drawText(c, kPad, y, lines[i],
                      i == 0 ? ps1::ui::kNoteColor
                             : i >= bodyEnd ? ps1::ui::kDimColor : ps1::ui::kTextColor);
    y += ps1::ui::kLineH;
  }
  ps1::gpu::OsdPicture pic;
  pic.w = c.w;
  pic.h = c.h;
  pic.rgba.resize(static_cast<size_t>(c.w) * c.h * 4);
  for (size_t i = 0; i < static_cast<size_t>(c.w) * c.h; ++i) {
    pic.rgba[i * 4 + 0] = c.rgb[i * 3 + 0];
    pic.rgba[i * 4 + 1] = c.rgb[i * 3 + 1];
    pic.rgba[i * 4 + 2] = c.rgb[i * 3 + 2];
    pic.rgba[i * 4 + 3] = 255;
  }
  return pic;
}

// The notice on show for the mounted image: the key its dismissal is
// remembered under (empty: none shown), set by the main loop, cleared by
// the first key or button press.
static std::string g_dumpNoticeKey;
static std::string g_dumpNoticeGame, g_dumpNoticeImage; // set when the disc is checked
static const std::filesystem::path kDumpNoticeFile =
    std::filesystem::path("game_assets") / "disc_notice.txt";

// A key or button press dismisses the notice (the press still reaches the
// game) and it is remembered for this image.
static void dismissDumpNotice() {
  if (g_dumpNoticeKey.empty())
    return;
  ps1::gpu::osd().hideNotice();
  ps1::cdrom::dismissNotice(kDumpNoticeFile, g_dumpNoticeKey);
  g_dumpNoticeKey.clear();
}

// Asks for the Settings menu from the title screen (F1, Triangle, the input
// script's `settings`): honoured at the wheel's next frame.
static void requestTitleSettings(const char *why, uint32_t forVblanks) {
  if (forVblanks <= 10 && !vs_title_menu_active())
    return; // a player's press counts only on the title menu
  vs_title_settings_request(forVblanks);
  fmt::print("[settings] requested ({})\n", why);
}

// The controls.toml the Controls screen writes: PS1_CONTROLS, or the file
// next to the executable (the one loadControls reads).
static std::string controlsWritePath() {
  if (const char *p = std::getenv("PS1_CONTROLS"); p && *p)
    return p;
  if (!g_dataDir.empty())
    return (g_dataDir / "controls.toml").string();
  std::string path;
  if (char *base = SDL_GetBasePath()) {
    path = std::string(base) + "controls.toml";
    SDL_free(base);
  }
  return path.empty() ? "controls.toml" : path;
}

// Writes g_bindings' keys and buttons to controls.toml (what differs from the
// baseline, in the file's own format; its comments and other settings are
// kept), logging it. `scripted`: a capture only writes to a PS1_CONTROLS file
// of its own, never the player's.
static bool saveControlsFile(bool scripted) {
  if (scripted && !(std::getenv("PS1_CONTROLS") && *std::getenv("PS1_CONTROLS"))) {
    fmt::print(stderr, "[controls] a scripted run needs PS1_CONTROLS (a scratch file); not saved\n");
    return false;
  }
  const std::string path = controlsWritePath();
  std::string existing;
  {
    std::ifstream in(path, std::ios::binary);
    if (in)
      existing.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const std::string text = g_bindings.controlsToml(existing, g_baselineBindings);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!o) {
      fmt::print(stderr, "[controls] can't write {}\n", tmp);
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) { // a rename over an open file can fail on Windows: write in place
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
    std::filesystem::remove(tmp, ec);
    if (!o) {
      fmt::print(stderr, "[controls] can't write {}\n", path);
      return false;
    }
  }
  g_controlsPath = path;
  fmt::print("[controls] saved {}\n", path);
  for (size_t p = 0; p < text.size();) { // what it holds, for the log
    size_t q = text.find('\n', p);
    if (q == std::string::npos)
      q = text.size();
    std::string l = text.substr(p, q - p);
    if (!l.empty() && l.back() == '\r')
      l.pop_back();
    if (!l.empty() && l[0] != '#' && l[0] != '[')
      fmt::print("[controls] file: {}\n", l);
    p = q + 1;
  }
  return true;
}

// The Controls screen (runtime/ui/controls_menu.h), opened from Settings >
// Controller: the bindings it changes apply to the running host at once (the
// menus, the game, the prompt icons) and are saved to controls.toml. False
// when the window was closed. PS1_CONTROLS_SCRIPT drives it for captures
// (runHostMenu's steps, plus `key:<name>` and `pad:<name>` presses), shots in
// PS1_CONTROLS_SHOTS.
static bool runControlsMenu(ps1::gpu::Presenter &renderer,
                            std::vector<SDL_GameController *> &gamepads) {
  fmt::print("[controls] Controls screen opened\n");
  const bool scripted = std::getenv("PS1_CONTROLS_SCRIPT") && *std::getenv("PS1_CONTROLS_SCRIPT");
  ps1::ui::ControlsMenu cm(g_bindings, g_baselineBindings, g_menuPadFamily, g_menuOnKeyboard);
  HostMenu menu;
  menu.tag = "controls";
  menu.canvasW = wideMenuW();
  menu.scriptEnv = "PS1_CONTROLS_SCRIPT";
  menu.shotsEnv = "PS1_CONTROLS_SHOTS";
  menu.shotPrefix = "controls";
  menu.writesSettings = false;
  menu.handle = [&](ps1::ui::Action a) {
    cm.handle(a);
    if (a == ps1::ui::Action::Clear) // the result of a clear, or why not (captures log it)
      fmt::print("[controls] clear: {}\n", cm.status());
  };
  menu.finished = [&] { return cm.finished(); };
  menu.confirmModern = [] { return g_bindings.confirmSwap; };
  menu.capturesRaw = [&] { return cm.capturing(); };
  menu.rawKey = [&](SDL_Keycode k) { cm.onKey(k); };
  menu.rawPad = [&](int b, ps1::input::PadFamily f) { cm.onPadButton(b, f); };
  menu.apply = [&](bool) {
    if (!cm.takeChanged())
      return;
    g_bindings.resetLayout(cm.bindings()); // the layout only: the rest is the host's
    for (const uint16_t b : ps1::ui::ControlsMenu::kOrder) {
      const int pad = g_bindings.padButtonFor(b, g_menuPadFamily);
      const SDL_Keycode key = g_bindings.keyFor(b);
      fmt::print("[controls] {}: pad {}, key {}\n", ps1::input::padButtonName(b),
                 pad >= 0 ? SDL_GameControllerGetStringForButton(
                                static_cast<SDL_GameControllerButton>(pad))
                          : "none",
                 key != SDLK_UNKNOWN ? SDL_GetKeyName(key) : "none");
    }
    {
      const int pad = g_bindings.fastForwardPadFor(g_menuPadFamily);
      const SDL_Keycode key = g_bindings.fastForwardKey;
      fmt::print("[controls] fast forward: pad {}, key {}\n",
                 pad >= 0 ? SDL_GameControllerGetStringForButton(
                                static_cast<SDL_GameControllerButton>(pad))
                          : "none",
                 key != SDLK_UNKNOWN ? SDL_GetKeyName(key) : "none");
    }
    saveControlsFile(scripted);
  };
  menu.view = [&](const ps1::ui::FirstBootIcons &icons, const ps1::ui::IconAtlas &,
                  const std::string &) {
    cm.setClock(g_menuClock);
    cm.setPadFamily(g_menuPadFamily);
    return cm.view(icons);
  };
  const bool done = runHostMenu(renderer, gamepads, menu) && cm.finished();
  fmt::print("[controls] Controls screen closed{}\n", done ? "" : " (window closed)");
  return done;
}

// The Texture packs screen (runtime/ui/texture_packs_menu.h), opened from
// Settings > Video: each change applies at once (the controller's packs, the
// order and the enabled set in settings.toml) through applyPortSettings, and
// `applied` is updated. False when the window was closed. PS1_TEXPACKS_SCRIPT
// drives it for captures (runHostMenu's steps; l2 / r2 move a pack), shots in
// PS1_TEXPACKS_SHOTS.
static bool runTexturePacksMenu(ps1::gpu::Presenter &renderer,
                                std::vector<SDL_GameController *> &gamepads,
                                const ps1::gpu::texrep::PackList &list,
                                ps1::ui::PortSettings &applied) {
  fmt::print("[texpack] Texture packs screen opened\n");
  const bool scripted = std::getenv("PS1_TEXPACKS_SCRIPT") && *std::getenv("PS1_TEXPACKS_SCRIPT");
  ps1::ui::TexturePacksMenu tm(list);
  HostMenu menu;
  menu.tag = "texpacks";
  menu.canvasW = wideMenuW();
  menu.scriptEnv = "PS1_TEXPACKS_SCRIPT";
  menu.shotsEnv = "PS1_TEXPACKS_SHOTS";
  menu.shotPrefix = "texpacks";
  menu.handle = [&](ps1::ui::Action a) { tm.handle(a); };
  menu.finished = [&] { return tm.finished(); };
  menu.confirmModern = [] { return g_bindings.confirmSwap; };
  menu.apply = [&](bool) {
    if (!tm.takeChanged())
      return;
    ps1::ui::PortSettings v = applied;
    v.texturePacks = tm.list();
    applyPortSettings(v, applied, !scripted);
    applied = v;
  };
  menu.view = [&](const ps1::ui::FirstBootIcons &icons, const ps1::ui::IconAtlas &,
                  const std::string &) { return tm.view(icons); };
  const bool done = runHostMenu(renderer, gamepads, menu) && tm.finished();
  fmt::print("[texpack] Texture packs screen closed{}\n", done ? "" : " (window closed)");
  return done;
}

// The display as the window shows it (1x), kept by the game thread when the
// COMMAND menu starts opening (vs_menubar.cpp's open handler): the last
// picture without the menu, for the in-game live preview's background.
// Written on the game thread, read by the main thread only while the game is
// paused (g_settingsPause), so no lock. One composeDisplaySnapshot per
// opening; nothing runs per frame.
struct PreMenuFrame {
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0, vblank = 0;
  bool valid = false;
};
static PreMenuFrame g_preMenu;
// The Settings menu was opened from the COMMAND menu bar (not from the title):
// only then is g_preMenu this session's picture.
static std::atomic<bool> g_settingsFromCommandMenu{false};

static void capturePreMenuFrame() {
  g_preMenu.valid = false;
  if (!g_gpu)
    return;
  static std::vector<ps1::gpu::Color16> vram;
  ps1::gpu::DisplayState ds;
  uint32_t w = 0, h = 0;
  ps1::gpu::composeDisplaySnapshot(*g_gpu, vram, ds, g_preMenu.rgb, w, h);
  if (ds.blanked || w == 0 || h == 0 || g_preMenu.rgb.size() < static_cast<size_t>(w) * h * 3)
    return;
  g_preMenu.w = w;
  g_preMenu.h = h;
  g_preMenu.vblank = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  g_preMenu.valid = true;
  fmt::print("[menubar] COMMAND menu opening: kept the pre-menu frame (vblank {})\n",
             g_preMenu.vblank);
}

static void pauseFromCommandMenu() {
  g_settingsFromCommandMenu.store(true, std::memory_order_release);
  pauseGameForSettings();
  g_settingsFromCommandMenu.store(false, std::memory_order_release);
}

// The COMMAND menu's BESTIARY row: the same pause, showing the Bestiary
// screen in place of Settings.
static std::atomic<bool> g_bestiaryPause{false};
static void pauseForBestiary() {
  g_bestiaryPause.store(true, std::memory_order_release);
  pauseFromCommandMenu();
  g_bestiaryPause.store(false, std::memory_order_release);
}

// The paused game's picture on the menus' 320x240 canvas: the pre-menu frame
// when the preview was reached from the COMMAND menu and one was kept, else
// the display area as the window showed it (1x). At its own pixel size when it
// fits and shrunk by one uniform factor when it does not (never stretched),
// centred on black. Game thread paused. False (black) when there is nothing
// to show. `source` names where it came from (for the log); `menuAreaDiff`
// counts the pixels of the COMMAND list's strip (x 194.., y 18..190) that
// differ from the current frame (-1: not measured).
static bool gameFrameCanvas(ps1::ui::Canvas &c, std::string *source = nullptr,
                            int *menuAreaDiff = nullptr) {
  c.clear({0, 0, 0});
  if (!g_gpu)
    return false;
  std::vector<ps1::gpu::Color16> vram;
  ps1::gpu::DisplayState ds;
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ps1::gpu::composeDisplaySnapshot(*g_gpu, vram, ds, rgb, w, h);
  const bool haveNow =
      !(ds.blanked || w == 0 || h == 0 || rgb.size() < static_cast<size_t>(w) * h * 3);
  if (g_settingsFromCommandMenu.load(std::memory_order_acquire) && g_preMenu.valid) {
    if (source)
      *source = fmt::format("pre-menu frame vblank {}", g_preMenu.vblank);
    if (menuAreaDiff && haveNow && w == g_preMenu.w && h == g_preMenu.h) {
      int n = 0;
      for (uint32_t y = h * 18 / 240; y < h * 190 / 240; ++y)
        for (uint32_t x = w * 194 / 320; x < w; ++x) {
          const size_t i = (static_cast<size_t>(y) * w + x) * 3;
          n += (rgb[i] != g_preMenu.rgb[i] || rgb[i + 1] != g_preMenu.rgb[i + 1] ||
                rgb[i + 2] != g_preMenu.rgb[i + 2]);
        }
      *menuAreaDiff = n;
    }
    w = g_preMenu.w;
    h = g_preMenu.h;
    rgb = g_preMenu.rgb;
  } else {
    if (!haveNow)
      return false;
    if (source)
      *source = "current frame";
  }
  const double s = std::min(1.0, std::min(double(c.w) / w, double(c.h) / h));
  const int dw = std::max(1, static_cast<int>(w * s)), dh = std::max(1, static_cast<int>(h * s));
  const int ox = (c.w - dw) / 2, oy = (c.h - dh) / 2;
  for (int y = 0; y < dh; ++y)
    for (int x = 0; x < dw; ++x) {
      const size_t sx = std::min<size_t>(w - 1, static_cast<size_t>(x / s));
      const size_t sy = std::min<size_t>(h - 1, static_cast<size_t>(y / s));
      const uint8_t *p = &rgb[(sy * w + sx) * 3];
      c.put(ox + x, oy + y, {p[0], p[1], p[2]});
    }
  return true;
}

// The in-game live preview (runtime/ui/filter_preview.h), opened by Confirm on
// Settings > Video > Screen filter / Video signal: the paused game's picture
// with a small panel at the bottom; every change applies at once through the
// presenter (so it shows with the filter on), Confirm keeps, Cancel restores.
// `applied` is what the runtime has now (kept up to date); `result` takes the
// settings left in force. False when the window was closed.
// PS1_FILTER_PREVIEW_SCRIPT drives it for captures (runHostMenu's steps; the
// Nth opening runs the Nth ';'-separated part), shots in
// PS1_FILTER_PREVIEW_SHOTS.
static bool runFilterPreview(ps1::gpu::Presenter &renderer,
                             std::vector<SDL_GameController *> &gamepads,
                             const ps1::ui::PortSettings &start, ps1::ui::PreviewRequest which,
                             ps1::ui::PortSettings &applied, ps1::ui::PortSettings &result) {
  static int opening = 0;
  ps1::ui::FilterPreview fp(start, which == ps1::ui::PreviewRequest::Signal
                                       ? ps1::ui::FilterPreview::Field::Signal
                                       : ps1::ui::FilterPreview::Field::Filter);
  fmt::print("[filterpreview] opened on {}\n",
             which == ps1::ui::PreviewRequest::Signal ? "signal" : "filter");
  ps1::ui::Canvas background;
  std::string source;
  int menuDiff = -1;
  const bool haveFrame = gameFrameCanvas(background, &source, &menuDiff);
  if (!haveFrame)
    fmt::print("[filterpreview] no game picture to show\n");
  else
    fmt::print("[filterpreview] background: {}\n", source);
  if (menuDiff >= 0)
    fmt::print("[filterpreview] menu strip differs from the paused frame: {} px\n", menuDiff);
  HostMenu menu;
  menu.tag = "filterpreview";
  menu.scriptEnv = "PS1_FILTER_PREVIEW_SCRIPT";
  if (const char *e = std::getenv("PS1_FILTER_PREVIEW_SCRIPT"); e && std::strchr(e, ';')) {
    std::string all = e, part;
    size_t p = 0;
    for (int n = 0; n <= opening && p <= all.size(); ++n) {
      const size_t q = std::min(all.find(';', p), all.size());
      part = n == opening ? all.substr(p, q - p) : std::string();
      p = q + 1;
    }
    menu.script = part.empty() ? std::string("back") : part;
  }
  ++opening;
  menu.shotsEnv = "PS1_FILTER_PREVIEW_SHOTS";
  menu.shotPrefix = "filterpreview";
  menu.handle = [&](ps1::ui::Action a) { fp.handle(a); };
  menu.finished = [&] { return fp.finished(); };
  menu.confirmModern = [&] { return start.confirmModern; };
  menu.apply = [&](bool scripted) {
    if (!(fp.values() == applied)) {
      applyPortSettings(fp.values(), applied, !scripted);
      applied = fp.values();
    }
  };
  menu.draw = [&](ps1::ui::Canvas &c, const ps1::ui::FirstBootIcons &icons,
                  const ps1::ui::IconAtlas &atlas, const std::string &family) {
    c.rgb = background.rgb;
    fp.draw(c, icons, atlas, family);
  };
  const bool done = runHostMenu(renderer, gamepads, menu) && fp.finished();
  // The outcome is applied by the loop's last frame; make sure of it.
  menu.apply(true);
  result = fp.values();
  if (done)
    fmt::print("[filterpreview] {}: filter {} signal {} curvature {}\n",
               fp.outcome() == ps1::ui::FilterPreview::Outcome::Kept ? "kept" : "cancelled, restored",
               ps1::gpu::screenFilterName(result.filter), ps1::gpu::videoSignalName(result.signal),
               fmt::format("{:.1f}", result.crtCurvature));
  else
    fmt::print("[filterpreview] closed (window closed)\n");
  return done;
}

// The Bestiary screen (runtime/ui/bestiary.h), opened from the COMMAND
// menu's BESTIARY row with the game paused: drawn over the paused game's
// picture. False when the window was closed. PS1_BESTIARY_SCRIPT drives it
// for captures (runHostMenu's steps), shots in PS1_BESTIARY_SHOTS.
static bool runBestiaryMenu(ps1::gpu::Presenter &renderer,
                            std::vector<SDL_GameController *> &gamepads,
                            const ps1::Memory &memory) {
  static const ps1::ui::BestiaryCatalog empty;
  const ps1::ui::BestiaryCatalog *cat = g_bestiary.catalog();
  const ps1::ui::BestiaryBits bits = ps1::host::Bestiary::readBits(memory);
  ps1::ui::BestiaryMenu bm(cat ? *cat : empty, bits);
  fmt::print("[bestiary] Bestiary opened: {} of {} entries revealed\n",
             cat ? ps1::ui::revealedCount(*cat, bits) : 0, cat ? cat->entries.size() : 0);
  ps1::ui::Canvas background;
  if (!gameFrameCanvas(background))
    background.clear({0, 0, 0});
  HostMenu menu;
  menu.tag = "bestiary";
  menu.scriptEnv = "PS1_BESTIARY_SCRIPT";
  menu.shotsEnv = "PS1_BESTIARY_SHOTS";
  menu.shotPrefix = "bestiary";
  menu.writesSettings = false;
  menu.apply = [](bool) {}; // nothing to apply (runHostMenu calls it every frame)
  menu.handle = [&](ps1::ui::Action a) { bm.handle(a); };
  menu.finished = [&] { return bm.finished(); };
  menu.confirmModern = [] { return g_bindings.confirmSwap; };
  menu.draw = [&](ps1::ui::Canvas &c, const ps1::ui::FirstBootIcons &, const ps1::ui::IconAtlas &,
                  const std::string &) {
    c.rgb = background.rgb;
    bm.draw(c);
  };
  const bool done = runHostMenu(renderer, gamepads, menu) && bm.finished();
  fmt::print("[bestiary] Bestiary closed{}\n", done ? "" : " (window closed)");
  return done;
}

// The Settings menu, with the game paused on the title screen. False when
// the window was closed. PS1_SETTINGS_SCRIPT drives it for captures, shots in
// PS1_SETTINGS_SHOTS (runHostMenu); "Run First Boot again" there runs the
// First Boot menu (its own PS1_FIRST_BOOT_SCRIPT, if any) and comes back.
static bool runSettingsMenu(ps1::gpu::Presenter &renderer,
                            std::vector<SDL_GameController *> &gamepads) {
  fmt::print("[settings] Settings menu opened ({})\n", g_settings.path().string());
  ps1::ui::SettingsContext ctx;
  ctx.chestHalf2Saved = chestHalf2Saved();
  ctx.activeInternalRes = g_gpu ? g_gpu->wantedInternalRes() : 1;
  ctx.activeAspect = static_cast<int>(ps1::gpu::widescreen());
  // The internal resolution stops at the largest multiple whose picture fits
  // the window's display, at its largest mode (SDL lists it first).
  if (SDL_Window *w = renderer.window()) {
    const int idx = SDL_GetWindowDisplayIndex(w);
    for (int m = 0, n = idx >= 0 ? SDL_GetNumDisplayModes(idx) : 0; m < n; ++m) {
      SDL_DisplayMode dm{};
      if (SDL_GetDisplayMode(idx, m, &dm) == 0 && dm.w * dm.h > ctx.displayW * ctx.displayH) {
        ctx.displayW = dm.w;
        ctx.displayH = dm.h;
      }
    }
    SDL_DisplayMode dm{};
    if (ctx.displayW == 0 && idx >= 0 && SDL_GetDesktopDisplayMode(idx, &dm) == 0) {
      ctx.displayW = dm.w;
      ctx.displayH = dm.h;
    }
    // Rotated (a portrait handheld panel): the picture goes on its long side.
    if (ctx.displayH > ctx.displayW)
      std::swap(ctx.displayW, ctx.displayH);
  }
  ctx.pictureW = std::max(320, ps1::gpu::wideWidth());
  ctx.canvasW = wideMenuW();
  fmt::print("[settings] display {}x{}: internal resolution up to {}x\n", ctx.displayW,
             ctx.displayH, ps1::ui::SettingsMenu(currentPortSettings(), ctx).maxInternalRes());
  ctx.gameFlags = vs_title_game_flags(nullptr, nullptr);
  ctx.discLanguage = g_discLanguage;
  ctx.palDisc = g_palDisc;
  {
    const auto &ps = ps1::gpu::pacingShared();
    const int mhz = ps.refreshMilliHz.load(std::memory_order_relaxed);
    ctx.displayHz = mhz > 0 ? mhz / 1000.0 : 0.0;
    ctx.displayVrr = ps.vrr.load(std::memory_order_relaxed);
  }
  ps1::ui::PortSettings applied = currentPortSettings();
  ps1::ui::SettingsMenu sm(applied, ctx);
  bool closed = false;
  HostMenu menu;
  menu.tag = "settings";
  menu.canvasW = ctx.canvasW;
  menu.scriptEnv = "PS1_SETTINGS_SCRIPT";
  // A script with ';' parts: the Nth opening runs the Nth part (as the debug
  // menu's does); one without runs whole at every opening.
  static int opening = 0;
  if (const char *e = std::getenv("PS1_SETTINGS_SCRIPT"); e && std::strchr(e, ';')) {
    std::string all = e, part;
    size_t p = 0;
    for (int n = 0; n <= opening && p <= all.size(); ++n) {
      const size_t q = std::min(all.find(';', p), all.size());
      part = n == opening ? all.substr(p, q - p) : std::string();
      p = q + 1;
    }
    menu.script = part.empty() ? std::string("back,back,back") : part;
  }
  ++opening;
  menu.shotsEnv = "PS1_SETTINGS_SHOTS";
  menu.shotPrefix = "settings";
  menu.handle = [&](ps1::ui::Action a) {
    sm.handle(a);
    if (sm.takeToneRequest())
      startPreviewTone();
  };
  menu.finished = [&] { return sm.finished() || closed; };
  menu.confirmModern = [&] { return sm.values().confirmModern; };
  menu.apply = [&](bool scripted) {
    if (!(sm.values() == applied)) {
      applyPortSettings(sm.values(), applied, !scripted);
      if (!scripted && sm.values().windowMode != ps1::gpu::filterSettings().currentWindowMode()) {
        ps1::ui::PortSettings v = sm.values(); // the switch failed: show what is
        v.windowMode = ps1::gpu::filterSettings().currentWindowMode();
        sm.reset(v);
      }
      applied = sm.values();
    }
    if (const auto req = sm.takePreviewRequest(); req != ps1::ui::PreviewRequest::None) {
      ps1::ui::PortSettings result;
      if (!runFilterPreview(renderer, gamepads, sm.values(), req, applied, result)) {
        closed = true; // the window was closed
        return;
      }
      sm.reset(result);
      applied = result;
    }
    if (sm.takeTexturePacksRequest()) {
      if (!runTexturePacksMenu(renderer, gamepads, sm.values().texturePacks, applied)) {
        closed = true; // the window was closed
        return;
      }
      sm.reset(applied);
    }
    if (sm.takeControlsRequest()) {
      if (!runControlsMenu(renderer, gamepads)) {
        closed = true; // the window was closed
        return;
      }
    }
    if (sm.takeFirstBootRequest()) {
      fmt::print("[settings] running First Boot again\n");
      if (!runFirstBoot(renderer, gamepads, nullptr, true, true)) {
        closed = true; // the window was closed
        return;
      }
      applied = currentPortSettings();
      applied.confirmModern = g_bindings.confirmSwap;
      g_confirmModern.store(g_bindings.confirmSwap, std::memory_order_relaxed);
      vs_confirm_set_modern(g_bindings.confirmSwap);
      sm.reset(applied);
    }
  };
  menu.view = [&](const ps1::ui::FirstBootIcons &icons, const ps1::ui::IconAtlas &,
                  const std::string &) {
    sm.setClock(g_menuClock);
    return sm.view(icons);
  };
  const bool done = runHostMenu(renderer, gamepads, menu) && sm.finished();
  fmt::print("[settings] Settings menu closed{}\n", done ? "" : " (window closed)");
  return done;
}

// --- Debug menu (runtime/ui/debug_menu.h) ----------------------------------

// The rooms the warp page lists: read from the disc by the game thread
// before it first pauses (vs_warp_rooms), read by the main thread only while
// it waits (g_debugPause == 1 is published after them).
static std::vector<VsWarpRoom> g_debugRooms;
static bool g_debugRoomsRead = false;
static int g_debugWarpZone = -2; // -2: not read from settings.toml yet

// The game thread's side of the debug menu's pause: called from the VBlank
// pump (vblankTick) once a request is seen, at the end of a VBlank's work,
// so the game is held between two of its own instructions with nothing of
// the host's half done. The main thread shows the menu while it waits.
static void pauseGameForDebugMenu(ps1::cdrom::VirtualFs *fs) {
  if (!g_debugRoomsRead) {
    g_debugRoomsRead = true;
    g_debugRooms = vs_warp_rooms(fs);
  }
  int idle = 0;
  if (!g_debugPause.compare_exchange_strong(idle, 1, std::memory_order_acq_rel))
    return; // the host is shutting down (2 stays)
  // Not on g_shutdown_requested: the menu may still be running a step;
  // the main thread always lets go (2), or g_hostQuitting does.
  while (g_debugPause.load(std::memory_order_acquire) == 1 &&
         !g_hostQuitting.load(std::memory_order_acquire))
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  if (!g_hostQuitting.load(std::memory_order_acquire))
    g_debugPause.store(0, std::memory_order_release);
}

// Asks for the debug menu (hotkey, chord, script): debug mode only.
static void requestDebugMenu(const char *why) {
  if (!g_debug)
    return;
  g_debugMenuRequest.store(true, std::memory_order_release);
  fmt::print("[debugmenu] requested ({})\n", why);
}

// The Info page's lines: zone and room, VBlank, speed, control mode, menu.
// Guest RAM is read with the game paused.
static std::vector<std::string> debugInfoLines(ps1::Memory &mem) {
  auto isRam = [](uint32_t a) { return (a & 0x1FFFFFFFu) < 0x200000u; };
  const uint32_t zone = mem.read32(0x800F1880), map = mem.read32(0x800F18B4);
  std::string name = "?";
  for (const auto &r : g_debugRooms)
    if (static_cast<uint32_t>(r.zone) == zone && static_cast<uint32_t>(r.map) == map)
      name = r.name;
  const uint32_t control = mem.read32(0x800F196C);
  const uint8_t menuId = mem.read8(0x800F51C0);
  std::vector<std::string> out;
  using ps1::ui::tr;
  out.push_back(tr("debug.info.zone_room", {{"zone", zone}, {"room", map}, {"name", name}}));
  out.push_back(tr("debug.info.vblank",
                   {{"count", ps1::psyq::psyq_state().vsyncCounter.load(
                                  std::memory_order_relaxed)}}));
  out.push_back(tr("debug.info.speed",
                   {{"speed", currentSpeed()},
                    {"base", g_baseSpeed},
                    {"ff", tr(fastForwardActive() ? "debug.info.ff_held" : "debug.info.ff_off")}}));
  out.push_back(tr("debug.info.control",
                   {{"mode", control},
                    {"free", control == 1 ? tr("debug.info.control_free") : std::string()}}));
  out.push_back(tr("debug.info.menu",
                   {{"id", fmt::format("{:02X}", menuId)},
                    {"none", menuId == 0x3F ? tr("debug.info.menu_none") : std::string()},
                    {"transition", mem.read8(0x800F1A48)}}));
  // Ashley: vs_battle_actors[0] -> stats (runtime/debug/cheats.h's chain).
  const uint32_t actor = mem.read32(0x800F1928);
  const uint32_t stats = isRam(actor) ? mem.read32(actor + 0x3C) : 0;
  if (isRam(stats) && isRam(stats + 0x24))
    out.push_back(tr("debug.info.ashley", {{"hp", mem.read16(stats + 0x18)},
                                           {"hp_max", mem.read16(stats + 0x1A)},
                                           {"mp", mem.read16(stats + 0x1C)},
                                           {"mp_max", mem.read16(stats + 0x1E)},
                                           {"risk", mem.read16(stats + 0x20)},
                                           {"str", mem.read16(stats + 0x22)}}));
  else
    out.push_back(tr("debug.info.ashley_unloaded"));
  std::string on;
  for (const auto &c : g_cheats.list())
    if (c.enabled && on.find(c.name) == std::string::npos)
      on += (on.empty() ? "" : ", ") + c.name;
  out.push_back(tr("debug.info.cheats_on",
                   {{"list", on.empty() ? tr("debug.info.cheats_none") : on}}));
  return out;
}

// The debug menu over the paused game. False when the window was closed.
// PS1_DEBUG_MENU_SCRIPT drives it for captures (runHostMenu's steps; the Nth
// opening runs the Nth ';'-separated part), shots in PS1_DEBUG_MENU_SHOTS.
static bool runDebugMenu(ps1::gpu::Presenter &renderer,
                         std::vector<SDL_GameController *> &gamepads, ps1::Memory &mem) {
  static int opening = 0;
  std::optional<std::string> script;
  if (const char *s = std::getenv("PS1_DEBUG_MENU_SCRIPT"); s && *s) {
    std::string all = s, part;
    size_t p = 0;
    for (int n = 0; n <= opening && p <= all.size(); ++n) {
      const size_t q = std::min(all.find(';', p), all.size());
      part = n == opening ? all.substr(p, q - p) : std::string();
      p = q + 1;
    }
    // An opening the script has no part for just closes (a capture never
    // waits for a person).
    script = part.empty() ? std::string("back,back,back") : part;
  }
  ++opening;
  if (g_debugWarpZone == -2)
    g_debugWarpZone = static_cast<int>(g_settings.getNumber("debug", "warp_zone", -1));
  // One row per cheat name (entries that share a name switch together).
  std::vector<ps1::ui::DebugMenu::Cheat> cheats;
  for (const auto &c : g_cheats.list()) {
    auto it = std::find_if(cheats.begin(), cheats.end(),
                           [&](const auto &x) { return x.name == c.name; });
    if (it == cheats.end())
      cheats.push_back({c.name, c.about, c.enabled});
    else
      it->on = it->on || c.enabled;
  }
  std::vector<ps1::ui::DebugMenu::Room> rooms;
  for (const auto &r : g_debugRooms)
    rooms.push_back({r.zone, r.map, r.name, r.area ? r.area : ""});
  // The warp page starts on the zone picked last (settings.toml [debug]
  // warp_zone), else the zone Ashley is in. A scripted menu ignores the
  // remembered one, so its steps land on the same rows every run.
  const int startZone =
      !script && g_debugWarpZone >= 0 ? g_debugWarpZone : static_cast<int>(mem.read32(0x800F1880));
  // The Actions page (src/psyq/vs_actions.cpp; PS1_DEBUG_ACTIONS for scripts).
  std::vector<ps1::ui::DebugMenu::ActionItem> actions = {
      {"fill-inventory", ps1::ui::tr("debug.action.fill_inventory.label"),
       ps1::ui::tr("debug.action.fill_inventory.about")},
      {"max-level", ps1::ui::tr("debug.action.max_level.label"),
       ps1::ui::tr("debug.action.max_level.about")},
      // Switched here (runtime/gpu/texture_replace.h), not a game action.
      {"texture-dump",
       ps1::ui::tr("debug.action.texture_dump.label",
                   {{"state", ps1::ui::tr(ps1::gpu::texrep::controller().dump() ? "common.on"
                                                                                : "common.off")}}),
       ps1::ui::tr("debug.action.texture_dump.about")},
  };
  ps1::ui::DebugMenu dm(std::move(cheats), std::move(rooms), startZone, std::move(actions));
  dm.setInfo(debugInfoLines(mem));
  std::string zoneList;
  for (int z : dm.zones())
    zoneList += fmt::format(" {}", z);
  fmt::print("[debugmenu] opened at vsync {} ({} cheats, {} rooms; zones{})\n",
             ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed),
             dm.cheats().size(), g_debugRooms.size(), zoneList);

  bool scriptedRun = false;
  HostMenu menu;
  menu.tag = "debugmenu";
  menu.shotsEnv = "PS1_DEBUG_MENU_SHOTS";
  menu.shotPrefix = "debug_menu";
  menu.script = script;
  menu.writesSettings = false; // only the remembered zone, and never when scripted
  menu.handle = [&](ps1::ui::Action a) {
    dm.handle(a);
    if (auto t = dm.takeCheatToggle()) {
      g_cheats.setEnabled(t->first, t->second);
      fmt::print("[debugmenu] cheat {} {}\n", t->first, t->second ? "on" : "off");
      dm.setInfo(debugInfoLines(mem));
    }
  };
  menu.finished = [&] { return dm.finished(); };
  menu.confirmModern = [] { return g_bindings.confirmSwap; };
  menu.apply = [&](bool scripted) { scriptedRun = scripted; };
  menu.view = [&](const ps1::ui::FirstBootIcons &icons, const ps1::ui::IconAtlas &,
                  const std::string &) { return dm.view(icons); };
  const bool done = runHostMenu(renderer, gamepads, menu) && dm.finished();
  if (const auto w = dm.takeWarp()) {
    fmt::print("[debugmenu] warp to zone {} room {}\n", w->zone, w->map);
    vs_warp_request(w->zone, w->map);
  }
  if (const auto a = dm.takeAction()) {
    fmt::print("[debugmenu] action {}\n", *a);
    if (*a == "texture-dump") {
      auto &tex = ps1::gpu::texrep::controller();
      tex.setDump(!tex.dump());
      fmt::print("[texdump] dumping {}\n", tex.dump() ? "on" : "off");
    } else {
      vs_actions_request(*a);
    }
  }
  const int zone = dm.currentZone();
  if (dm.visitedWarp() && zone >= 0 && zone != g_debugWarpZone) {
    g_debugWarpZone = zone;
    if (!scriptedRun && !script) { // a capture must not write the player's settings
      g_settings.set("debug", "warp_zone", static_cast<int64_t>(zone));
      saveSettingsFile();
    }
  }
  fmt::print("[debugmenu] closed{}\n", done ? "" : " (window closed)");
  return done;
}

static uint32_t nsCategory(ps1::Memory &mem, uint32_t obj) {
  const uint32_t item0 = nsw(mem, obj, 16);
  if ((item0 & 0x1FFFFFFFu) >= 0x200000u)
    return 0xFFFFFFFFu;
  return mem.read32(item0 + 4);
}

int main(int argc, char *argv[]) {
  SDL_SetMainReady();
#if defined(_WIN32)
  // Windows has no SIGTERM: a timed-out run is killed outright and anything
  // left in a stdio buffer is lost.  Unbuffered output keeps logs complete.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
#else
  // stdout feeds the log pipe: unbuffered keeps it in order with stderr and
  // complete in a crash dump.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
  // Everything printed from here on goes to the in-RAM log too; last_played.log
  // is written once, at exit or crash (runtime/debug/log_ring.h).
  ps1::debug::startLogCapture({});
  // Started without --config or a game file (double-clicked, or by a
  // launcher): the game's own config beside the executable, when it is there.
  std::string default_config;
  {
    std::error_code ec;
    const auto cfg = executableDir() / "configs" / "vagrant_story.toml";
    if (std::filesystem::is_regular_file(cfg, ec))
      default_config = cfg.string();
  }
  if (argc < 2 && default_config.empty()) {
    std::cerr << "Usage: ps1Runtime <ps1_elf_or_iso> [disc_image] [--config "
                 "game.toml] [--game disc_image] [--data folder]\n"
              << "       ps1Runtime --config game.toml\n";
    return 1;
  }

  std::signal(SIGTERM, onTerminate);
  std::signal(SIGINT, onTerminate);

  // Parse arguments: support --config flag anywhere
  std::string input_path;
  std::string explicit_disc_path; // the command line's disc argument
  std::string config_disc_path;   // the config's [disc] image (the default)
  // input_path is the config's [disc] exe_path (a dev copy of the boot EXE):
  // the mounted disc's own boot EXE is preferred to it.
  bool exe_from_config = false;
  std::string config_path;
  std::string data_dir; // --data: see g_dataDir
  std::string renderer_name; // --renderer vulkan|opengl|gles (default: Vulkan)
  // --filter none|bilinear|scanlines|crt|lcd (default: controls.toml
  // [display] filter, else none); PS1_FILTER likewise, below --filter.
  std::string filter_name;
  // --signal rgb|component|svideo|composite|rf (the video connection; default:
  // controls.toml [display] signal, else rgb); PS1_SIGNAL likewise.
  std::string signal_name;
  // --fullscreen / --windowed (default: controls.toml [display] mode, else
  // fullscreen; PS1_DISPLAY_MODE likewise) and --scaling integer|fit
  // (default: [display] scaling, else integer; PS1_SCALING likewise).
  std::string display_mode_name;
  std::string scaling_name;
  // --true-color / --no-true-color and --dither auto|on|off (the GPU's
  // colour options; default: controls.toml [display] true_color / dither,
  // else 15-bit colour, auto; PS1_TRUE_COLOR / PS1_DITHER likewise).
  std::string true_color_name;
  std::string dither_name;
  g_baseSpeed = parseSpeed(std::getenv("PS1_SPEED"), 1.0);
  g_ffSpeed = parseSpeed(std::getenv("PS1_FF_SPEED"), 4.0);
  if (std::getenv("PS1_FF_SPEED")) { // fast forward is 2x, 3x, 4x or 8x
    const double want = g_ffSpeed;
    g_ffSpeed = ps1::input::snapFastForwardSpeed(want);
    if (g_ffSpeed != want)
      fmt::print(stderr, "[speed] PS1_FF_SPEED {} is now {} (choices: 2, 3, 4, 8)\n", want,
                 g_ffSpeed);
  }
  if (const char *e = std::getenv("PS1_SKIP_INTRO"))
    g_skipIntro = *e && std::strcmp(e, "0") != 0;
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      config_path = argv[++i];
    } else if (arg == "--data" && i + 1 < argc) {
      data_dir = argv[++i]; // everything the game writes goes here (g_dataDir)
    } else if (arg.rfind("--data=", 0) == 0) {
      data_dir = arg.substr(7);
    } else if (arg == "--game" && i + 1 < argc) {
      explicit_disc_path = argv[++i]; // the disc image to play, as PS1_DISC
    } else if (arg.rfind("--game=", 0) == 0) {
      explicit_disc_path = arg.substr(7);
    } else if (std::string(argv[i]) == "--log-level" && i + 1 < argc) {
      // "info" or "info,dma=trace,cd=debug" (runtime/debug/log_level.h)
      ps1::log::Filter f = ps1::log::filter();
      std::string err;
      if (!f.parse(argv[++i], &err))
        fmt::print(stderr, "[log] --log-level: {}\n", err);
      ps1::log::setFilter(f);
    } else if (std::string(argv[i]) == "--renderer" && i + 1 < argc) {
      renderer_name = argv[++i];
    } else if (std::string(argv[i]) == "--filter" && i + 1 < argc) {
      filter_name = argv[++i];
    } else if (std::string(argv[i]) == "--signal" && i + 1 < argc) {
      signal_name = argv[++i];
    } else if (std::string(argv[i]) == "--fullscreen") {
      display_mode_name = "fullscreen";
    } else if (std::string(argv[i]) == "--windowed") {
      display_mode_name = "windowed";
    } else if (std::string(argv[i]) == "--scaling" && i + 1 < argc) {
      scaling_name = argv[++i];
    } else if (std::string(argv[i]) == "--true-color") {
      true_color_name = "on";
    } else if (std::string(argv[i]) == "--no-true-color") {
      true_color_name = "off";
    } else if (std::string(argv[i]) == "--dither" && i + 1 < argc) {
      dither_name = argv[++i];
    } else if (std::string(argv[i]) == "--speed" && i + 1 < argc) {
      g_baseSpeed = parseSpeed(argv[++i], 1.0);
    } else if (std::string(argv[i]) == "--skipintro") {
      g_skipIntro = true;
    } else if (std::string(argv[i]) == "--debug") {
      g_debug = true;
    } else if (std::string(argv[i]) == "--first-boot") {
      g_forceFirstBoot = true; // the First Boot menu, even when done or --debug
    } else if (input_path.empty()) {
      input_path = argv[i];
    } else if (explicit_disc_path.empty()) {
      explicit_disc_path = argv[i];
    }
  }

  if (config_path.empty() && input_path.empty())
    config_path = default_config;
  if (config_path.empty() && input_path.empty()) {
    std::cerr << "No ELF/EXE path provided (via argument or --config)\n";
    return 1;
  }

  // The data folder (g_dataDir): --data, else RECOMPLAUNCHER_DATA. Paths given
  // relative to the starting folder are made absolute first, then the data
  // folder becomes the working folder.
  if (data_dir.empty())
    if (const char *e = std::getenv("RECOMPLAUNCHER_DATA"); e && *e)
      data_dir = e;
  if (!data_dir.empty()) {
    namespace fs = std::filesystem;
    std::error_code ec;
    g_installDir = executableDir();
    if (g_installDir.empty())
      g_installDir = fs::current_path(ec);
    // A relative path that exists from where we started is kept as such;
    // otherwise a relative config is the release's own, beside the executable.
    auto anchor = [&](std::string &p, bool fromInstallDir) {
      if (p.empty())
        return;
      const fs::path q = fs::u8path(p);
      if (!q.is_relative())
        return;
      if (fs::exists(q, ec))
        p = fs::absolute(q, ec).string();
      else if (fromInstallDir)
        p = (g_installDir / q).string();
    };
    anchor(config_path, true);
    anchor(explicit_disc_path, false);
    anchor(input_path, false);
    const fs::path dir = fs::absolute(fs::u8path(data_dir), ec);
    fs::create_directories(dir, ec);
    fs::current_path(dir, ec);
    if (ec) {
      fmt::print(stderr, "[data] can't use the data folder {}: {}\n", dir.string(), ec.message());
      return 1;
    }
    g_dataDir = fs::current_path(ec);
    fs::create_directories(g_dataDir / "texture_packs", ec); // where players put packs
    fmt::print("[data] data folder {} (release files from {})\n", g_dataDir.string(),
               g_installDir.string());
  }

  if (g_skipIntro)
    recomp_set_flag("skipintro", true);
  if (const char *e = std::getenv("PS1_DEBUG"))
    g_debug = g_debug || (*e && std::strcmp(e, "0") != 0);
  if (g_debug)
    recomp_set_flag("debug", true); // PS1_WARP (vs_warp.cpp) and other debug tools
  if (g_debug && !config_path.empty()) {
    std::string text;
    if (std::FILE *f = std::fopen(config_path.c_str(), "rb")) {
      char buf[4096];
      for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
        text.append(buf, n);
      std::fclose(f);
    }
    std::vector<std::string> errors;
    g_cheats = ps1::debug::Cheats::fromToml(text, errors);
    for (const auto &e : errors)
      fmt::print(stderr, "[debug] {}\n", e);
    if (const char *names = std::getenv("PS1_CHEATS"))
      for (const auto &n : g_cheats.enable(names))
        fmt::print(stderr, "[debug] unknown cheat '{}'\n", n);
    std::string on;
    for (const auto &c : g_cheats.list())
      on += fmt::format(" {}{}", c.name, c.enabled ? "*" : "");
    fmt::print("[debug] debug mode; cheats (* on):{}\n", on.empty() ? " none" : on);
  }

  // If only a TOML config is provided, read paths from it
  if (input_path.empty() && !config_path.empty()) {
    try {
      auto cfg = toml::parse(config_path);
      if (cfg.contains("disc")) {
        auto &disc = toml::find(cfg, "disc");
        if (disc.contains("exe_path")) {
          input_path = toml::find<std::string>(disc, "exe_path");
          exe_from_config = true;
        }
        if (disc.contains("cue_path"))
          config_disc_path = toml::find<std::string>(disc, "cue_path");
        // Any image format (BIN/CUE, CHD, ECM, CCD, MDS, PBP, CSO, CDI, ISO).
        if (disc.contains("image"))
          config_disc_path = toml::find<std::string>(disc, "image");
      }
    } catch (const std::exception &e) {
      fmt::print(stderr, "Failed to parse config: {}\n", e.what());
      return 1;
    }
  }
  if (input_path.empty()) {
    std::cerr << "No ELF/EXE path provided (via argument or --config)\n";
    return 1;
  }
  fmt::print("ps1Runtime -- PS1 Hardware Simulation (Full Integration)\n");
  loadGameControls(config_path);
  g_baselineBindings = g_bindings;
  loadControls();
  loadSettingsFile(config_path);
  applyStartupSkips();
  if (const char *s = std::getenv("PS1_VOLUME")) {
    char *end = nullptr;
    const double v = std::strtod(s, &end);
    if (end != s) // unparseable: keep the setting, not silence
      g_volume = volumeFromUnit(v);
  }
  applyStorageChest();
  warnReservedKeys();
  // Screen filter: --filter, then PS1_FILTER, override controls.toml.
  {
    auto &fs = ps1::gpu::filterSettings();
    if (filter_name.empty())
      if (const char *e = std::getenv("PS1_FILTER"))
        filter_name = e;
    ps1::gpu::ScreenFilter f;
    if (!filter_name.empty()) {
      if (ps1::gpu::parseScreenFilter(filter_name, f))
        fs.set(f);
      else
        fmt::print(stderr, "[display] unknown filter '{}' (none, bilinear, scanlines, crt, lcd)\n",
                   filter_name);
    }
    // A number from 0 to 1, or the setting keeps its value (with a warning).
    auto unitEnv = [](const char *name, std::atomic<float> &out) {
      const char *e = std::getenv(name);
      if (!e)
        return;
      char *end = nullptr;
      const float v = std::strtof(e, &end);
      if (end != e && *end == '\0' && v >= 0.0f && v <= 1.0f)
        out.store(v, std::memory_order_relaxed);
      else
        fmt::print(stderr, "[display] {}: expected a number from 0 to 1, got '{}'\n", name, e);
    };
    unitEnv("PS1_SCANLINES", fs.scanlineStrength);
    unitEnv("PS1_CRT_CURVATURE", fs.crtCurvature);
    unitEnv("PS1_CRT_GLOW", fs.crtGlow);
    // PS1_OVERSCAN=on/off overrides controls.toml.
    if (const char *e = std::getenv("PS1_OVERSCAN")) {
      bool on = false;
      if (ps1::gpu::parseOnOff(e, on))
        fs.overscan.store(on, std::memory_order_relaxed);
      else
        fmt::print(stderr, "[display] PS1_OVERSCAN: expected on or off, got '{}'\n", e);
    }
    // PS1_BRIGHTNESS (-1..1) and PS1_GAMMA (0.5..2) override controls.toml.
    auto rangeEnv = [](const char *name, std::atomic<float> &out, float lo, float hi) {
      const char *e = std::getenv(name);
      if (!e)
        return;
      char *end = nullptr;
      const float v = std::strtof(e, &end);
      if (end != e && *end == '\0' && v >= lo && v <= hi)
        out.store(v, std::memory_order_relaxed);
      else
        fmt::print(stderr, "[display] {}: expected a number from {} to {}, got '{}'\n", name, lo,
                   hi, e);
    };
    rangeEnv("PS1_BRIGHTNESS", fs.brightness, ps1::gpu::kBrightnessMin, ps1::gpu::kBrightnessMax);
    rangeEnv("PS1_GAMMA", fs.gamma, ps1::gpu::kGammaMin, ps1::gpu::kGammaMax);
    // PS1_BFI=off|full|beam, PS1_BFI_BOOST=0|25|50 and
    // PS1_CLASSIC_FRAMERATE=0|1 override controls.toml (frame_pacing.h).
    if (const char *e = std::getenv("PS1_BFI")) {
      ps1::gpu::BfiMode m;
      if (ps1::gpu::parseBfiMode(e, m))
        fs.bfi.store(static_cast<int>(m), std::memory_order_relaxed);
      else
        fmt::print(stderr, "[display] PS1_BFI: expected off, full or beam, got '{}'\n", e);
    }
    if (const char *e = std::getenv("PS1_BFI_BOOST")) {
      const int b = std::atoi(e);
      fs.bfiBoost.store(b == 25 || b == 50 ? b : 0, std::memory_order_relaxed);
    }
    // PS1_FRAME_CAP=display|60|90|120|144|240 overrides frame_cap.
    if (const char *e = std::getenv("PS1_FRAME_CAP")) {
      const int c = std::strcmp(e, "display") == 0 ? 0 : std::atoi(e);
      if (c == 0 && std::strcmp(e, "display") != 0 && std::strcmp(e, "0") != 0)
        fmt::print(stderr, "[display] PS1_FRAME_CAP: expected display, 60, 90, 120, 144 or 240, got '{}'\n", e);
      else
        fs.frameCap.store(ps1::gpu::snapFrameCap(c), std::memory_order_relaxed);
    }
    if (const char *e = std::getenv("PS1_CLASSIC_FRAMERATE"))
      fs.classicFramerate.store(*e && std::strcmp(e, "0") != 0, std::memory_order_relaxed);
    // Video signal: --signal, then PS1_SIGNAL; an unknown name keeps the
    // setting.
    if (signal_name.empty())
      if (const char *e = std::getenv("PS1_SIGNAL"))
        signal_name = e;
    ps1::gpu::VideoSignal sig;
    if (!signal_name.empty()) {
      if (ps1::gpu::parseVideoSignal(signal_name, sig))
        fs.setSignal(sig);
      else
        fmt::print(stderr,
                   "[display] unknown signal '{}' (rgb, component, svideo, composite, rf)\n",
                   signal_name);
    }
    fmt::print("[display] filter: {} (F3 / Shift+F3 cycle; F4 scanline strength {:.2f}; "
               "F5 CRT curvature {:.1f}); signal: {} (F6 / Shift+F6 cycle)\n",
               ps1::gpu::screenFilterName(fs.current()),
               fs.scanlineStrength.load(std::memory_order_relaxed),
               fs.crtCurvature.load(std::memory_order_relaxed),
               ps1::gpu::videoSignalName(fs.currentSignal()));
    // Window mode and scaling: the command line, then PS1_DISPLAY_MODE /
    // PS1_SCALING (the test tools set windowed), override controls.toml.
    if (display_mode_name.empty())
      if (const char *e = std::getenv("PS1_DISPLAY_MODE"))
        display_mode_name = e;
    ps1::gpu::WindowMode wm;
    if (!display_mode_name.empty()) {
      if (ps1::gpu::parseWindowMode(display_mode_name, wm))
        fs.setWindowMode(wm);
      else
        fmt::print(stderr, "[display] unknown display mode '{}' (fullscreen, windowed)\n",
                   display_mode_name);
    }
    if (scaling_name.empty())
      if (const char *e = std::getenv("PS1_SCALING"))
        scaling_name = e;
    ps1::gpu::Scaling sc;
    if (!scaling_name.empty()) {
      if (ps1::gpu::parseScaling(scaling_name, sc)) {
        fs.setScaling(sc);
        if (ps1::gpu::isRetiredStretch(scaling_name))
          fmt::print("[display] scaling 'stretch' no longer exists (the picture never scales "
                     "one axis only); using fit\n");
      } else {
        fmt::print(stderr, "[display] unknown scaling '{}' (integer, fit)\n", scaling_name);
      }
    }
    // Colour depth and dithering: the command line, then PS1_TRUE_COLOR /
    // PS1_DITHER, override controls.toml.
    if (true_color_name.empty())
      if (const char *e = std::getenv("PS1_TRUE_COLOR"))
        true_color_name = e;
    bool tc = false;
    if (!true_color_name.empty()) {
      if (ps1::gpu::parseOnOff(true_color_name, tc))
        fs.trueColor.store(tc, std::memory_order_relaxed);
      else
        fmt::print(stderr, "[display] true colour: expected on or off, got '{}'\n",
                   true_color_name);
    }
    if (dither_name.empty())
      if (const char *e = std::getenv("PS1_DITHER"))
        dither_name = e;
    ps1::gpu::DitherMode dm;
    if (!dither_name.empty()) {
      if (ps1::gpu::parseDitherMode(dither_name, dm))
        fs.setDither(dm);
      else
        fmt::print(stderr, "[display] unknown dither mode '{}' (auto, on, off)\n", dither_name);
    }
    // PS1_DITHERING=original|high_res: the Settings menu's Dithering choice
    // (sets all the colour options, so it clears PS1_TRUE_COLOR / PS1_DITHER).
    if (const char *e = std::getenv("PS1_DITHERING"); e && *e) {
      ps1::gpu::DitherStyle st;
      if (ps1::gpu::parseDitherStyle(e, st))
        fs.setDitherStyle(st);
      else
        fmt::print(stderr, "[display] PS1_DITHERING: expected original or "
                           "high_res, got '{}'\n", e);
    }
    fmt::print("[display] colour: {}; dithering: {}, {}\n",
               fs.trueColor.load(std::memory_order_relaxed) ? "true colour" : "15-bit",
               ps1::gpu::ditherModeName(fs.currentDither()),
               ps1::gpu::ditherStyleName(fs.currentDitherStyle()));
  }
  // [fast_forward] settings; PS1_FF_SPEED still overrides for test runs.
  if (!std::getenv("PS1_FF_SPEED"))
    g_ffSpeed = g_bindings.fastForwardSpeed;
  g_fastForwardMute = g_bindings.fastForwardMute;
  g_promptMode = static_cast<int>(g_bindings.prompts.mode);
  printPadBindings();

  // Initialize all hardware subsystems

  // Core
  ps1::Memory memory;
  ps1::gpu::GPU gpu;
  g_gpu = &gpu;
  // The title menu's own SETTINGS entry paints its label into VRAM (vs_title.cpp).
  vs_title_set_vram_access(
      [] { return reinterpret_cast<const uint16_t *>(g_gpu->getVRAM()); },
      [](int x, int y, int w, int h, const uint16_t *words) {
        g_gpu->writeVramWords(x, y, w, h, words);
      });
  gpu.setDither(ps1::gpu::filterSettings().currentDither());
  gpu.setTrueColor(ps1::gpu::filterSettings().trueColor.load(std::memory_order_relaxed));
  gpu.setHiResDither(ps1::gpu::filterSettings().hiResDither.load(std::memory_order_relaxed));
  if (const char *e = std::getenv("PS1_TEXTURE_FILTER"); e && *e) // off|bilinear (tests, captures)
    ps1::gpu::filterSettings().textureFilter.store(std::string_view(e) == "bilinear",
                                                   std::memory_order_relaxed);
  gpu.setTextureFilter(ps1::gpu::filterSettings().textureFilter.load(std::memory_order_relaxed));
  // What draws the picture above 1x: the graphics card or the CPU.
  if (const char *e = std::getenv("PS1_GPU_REPLAY"); e && *e) // 0|1 (tests, captures)
    ps1::gpu::filterSettings().gpuRenderer.store(std::string_view(e) != "0",
                                                 std::memory_order_relaxed);
  gpu.setGpuReplay(ps1::gpu::filterSettings().gpuRenderer.load(std::memory_order_relaxed));
  if (const char *e = std::getenv("PS1_DOWNSAMPLE"); e && *e) // 0|1 (tests, captures)
    ps1::gpu::filterSettings().downsample.store(std::string_view(e) == "1",
                                                std::memory_order_relaxed);
  // Internal resolution (settings.toml [display] internal_resolution, or
  // PS1_INTERNAL_RES=1..4): polygons are also drawn at that scale into a
  // shadow buffer, which the presenters show (docs/notes/hardware-renderer.md,
  // increments 1-2). Startup only. Default 1x.
  {
    int n = ps1::gpu::filterSettings().internalRes.load(std::memory_order_relaxed);
    if (const char *e = std::getenv("PS1_INTERNAL_RES"); e && *e) {
      const int v = std::atoi(e);
      if (v >= 1 && v <= 4) {
        n = v;
        // The Settings row shows the scale this run uses.
        ps1::gpu::filterSettings().internalRes.store(n, std::memory_order_relaxed);
      }
      else
        fmt::print(stderr, "[display] PS1_INTERNAL_RES: expected 1..4, got '{}'\n", e);
    }
    if (n >= 2 && n <= 4) {
      gpu.setInternalRes(n);
      fmt::print(stderr, "[display] internal resolution {}x\n", n);
    }
    ps1::prof::init();
    if (ps1::prof::on())
      gpu.setHiResTiming(true); // the shadow pass's own counter feeds PS1_PROFILE
    if (const char *e = std::getenv("PS1_PRESENT_TIMING"); e && *e && std::strcmp(e, "0") != 0)
      gpu.setHiResTiming(true);
    // Geometry (settings.toml [display] geometry = "clean" | "original", or
    // PS1_PGXP=1/0): Clean draws GTE-projected polygons with sub-pixel
    // vertices and perspective-correct texturing in the N x / wide pictures.
    if (const char *e = std::getenv("PS1_PGXP"); e && *e)
      ps1::gpu::filterSettings().preciseGeometry.store(std::strcmp(e, "0") != 0,
                                                       std::memory_order_relaxed);
    const bool clean = ps1::gpu::filterSettings().preciseGeometry.load(std::memory_order_relaxed);
    gpu.setPreciseGeometry(clean);
    if (n >= 2)
      fmt::print(stderr, "[display] geometry: {}\n", clean ? "clean" : "original");
  }
  // Widescreen (settings.toml [display] aspect_ratio, or PS1_ASPECT=16:9 etc.;
  // docs/notes/hardware-renderer.md, increment 7). Startup only. Default 4:3.
  // PS1_TAG_OVERLAY=1 (debug, increment 6) tints the picture by what drew
  // it: green 3D (GTE output), magenta 2D.
  {
    auto a = static_cast<ps1::gpu::AspectRatio>(
        ps1::gpu::filterSettings().aspectRatio.load(std::memory_order_relaxed));
    if (const char *e = std::getenv("PS1_ASPECT"); e && *e) {
      ps1::gpu::AspectRatio v;
      if (ps1::gpu::parseAspect(e, v)) {
        a = v;
        ps1::gpu::filterSettings().aspectRatio.store(static_cast<int>(a),
                                                     std::memory_order_relaxed);
      } else {
        fmt::print(stderr, "[display] PS1_ASPECT: expected 4:3, 16:9, 16:10 or 21:9, got '{}'\n",
                   e);
      }
    }
    if (const char *e = std::getenv("PS1_CUTSCENES_43"); e && *e) {
      const bool on = std::strcmp(e, "0") != 0;
      ps1::gpu::filterSettings().cutscene43.store(on, std::memory_order_relaxed);
      fmt::print(stderr, "[display] 4:3 cutscenes: {}\n", on ? "on" : "off");
    }
    if (const char *e = std::getenv("PS1_TAG_OVERLAY"); e && *e && std::strcmp(e, "0") != 0) {
      gpu.setTagOverlay(true);
      fmt::print(stderr, "[display] 3D/2D tag overlay on (green 3D, magenta 2D)\n");
    }
    gpu.setEdgeWrap(g_edgeWrap);
    ps1::gpu::setWidescreen(a);
    if (ps1::gpu::widescreenOn()) {
      gpu.setWidescreen(ps1::gpu::wideWidth());
      fmt::print(stderr, "[display] widescreen {} ({} wide)\n", ps1::gpu::aspectName(a),
                 ps1::gpu::wideWidth());
    }
  }
  // Texture dump and replacement (runtime/gpu/texture_replace.h):
  // PS1_TEXTURE_DUMP=1 (or the debug menu) writes each texture the game
  // samples to game_assets/texture_dump/ (PS1_TEXTURE_DUMP_DIR); the pack is
  // settings.toml [display] texture_pack, or PS1_TEXTURE_PACK (a name in
  // texture_packs/ or assets/texture_packs/, or a folder path; "none").
  {
    auto &tex = ps1::gpu::texrep::controller();
    if (const char *e = std::getenv("PS1_TEXTURE_DUMP_DIR"); e && *e)
      tex.setDumpDir(e);
    if (const char *e = std::getenv("PS1_TEXTURE_DUMP"); e && *e && std::strcmp(e, "0") != 0)
      tex.setDump(true);
    // settings.toml texture_packs (enabled, in priority order); the old
    // single texture_pack migrates to "enabled and first". The env var takes
    // one pack or several ("a|b", first wins) in place of the file.
    const bool haveNew = g_settings.has("display", "texture_packs") ||
                         g_settings.has("display", "texture_pack_order");
    std::vector<std::string> packs = ps1::gpu::texrep::makePackList(
                                         g_settings.getString("display", "texture_pack_order", ""),
                                         g_settings.getString("display", "texture_packs", ""),
                                         g_settings.getString("display", "texture_pack", ""),
                                         ps1::gpu::texrep::Controller::listPacks(), haveNew)
                                         .active();
    if (const char *e = std::getenv("PS1_TEXTURE_PACK"))
      packs = ps1::gpu::texrep::splitPacks(e);
    tex.setPacks(packs);
    if (!tex.packs().empty())
      fmt::print(stderr, "[texpack] texture packs: {}\n",
                 ps1::gpu::texrep::joinPacks(tex.packs()));
  }
  ps1::spu::SPU spu;
  ps1::DMA dma;
  ps1::InterruptController irqCtrl;
  ps1::Timers timers;
  ps1::input::InputController input;
  configureRumble(input.rumble());
  ps1::mdec::MDEC mdec;
  ps1::cdrom::CdromController cdromCtrl;
  ps1::cdrom::VirtualFs fs;

  // Bind emuptr<T> to this Memory instance so hand-written HLE bodies
  // (psyq_hle.cpp etc.) resolve PS1 addresses through the live RAM buffer.
  ps1::emuptr_set_ram(memory.ramPtr());

  // Wire Memory I/O routing
  memory.setGPU(&gpu);
  memory.setSPU(&spu);
  memory.setDMA(&dma);
  memory.setCDROM(&cdromCtrl);
  memory.setInput(&input);

  // Back both memory card slots with files, so a save survives the run.
  // Default location is `memcards/` beside the config; `[paths] memcard_dir`
  // overrides it, and PS1_MEMCARD_DIR overrides both (test runs use a fresh
  // directory, so saves don't change what the title screen offers).  A
  // missing file is created from a freshly formatted card.
  {
    std::filesystem::path cardDir;
    if (!memcardDirFor(config_path, cardDir))
      return 1;
    std::error_code ec;
    std::filesystem::create_directories(cardDir, ec);
    g_cardDir = cardDir; // the Settings menu looks for Modern chest halves there
    // Save states: savestates/ beside the memory-card folder, or
    // PS1_STATE_DIR (test runs keep theirs apart).
    if (const char *e = std::getenv("PS1_STATE_DIR"); e && *e)
      g_stateDir = e;
    else
      g_stateDir = (std::filesystem::absolute(cardDir, ec).parent_path() / "savestates").string();
    if (const char *e = std::getenv("PS1_STATE_SLOT"); e && *e)
      g_stateSlot.store(std::clamp(std::atoi(e), 0, ps1::savestate::kSlots - 1));
    // Bug reports go beside the memory-card folder (bug_reports/), or where
    // PS1_BUG_REPORT_DIR says.
    // last_played.log goes there too (PS1_LOG_DIR overrides).
    if (const char *e = std::getenv("PS1_LOG_DIR"); e && *e)
      ps1::debug::setLastPlayedDir(e);
    else
      ps1::debug::setLastPlayedDir(cardDir.parent_path().string());
    if (const char *e = std::getenv("PS1_BUG_REPORT_DIR"); e && *e)
      g_bugReports.setRoot(e);
    else
      g_bugReports.setRoot(cardDir.parent_path() / "bug_reports");
    g_bugReports.onDone = [](bool ok, const std::filesystem::path &dir) {
      ps1::gpu::osd().showBanner(ok ? ps1::gpu::OsdBanner::ReportSaved
                                    : ps1::gpu::OsdBanner::ReportFailed,
                                 ok ? 3000 : 5000);
      if (ok)
        fmt::print("[bugreport] saved {} (banner: BUG REPORT SAVED, folder {})\n", dir.string(),
                   dir.filename().string());
      else
        fmt::print(stderr, "[bugreport] FAILED to write a report under {}\n",
                   g_bugReports.root().string());
    };
    // The 50-slot list (vs_savelist.cpp) mounts card<N>.mcd, N = 1..10, in
    // port 1 as it needs them; port 2 is then empty.
    psyq_savelist_set_card_dir(cardDir.string());
    const bool saveList = recomp_flag("savelist");
    for (int slot = 0; slot < 2; ++slot) {
      const auto file = cardDir / fmt::format("card{}.mcd", slot + 1);
      auto &card = input.getMemoryCard(slot);
      if (slot == 1 && saveList) {
        // card2.mcd is slots 6-10, mounted in port 1 when needed: no second
        // MemoryCard may back the same file.
        card.setPresent(false);
        continue;
      }
      if (card.attachFile(file.string()))
        fmt::print("[MemCard] slot {} -> {}\n", slot + 1, file.string());
      else
        fmt::print(stderr, "[MemCard] slot {}: could not use {}\n", slot + 1,
                   file.string());
    }
  }
  memory.setMDEC(&mdec);
  memory.setTimers(&timers);
  memory.setInterruptController(&irqCtrl);

  // Wire DMA to devices
  dma.setMemory(&memory);
  dma.setGPU(&gpu);
  dma.setSPU(&spu);
  dma.setCDROM(&cdromCtrl);
  dma.setIrqCallback([&irqCtrl] { irqCtrl.raiseInterrupt(ps1::IRQ_DMA); });
  dma.setMDEC(&mdec);

  // Wire CDROM to VirtualFS
  cdromCtrl.attachVirtualFs(&fs);

  // Wire XA-ADPCM from CDROM -> SPU
  cdromCtrl.setXaCallback([&spu](const int16_t *samples, uint32_t count) {
    spu.pushXaSamples(samples, count);
  });

  // CPU Context
  recomp_context ctx;
  ctx.reset();
  ctx.mem = &memory;
  // Initialize Stack Pointer ($sp / r29) to top of 2MB Main RAM (KSEG0)
  ctx.r[29] = 0x801FFFF0;

  // BIOS
  ps1::bios::Bios bios(ctx, fs, memory);
  ctx.bios = &bios;
  bios.setGPU(&gpu);
  bios.setInputController(&input);
  bios.setCdromController(&cdromCtrl);
  bios.setDma(&dma);
  bios.setInterruptController(&irqCtrl);
  if (!std::getenv("PS1_CD_NO_YIELD_DELIVER")) // A/B switch while this is new
    bios.setCdDeliver(cdromCtrl.deliveryHintFlag(), [&cdromCtrl] { cdromCtrl.deliverIfDue(); });
  // PS1_CD_OVERRUN_DIAG=1: libcd stream state at each dropped sector (Vagrant
  // Story addresses: 0x80039C24 last-sector DMA pending, 0x80039C14 deferred
  // read, 0x800325DC last StCdInterrupt result, 0x80039C0C/08 expected
  // sector/frame).
  if (std::getenv("PS1_CD_OVERRUN_DIAG"))
    cdromCtrl.setOverrunHook([&memory, &irqCtrl](uint32_t lba) {
      const uint8_t *ram = memory.ramPtr();
      auto w = [ram](uint32_t a) {
        uint32_t v;
        std::memcpy(&v, ram + (a & 0x1FFFFF), 4);
        return v;
      };
      fmt::print(stderr,
                 "[cd-overrun] lba={} pend={} defer={} res={} sec={} frame={} istat=0x{:X}\n",
                 lba, w(0x80039C24), w(0x80039C14), w(0x800325DC), w(0x80039C0C),
                 w(0x80039C08), irqCtrl.readIStat());
    });

  // `[input] first_person_flag = "0x..."`: a guest byte that is non-zero while
  // the game is in its first-person view; the right stick then drives the
  // d-pad instead of the camera shoulders (host_bindings.h).
  uint32_t firstPersonFlag = 0;
  // `[input] rumble_actuator_addr = "0x..."`: the guest pair of bytes (small
  // motor, large motor) the game's libpad would send with each pad poll.
  uint32_t rumbleActuators = 0;
  // `[prompt_icons]`: where the game keeps its button icons in VRAM; our own
  // (assets/icons) are painted over them (runtime/gpu/icon_swap.h).
  ps1::gpu::IconSwap iconSwap;
  // Game-specific runtime options: `[runtime]` in the --config TOML.
  if (!config_path.empty()) {
    try {
      auto cfg = toml::parse(config_path);
      if (cfg.contains("prompt_icons") && !(std::getenv("PS1_PROMPTS") &&
                                            std::string(std::getenv("PS1_PROMPTS")) == "off")) {
        const auto &pi = toml::find(cfg, "prompt_icons");
        const auto &page = toml::find(pi, "page");
        const auto &clut = toml::find(pi, "clut");
        iconSwap.setPage(static_cast<int>(page.at(0).as_integer()),
                         static_cast<int>(page.at(1).as_integer()),
                         static_cast<int>(clut.at(0).as_integer()),
                         static_cast<int>(clut.at(1).as_integer()));
        for (const auto &s : toml::find(pi, "slots").as_array()) {
          ps1::gpu::IconSlot slot;
          slot.tx = static_cast<int>(s.at("at").at(0).as_integer());
          slot.ty = static_cast<int>(s.at("at").at(1).as_integer());
          slot.w = static_cast<int>(s.at("size").at(0).as_integer());
          slot.h = static_cast<int>(s.at("size").at(1).as_integer());
          slot.button = ps1::input::padButtonFromName(s.at("button").as_string());
          slot.inlineStyle = s.contains("inline") && s.at("inline").as_boolean();
          slot.stockCrc = static_cast<uint32_t>(s.at("stock_crc").as_integer());
          if (s.contains("palette")) { // a fixed palette (`palettes`), not the page CLUT
            const auto &pal = toml::find(pi, "palettes", std::string(s.at("palette").as_string())).as_array();
            std::array<uint16_t, 16> p{};
            for (size_t i = 0; i < p.size() && i < pal.size(); ++i)
              p[i] = static_cast<uint16_t>(pal[i].as_integer());
            slot.palette = p;
          }
          iconSwap.addSlot(slot);
        }
        if (pi.contains("clut_crc"))
          iconSwap.setClutGuard(static_cast<uint32_t>(toml::find(pi, "clut_crc").as_integer()));
        if (pi.contains("clut_colours"))
          for (const auto &[family, entries] : toml::find(pi, "clut_colours").as_table()) {
            std::map<int, uint16_t> colours;
            for (const auto &[k, v] : entries.as_table()) {
              int entry = 0;
              uint16_t colour = 0;
              std::string err;
              if (v.is_integer() && ps1::gpu::parseClutColour(k, v.as_integer(), entry, colour, err))
                colours[entry] = colour;
              else
                fmt::print(stderr, "[Config] prompt_icons.{} skipped: {}\n", family,
                           err.empty() ? "colour '" + k + "' is not a number" : err);
            }
            iconSwap.setClutColours(family, std::move(colours));
          }
        const std::vector<std::string> dirs = iconDirCandidates();
        std::string err = "no assets/icons directory found";
        bool loaded = false;
        for (const auto &d : dirs)
          if (std::filesystem::exists(d + "/icons.toml")) {
            loaded = iconSwap.load(d, err);
            fmt::print("[Config] prompt icons: {} ({} slots){}\n", d,
                       toml::find(pi, "slots").as_array().size(),
                       loaded ? "" : " -- " + err);
            break;
          }
        if (!loaded)
          fmt::print(stderr, "[Config] prompt icons off: {}\n", err);
      }
      if (cfg.contains("input")) {
        const auto &in = toml::find(cfg, "input");
        if (in.contains("first_person_flag")) {
          firstPersonFlag = static_cast<uint32_t>(
              std::stoul(toml::find<std::string>(in, "first_person_flag"), nullptr, 16));
          fmt::print("[Config] first-person flag at 0x{:08X}: right stick = d-pad there\n",
                     firstPersonFlag);
        }
        if (in.contains("rumble_actuator_addr")) {
          rumbleActuators = static_cast<uint32_t>(
              std::stoul(toml::find<std::string>(in, "rumble_actuator_addr"), nullptr, 16));
          fmt::print("[Config] rumble actuators at 0x{:08X}\n", rumbleActuators);
        }
      }
      if (cfg.contains("runtime")) {
        const auto &rt = toml::find(cfg, "runtime");
        if (rt.contains("native_irq") && toml::find<bool>(rt, "native_irq")) {
          bios.setNativeIrq(true);
          if (!std::getenv("PS1_CD_NO_YIELD_DELIVER"))
            cdromCtrl.setGatedDelivery(true); // INT1 only via the yield-point hook
          fmt::print("[Config] native_irq: interrupts go to the game's own libetc handler\n");
        }
        // Fast loading: plain data reads deliver ~2800 sectors/s; movies and
        // XA audio keep the drive's real rate. PS1_FAST_LOAD=0/1 overrides.
        bool fast = rt.contains("fast_load") && toml::find<bool>(rt, "fast_load");
        if (const char *e = std::getenv("PS1_FAST_LOAD"); e && *e)
          fast = std::strcmp(e, "0") != 0;
        if (fast) {
          cdromCtrl.setFastLoad(true);
          fmt::print("[Config] fast_load: data reads at ~2800 sectors/s\n");
        }
      }
      // [load_turbo]: see LoadTurboConfig. PS1_LOAD_TURBO=<speed|0> overrides.
      // Parsed whole into a local: a half-read table (no gate) could turbo
      // during play, so any error leaves the turbo off.
      if (cfg.contains("load_turbo")) {
        try {
          const auto &lt = toml::find(cfg, "load_turbo");
          LoadTurboConfig c;
          auto u32 = [&](const char *k) { return readConfigU32(lt, "load_turbo", k); };
          auto num = [](const toml::value &x) {
            if (x.is_string())
              if (auto n = ps1::parseConfigU32(x.as_string()))
                return *n;
            if (!x.is_integer() || x.as_integer() < 0 || x.as_integer() > 0xFFFFFFFF)
              throw std::runtime_error("expected a 32-bit integer");
            return static_cast<uint32_t>(x.as_integer());
          };
          auto list = [&](const char *k) {
            std::vector<uint32_t> v;
            if (lt.contains(k))
              for (const auto &x : toml::find(lt, k).as_array())
                v.push_back(num(x));
            return v;
          };
          if (lt.contains("speed")) {
            const auto &v = toml::find(lt, "speed");
            const double s =
                v.is_integer() ? static_cast<double>(v.as_integer()) : v.as_floating();
            c.speed = s <= 0.0 ? 0.0 : std::clamp(s, 1.0, 64.0);
          }
          c.busyWord = u32("busy_word");
          c.stateByte = u32("state_byte");
          c.busyStates = list("busy_states");
          c.gateWord = u32("gate_word");
          c.tickWord = u32("tick_u16");
          c.gateValues = list("gate_values");
          if (lt.contains("module_words"))
            for (const auto &w : toml::find(lt, "module_words").as_array()) {
              const auto &pair = w.as_array();
              if (pair.size() != 2)
                throw std::runtime_error("module_words: expected [address, value] pairs");
              c.moduleWords.emplace_back(num(pair[0]), num(pair[1]));
            }
          g_loadTurboCfg = std::move(c);
        } catch (const std::exception &e) {
          g_loadTurboCfg = LoadTurboConfig{};
          fmt::print(stderr, "[load_turbo] config error, turbo off: {}\n", e.what());
        }
      }
      if (const char *e = std::getenv("PS1_LOAD_TURBO"); e && *e)
        g_loadTurboCfg.speed = std::strcmp(e, "0") == 0 ? 0.0 : parseSpeed(e, 0.0);
      if (!g_loadTurboCfg.busyWord && !g_loadTurboCfg.stateByte)
        g_loadTurboCfg.speed = 0.0; // nothing to detect a load with
      if (g_loadTurboCfg.speed > 0.0)
        fmt::print("[Config] load_turbo: {}x while loading; sound stays real time\n",
                   g_loadTurboCfg.speed);
    } catch (const std::exception &e) {
      fmt::print(stderr, "Failed to read [runtime] from config: {}\n", e.what());
    }
  }

  // Enable display (GP1 0x03, val=0): mirrors what the real BIOS does during boot.
  // reset() leaves bit 23 = 1 (display off) per hardware spec.
  gpu.writeGP1(0x03000000);

  // PsyQ HLE layer wiring
  // Phase 2 (2.1 .. 2.4) moved every per-game BSS address into the
  // process-wide `psyq_state()` singleton.  All HleConfig now carries are
  // the GP0/GP1 writers and a callback drain hook -- no addresses.
  {
    ps1::psyq::HleConfig hleCfg;
    hleCfg.drainCallbacks      = [&bios]() { bios.drainPendingCallbacks(); };
    hleCfg.writeGP0            = [&gpu](uint32_t w) { gpu.writeGP0(w); };
    hleCfg.writeGP1            = [&gpu](uint32_t w) { gpu.writeGP1(w); };
    hleCfg.deliverVBlankEvent  = [&bios]() { bios.triggerVBlankEvent(); };
    ps1::psyq::configure(hleCfg);
    psyq_registry_init_defaults();
    psyq_register_rayman_boot();
  }

  // Wire CDROM interrupt callback -> BIOS cross-thread queue (Phase 3.3).
  // The callback fires from `cdromCtrl.tick()` (the VBlank pump's CD slices)
  // and from `cdromCtrl.writeRegister()`, both on the game thread now; the
  // mutex-protected queue predates that and still guards any other caller.
  // `drainCdromEventQueue` pops and dispatches on the game thread (from
  // `drainPendingCallbacks` and `hle_libcd_CdSync`).
  cdromCtrl.setInterruptCallback(
      [&bios](uint8_t intType) { bios.queueCdromEvent(intType); });

  // Initialize SDL2

  // Controller buttons by position: without this, SDL2 reports a Nintendo
  // pad's buttons by their labels (A = the right button). Bindings assume
  // positions; `nintendo_swap` in controls.toml restores the label layout.
  SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
  // Real pixels on scaled Windows desktops (handhelds often run at 150%):
  // without this, Windows reports a smaller desktop and stretches the
  // window's image, so integer scaling would be neither integer nor sharp.
  SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
  // Use the exe's embedded icon (resource id 1) for the window, big and small.
  SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
  SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
    fmt::print(stderr, "SDL_Init failed: {}\n", SDL_GetError());
    return 1;
  }
  // The last run crashed? Offer to report it (opt-in, docs/notes/crash-reports.md).
  if (const std::string lp = ps1::debug::lastPlayedPath(); !lp.empty())
    ps1::debug::offerCrashReport(std::filesystem::path(lp).parent_path() / "crashes");
  SDL_AddEventWatch(&appEventWatch, nullptr); // background pause (mobile)
  applyTouchControls();

  // Initialize renderer (creates window + OpenGL context)
  // Vulkan by default, OpenGL as the fallback (see makePresenter).
  std::unique_ptr<ps1::gpu::Presenter> presenter =
      ps1::gpu::makePresenter(gpu, renderer_name, "Itinerant Tale");
  if (!presenter) {
    fmt::print(stderr, "Failed to initialize a presenter (Vulkan or OpenGL)!\n");
    SDL_Quit();
    return 1;
  }
  ps1::gpu::Presenter &renderer = *presenter;
  g_hostWindow = renderer.window();
  g_secondScreen.setMode(configuredDualScreen(), g_hostWindow);
  g_hideMinimap.store(configuredHideMinimap(), std::memory_order_relaxed);

  // Window size: `PS1_WINDOW_SCALE` times the presenters' 800x600 (default
  // 2 = 1600x1200, user request: 800x600 was too small to play in),
  // kept 4:3 and inside 90% of the desktop's usable area. The test tools set
  // 1; their captures are the PS1-resolution image either way.
  if (SDL_Window *w = renderer.window()) {
    double scale = 2.0;
    if (const char *s = std::getenv("PS1_WINDOW_SCALE")) {
      char *end = nullptr;
      const double v = std::strtod(s, &end);
      if (end != s) // unparseable: keep the default
        scale = std::max(0.25, v);
    }
    g_windowUserScale = scale;
    // `PS1_WINDOW_PLACE=left-third` (the test tools' default): fit the window
    // in the left third of the desktop and put it there, so test runs stay
    // out of the way of whoever is using the machine.
    const char *place = std::getenv("PS1_WINDOW_PLACE");
    const bool leftThird = place && std::strcmp(place, "left-third") == 0;
    g_windowLeftThird = leftThird;
    SDL_Rect usable{};
    const bool haveUsable =
        SDL_GetDisplayUsableBounds(std::max(0, SDL_GetWindowDisplayIndex(w)), &usable) == 0 &&
        usable.w > 0 && usable.h > 0;
    const auto ws = windowSizeFor(w, scale, leftThird, &g_windowDpiScale);
    const int ww = ws.w, wh = ws.h;
    {
      // Window icon (all platforms; Windows also has the exe resource).
      SDL_Surface *ico = SDL_CreateRGBSurfaceWithFormatFrom(
          const_cast<unsigned char *>(kAppIcon64), 64, 64, 32, 64 * 4, SDL_PIXELFORMAT_RGBA32);
      if (ico) {
        SDL_SetWindowIcon(w, ico);
        SDL_FreeSurface(ico);
        fmt::print("[display] window icon set (64x64)\n");
      } else {
        fmt::print(stderr, "[display] window icon failed: {}\n", SDL_GetError());
      }
    }
#if !defined(__ANDROID__) // Android: the window is the screen (SDL would report this size)
    SDL_SetWindowSize(w, ww, wh);
#endif
    if (leftThird && haveUsable) {
      // Below the title bar, which SDL's position excludes.
      int top = 0;
      SDL_GetWindowBordersSize(w, &top, nullptr, nullptr, nullptr);
      SDL_SetWindowPosition(w, usable.x, usable.y + std::max(top, 0));
    } else {
      SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    // The presenters create the window hidden, so full screen starts full
    // screen with no windowed flash. The windowed size above is what
    // F11 / Alt+Enter returns to.
    if (ps1::gpu::filterSettings().currentWindowMode() == ps1::gpu::WindowMode::Fullscreen &&
        !applyWindowMode(w, ps1::gpu::WindowMode::Fullscreen))
      ps1::gpu::filterSettings().setWindowMode(ps1::gpu::WindowMode::Windowed);
    // PS1_NO_FOCUS=1 (the test tools' default): show the window without
    // activating it, so test runs never take focus from the user's window.
    if (const char *nf = std::getenv("PS1_NO_FOCUS"); nf && *nf && std::strcmp(nf, "0") != 0) {
      SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "1");
#if defined(_WIN32)
      // The hint alone isn't enough on Windows (seen 2026-12-08: the window
      // still became the foreground one): WS_EX_NOACTIVATE keeps it from ever
      // activating, by showing or by a click. Test windows take no real input.
      // WS_EX_APPWINDOW keeps it on the taskbar (NOACTIVATE alone hides it).
      SDL_SysWMinfo wm;
      SDL_VERSION(&wm.version);
      if (SDL_GetWindowWMInfo(w, &wm)) {
        HWND hwnd = wm.info.win.window;
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
                          GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_APPWINDOW);
      }
#endif
      fmt::print("[display] no-focus: the window never takes focus (PS1_NO_FOCUS)\n");
    }
    SDL_ShowWindow(w);
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
    fmt::print("[display] {}, {} scaling ({}x{} pixels; F11 / Alt+Enter: full screen, F7: "
               "scaling)\n",
               ps1::gpu::windowModeName(ps1::gpu::filterSettings().currentWindowMode()),
               ps1::gpu::scalingName(ps1::gpu::filterSettings().currentScaling()), pw, ph);
  }

  // SDL2 Audio
  g_spu = &spu;
  setupSpuTrace(spu);
  // The SDL callback mixes ~23 ms at a time: place each register write at its
  // moment within that window, so key-ons keep their spacing.
  spu.setRealtimeScheduling(true);
  SDL_AudioSpec desired{}, obtained{};
  desired.freq = 44100;
  desired.format = AUDIO_S16SYS;
  desired.channels = 2;
  desired.samples = 1024;
  desired.callback = audioCallback;

  SDL_AudioDeviceID audioDevice =
      SDL_OpenAudioDevice(nullptr, 0, &desired, &obtained, 0);
  if (audioDevice > 0) {
    SDL_PauseAudioDevice(audioDevice, 0); // Start playback
    fmt::print("[Audio] SDL2 audio: {}Hz, {} ch, {} samples/buffer\n",
               obtained.freq, obtained.channels, obtained.samples);
  } else {
    fmt::print(stderr, "[Audio] Warning: could not open audio: {}\n",
               SDL_GetError());
  }

  // SDL2 GameController
  // Every pad is opened, at start-up and when plugged in later: any of them
  // drives port 1, and the prompts follow whichever was used last.
  std::vector<SDL_GameController *> gamepads;
  for (int i = 0; i < SDL_NumJoysticks(); i++) {
    if (SDL_IsGameController(i)) {
      if (SDL_GameController *pad = SDL_GameControllerOpen(i)) {
        gamepads.push_back(pad);
        announceController(pad);
      }
    }
  }

  // The player's game files (runtime/cdrom/game_files.h): PS1_DISC, the
  // command line's disc, the DISC folder of the install root, settings.toml
  // [disc] path (saved by the game-files page or a find), the default (the
  // config's [disc] image, or the image beside a .boot.exe; PS1_DISC_DEFAULT
  // replaces it, for testing "not found"), then a sweep of the install
  // folder. The First Boot menu's stills come from it too.
  g_gameFilesDb = loadDumpDb(config_path);
  if (const char *e = std::getenv("PS1_DISC_VERIFY"))
    g_discVerifyOnChoose = std::strcmp(e, "0") != 0;
  ps1::cdrom::GameFilesCandidates discCandidates;
  // Test and scripted runs (they can't show the game-files page: an input
  // script, lockstep, PS1_AUTO_CROSS or PS1_FIRST_BOOT=0) keep the old
  // lookup: the config's image (or the saved one), existence only, so a
  // populated DISC/ or another image in the tree can't change what they
  // run. PS1_INSTALL_ROOT turns DISC/ and the sweep on for them.
  const bool lookupScripted = [] {
    for (const char *n : {"PS1_INPUT_SCRIPT", "PS1_STEP", "PS1_AUTO_CROSS"})
      if (const char *e = std::getenv(n); e && *e)
        return true;
    if (const char *e = std::getenv("PS1_FIRST_BOOT"); e && *e) {
      const std::string v = e;
      return v == "0" || v == "false" || v == "off" || v == "no";
    }
    return false;
  }();
  const char *rootEnv = std::getenv("PS1_INSTALL_ROOT");
  const bool rootGiven = rootEnv && *rootEnv;
  // Only a game that names its known dumps looks in DISC/ and sweeps.
  if (g_gameFilesDb && (!lookupScripted || rootGiven)) {
    std::filesystem::path exeDir;
    if (char *base = SDL_GetBasePath()) {
      exeDir = std::filesystem::u8path(base);
      SDL_free(base);
    } else {
      exeDir = std::filesystem::current_path();
    }
    discCandidates.installRoot = ps1::cdrom::installRoot(exeDir, rootGiven ? rootEnv : "");
  }
  if (const char *e = std::getenv("PS1_DISC"); e && *e)
    discCandidates.env = e;
  discCandidates.commandLine = explicit_disc_path;
  discCandidates.settings = g_settings.getString("disc", "path", "");
  discCandidates.fallback = config_disc_path;
  if (discCandidates.fallback.empty() && input_path.ends_with(".boot.exe"))
    discCandidates.fallback = input_path.substr(0, input_path.size() - 9);
  else if (discCandidates.fallback.empty() &&
           (input_path.ends_with(".bin") || input_path.ends_with(".cue") ||
            input_path.ends_with(".chd") || input_path.ends_with(".ecm")))
    discCandidates.fallback = input_path;
  if (const char *e = std::getenv("PS1_DISC_DEFAULT"); e && *e)
    discCandidates.fallback = e;
  ps1::cdrom::GameFilesProbe discProbe;
  // Scripted runs without PS1_INSTALL_ROOT: existence only, as before.
  const bool checkImages = !lookupScripted || rootGiven;
  discProbe.valid = [checkImages](const std::filesystem::path &p) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec))
      return false;
    if (!checkImages)
      return true;
    // IfSized: an ECM still indexing isn't waited for (its end is checked
    // by the background verifier instead).
    const auto check = ps1::cdrom::checkGameFiles(
        p, g_gameFilesDb ? &*g_gameFilesDb : nullptr, ps1::cdrom::EndCheck::IfSized);
    if (!check.ok)
      fmt::print("[disc] skipped {}: {}\n", p.string(), check.message);
    else if (check.deferred)
      fmt::print("[disc] {}: still indexing; end of disc checked in the background\n",
                 p.filename().string());
    return check.ok;
  };
  const auto lookupStart = std::chrono::steady_clock::now();
  const ps1::cdrom::GameFilesResolution disc =
      ps1::cdrom::resolveGameFiles(discCandidates, discProbe);
  {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - lookupStart)
                        .count();
    std::string sweep;
    if (disc.sweep.ran)
      sweep = fmt::format("; swept {} entries, {} checked{}{}", disc.sweep.entries,
                          disc.sweep.checks, disc.sweep.timedOut ? ", out of time" : "",
                          disc.sweep.capped ? ", capped" : "");
    if (!discCandidates.installRoot.empty())
      fmt::print("[disc] install root: {}\n", discCandidates.installRoot.generic_string());
    fmt::print("[disc] game files {} {}: {} ({} ms{})\n", disc.found ? "found by" : "not found;",
               ps1::cdrom::gameFilesSourceName(disc.source), disc.path, ms, sweep);
  }
  g_firstBootDisc = disc.path;
  // A find in DISC/ or by the sweep is remembered as [disc] path.
  if (disc.found && (disc.source == ps1::cdrom::GameFilesSource::DiscFolder ||
                     disc.source == ps1::cdrom::GameFilesSource::Sweep)) {
    std::error_code ec;
    const auto abs = std::filesystem::absolute(disc.path, ec);
    g_firstBootDisc = (ec ? std::filesystem::path(disc.path) : abs).lexically_normal().string();
    if (g_settings.getString("disc", "path", "") != g_firstBootDisc) {
      g_settings.set("disc", "path", g_firstBootDisc);
      saveSettingsFile();
      fmt::print("[disc] saved as settings.toml [disc] path\n");
    }
  }

  chooseLanguage(disc.found ? g_firstBootDisc : std::string());

  // The First Boot menu, before the guest starts (so before any logo): on a
  // first run, or with --first-boot / PS1_FIRST_BOOT=1. Debug runs and
  // scripted ones (PS1_INPUT_SCRIPT, lockstep, PS1_AUTO_CROSS; the test tools
  // also set PS1_FIRST_BOOT=0) skip it without marking it done.
  //
  // Its game-files page comes first whenever the game files are missing or
  // aren't the right game, even after First Boot is done or under --debug;
  // scripted runs stop with an error instead (they must never wait on it).
  {
    ps1::FirstBootGate gate;
    gate.forced = g_forceFirstBoot;
    if (const char *e = std::getenv("PS1_FIRST_BOOT"); e && *e) {
      const std::string v = e;
      if (v == "0" || v == "false" || v == "off" || v == "no")
        gate.disabled = true;
      else
        gate.forced = true;
    }
    gate.debug = g_debug;
    auto envSet = [](const char *name) {
      const char *e = std::getenv(name);
      return e && *e;
    };
    gate.scripted = envSet("PS1_INPUT_SCRIPT") || envSet("PS1_STEP") || envSet("PS1_AUTO_CROSS");
    gate.done = g_settings.firstBootDone();
    const bool interactive = !gate.scripted && !gate.disabled;

    std::optional<std::string> filesProblem; // why the game-files page is needed
    // A game whose config names its known dumps ([disc] known_dumps) needs
    // its disc; for others a missing default image only warns, as before.
    const bool discRequired = disc.source != ps1::cdrom::GameFilesSource::None &&
                              (g_gameFilesDb || disc.source != ps1::cdrom::GameFilesSource::Default);
    const bool explicitDisc = disc.source == ps1::cdrom::GameFilesSource::Env ||
                              disc.source == ps1::cdrom::GameFilesSource::CommandLine;
    std::error_code fileEc;
    if (discRequired) {
      if (!disc.found && !explicitDisc && std::filesystem::is_regular_file(disc.path, fileEc)) {
        // A saved or default image that's there but failed the check.
        filesProblem =
            ps1::cdrom::checkGameFiles(disc.path, g_gameFilesDb ? &*g_gameFilesDb : nullptr)
                .message;
#if defined(__ANDROID__)
      } else if (!disc.found) {
        // No DISC folder, no paths (a stale /proc/self/fd/N means nothing):
        // the system picker is the way in.
        filesProblem = ps1::ui::tr("game_files.no_disc_android");
#endif
      } else if (!disc.found && !explicitDisc && !discCandidates.installRoot.empty() &&
                 disc.source != ps1::cdrom::GameFilesSource::Settings) {
        // Looked everywhere: point the player at DISC/.
        filesProblem = ps1::ui::tr("game_files.no_disc_found");
      } else if (!disc.found) {
        filesProblem =
            ps1::ui::tr("game_files.not_found",
                        {{"path", std::filesystem::path(disc.path).generic_string()}});
      } else if (interactive && explicitDisc) { // 2..5 were checked already
        const auto check = ps1::cdrom::checkGameFiles(
            disc.path, g_gameFilesDb ? &*g_gameFilesDb : nullptr,
            ps1::cdrom::EndCheck::IfSized);
        if (!check.ok)
          filesProblem = check.message;
      }
    }
    if (filesProblem && !interactive) {
      fmt::print(stderr,
                 "[disc] ERROR: no game files: {} (from {}). Put the image in DISC/, or "
                 "set PS1_DISC or the config's [disc] image; a scripted run can't ask for "
                 "them\n",
                 *filesProblem, ps1::cdrom::gameFilesSourceName(disc.source));
      if (audioDevice > 0)
        SDL_CloseAudioDevice(audioDevice);
      for (SDL_GameController *pad : gamepads)
        SDL_GameControllerClose(pad);
      renderer.destroy();
      SDL_Quit();
      return 1;
    }
    if (filesProblem)
      fmt::print(stderr, "[disc] game files needed ({}): {}\n",
                 ps1::cdrom::gameFilesSourceName(disc.source), *filesProblem);
    const bool showFirstBoot = ps1::shouldShowFirstBoot(gate);
    if (showFirstBoot || filesProblem) {
      GameFilesNeed need;
      if (filesProblem) {
        need.message = *filesProblem;
        // Not found after the whole lookup: start in DISC/.
        need.startDir = !disc.found && !discCandidates.installRoot.empty() &&
                                disc.source != ps1::cdrom::GameFilesSource::Settings &&
                                disc.source != ps1::cdrom::GameFilesSource::Env &&
                                disc.source != ps1::cdrom::GameFilesSource::CommandLine
                            ? discCandidates.installRoot / "DISC"
                            : std::filesystem::path(disc.path).parent_path();
      }
      if (!runFirstBoot(renderer, gamepads, filesProblem ? &need : nullptr, showFirstBoot)) {
        if (audioDevice > 0)
          SDL_CloseAudioDevice(audioDevice);
        for (SDL_GameController *pad : gamepads)
          SDL_GameControllerClose(pad);
        renderer.destroy();
        SDL_Quit();
        return 0;
      }
    }
    // The aspect chosen on First Boot starts with the game: the guest has not
    // run yet, so the wide buffers and the GTE squeeze can still be set. A
    // usable PS1_ASPECT (non-empty and parsing: the start-up test) wins.
    const bool aspectEnv = [] {
      const char *e = std::getenv("PS1_ASPECT");
      ps1::gpu::AspectRatio v;
      return e && *e && ps1::gpu::parseAspect(e, v);
    }();
    if (showFirstBoot && !aspectEnv) {
      const auto a = static_cast<ps1::gpu::AspectRatio>(
          ps1::gpu::filterSettings().aspectRatio.load(std::memory_order_relaxed));
      if (a != ps1::gpu::widescreen()) {
        ps1::gpu::setWidescreen(a);
        gpu.setWidescreen(ps1::gpu::wideWidth());
        fmt::print("[display] aspect ratio {} ({} wide) from First Boot\n", ps1::gpu::aspectName(a),
                   ps1::gpu::wideWidth());
        applyTouchControls(); // the touch buttons follow the picture's width
        // Windowed: the window takes the wide picture's size, as at start-up.
        if (g_hostWindow && ps1::gpu::filterSettings().currentWindowMode() ==
                                ps1::gpu::WindowMode::Windowed) {
          const auto ws = windowSizeFor(g_hostWindow, g_windowUserScale, g_windowLeftThird,
                                        &g_windowDpiScale);
          SDL_SetWindowSize(g_hostWindow, ws.w, ws.h);
          if (!g_windowLeftThird)
            SDL_SetWindowPosition(g_hostWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
          fmt::print("[display] window {}x{} for the wide picture\n", ws.w, ws.h);
        }
      }
    }
    if (!showFirstBoot && !gate.done) {
      fmt::print("[firstboot] skipped ({}); not marked done\n",
                 gate.debug ? "debug" : gate.scripted ? "scripted run" : "PS1_FIRST_BOOT=0");
    }
  }

  // The player's disc image: resolved above (and maybe chosen on the
  // game-files page).
  // (The image beside a .boot.exe keeps its own branch below: mounted, not
  // verified.)
  const bool besideBootExe = disc.source == ps1::cdrom::GameFilesSource::Default &&
                             config_disc_path.empty() && input_path.ends_with(".boot.exe") &&
                             g_firstBootDisc == disc.path;
  if (!besideBootExe)
    explicit_disc_path = g_firstBootDisc;
  // Checks the mounted disc against the known-good dumps ([disc]
  // known_dumps): its identity now, the full hash on a background thread
  // (cached per image file in game_assets/disc_verify.txt).
  ps1::cdrom::BackgroundVerifier discVerifier;
  auto checkDisc = [&](const std::string &imagePath) {
    std::string dbPath;
    bool verify = true;
    if (!config_path.empty()) {
      try {
        auto cfg = toml::parse(config_path);
        if (cfg.contains("disc")) {
          auto &disc = toml::find(cfg, "disc");
          dbPath = toml::find_or<std::string>(disc, "known_dumps", "");
          verify = toml::find_or<bool>(disc, "verify", true);
        }
      } catch (const std::exception &) {
      }
    }
    if (const char *e = std::getenv("PS1_DISC_VERIFY"))
      verify = std::strcmp(e, "0") != 0;
    if (dbPath.empty() || !fs.image())
      return;
    std::string err;
    auto db = ps1::cdrom::DumpDb::load(dbPath, &err);
    if (!db) {
      fmt::print(stderr, "[disc] can't read the known-dump table: {}\n", err);
      return;
    }
    const auto id = [&] {
      auto lock = fs.lockImage();
      return ps1::cdrom::identify(*fs.image());
    }();
    const bool known = id.filesystem && db->knowsSerial(id.serial);
    if (known)
      g_stateGame = id.serial; // save states name and check the game by it
    if (!id.filesystem || id.serial.empty())
      fmt::print(stderr,
                 "[disc] ERROR: {} is not a PlayStation game disc (no {}); {} "
                 "needs its own disc\n",
                 imagePath, id.filesystem ? "SYSTEM.CNF" : "ISO 9660 file system",
                 db->game);
    else if (!known)
      fmt::print(stderr, "[disc] ERROR: {} is {}, not {} (expected {})\n", imagePath,
                 id.serial, db->game, db->serialList());
    else
      fmt::print("[disc] {} ({})\n", db->game, id.serial);
    if (fs.image()->cooked())
      fmt::print(stderr,
                 "[disc] ERROR: {} has 2048-byte sectors: {}'s XA audio and "
                 "movie sectors are missing. Use a raw BIN/CUE or a CHD made "
                 "from one\n",
                 imagePath, db->game);
    g_dumpNoticeGame = db->game;
    g_dumpNoticeImage = std::filesystem::path(imagePath).filename().string();
    if (verify && known && !fs.image()->cooked())
      discVerifier.start(imagePath, std::move(*db),
                         std::filesystem::path("game_assets") / "disc_verify.txt");
  };

  // Auto-load corresponding Disc Image if running a extracted .boot.exe
  if (!explicit_disc_path.empty()) {
    // Disc image was explicitly provided as first argument
    if (fs.loadDisc(explicit_disc_path)) {
      fmt::print("[CDROM] Mounted disc image: {}\n", explicit_disc_path);
      checkDisc(explicit_disc_path);
    } else {
      fmt::print(stderr, "[CDROM] WARNING: Could not mount disc image: {}\n",
                 explicit_disc_path);
    }
  } else {
    std::string disc_path = input_path;
    if (disc_path.ends_with(".boot.exe")) {
      disc_path =
          disc_path.substr(0, disc_path.length() - 9); // strip ".boot.exe"
      if (fs.loadDisc(disc_path)) {
        fmt::print("[CDROM] Automatically mounted disc image: {}\n", disc_path);
      } else {
        fmt::print(
            stderr,
            "[CDROM] WARNING: Could not mount corresponding disc image: {}\n",
            disc_path);
      }
    } else if (disc_path.ends_with(".bin") || disc_path.ends_with(".cue") ||
               disc_path.ends_with(".chd") || disc_path.ends_with(".ecm")) {
      if (fs.loadDisc(disc_path)) {
        fmt::print("[CDROM] Mounted disc image: {}\n", disc_path);
        checkDisc(disc_path);
      }
    }
  }

  // Which release is this? A known Vagrant Story serial that isn't the base
  // (USA) release runs on the interpreter with generated/<serial>.toml as its
  // metadata and address table: the game code and every hook address
  // are the USA build's (runtime/release.h, docs/notes/international.md).
  // Another game, or no disc: the base release, nothing gated.
  if (fs.image()) {
    std::string serial;
    {
      auto lock = fs.lockImage();
      const auto id = ps1::cdrom::identify(*fs.image());
      if (id.filesystem)
        serial = id.serial; // a serial that isn't a VS release selects the base
    }
    std::string err;
    if (!ps1::release::select(serial, fromInstall("generated"), err))
      fmt::print(stderr, "[release] {}: {}\n", serial, err);
    const auto &rel = ps1::release::current();
    if (!serial.empty())
      fmt::print("[release] {} {} ({}, {}, {}){}\n", serial, rel.id, rel.name, rel.video,
                 rel.language, rel.base ? "" : "; interpreter, ported addresses only");
    // The debug cheats name USA RAM: on another release they follow its table.
    if (!rel.base && g_debug)
      for (const auto &n : g_cheats.remap([](uint32_t a) { return ps1::release::port(a); }))
        fmt::print(stderr, "[debug] cheat '{}' is off on {}: its address didn't port\n", n,
                   serial);
    // A PAL disc runs at 60 Hz unless the player chose 50 Hz (PS1_PAL50=0/1
    // overrides, for tests).
    g_palDisc = rel.video == "pal";
    bool pal50 = g_settings.getBool("display", "pal_50hz", false);
    if (const char *e = std::getenv("PS1_PAL50"); e && *e)
      pal50 = std::strcmp(e, "0") != 0;
    g_pal50Wanted.store(pal50, std::memory_order_relaxed);
    g_pal50.store(g_palDisc && pal50, std::memory_order_relaxed);
    // The "pal60" patch flag, set before the game thread starts (palRateUpdate
    // switches it from then on).
    recomp_set_flag("pal60", g_palDisc && !pal50);
    if (g_palDisc)
      fmt::print("[video] PAL disc runs at {} Hz\n", g_pal50.load() ? 50 : 60);
    // The Japanese disc: the menus draw kana and kanji in the disc's own font.
    if (rel.id == "jp")
      ps1::ui::useJpDiscFont(fs);
    {
      // LibCrypt (PAL): which sectors' subchannel Q a pressed disc has altered,
      // from an .sbi beside the image or the release's known key.
      // GetID's region letter follows the serial (SLES/SCES Europe, SLUS/SCUS America).
      if (serial.size() > 3 && serial[2] == 'E')
        cdromCtrl.setRegionLetter('E');
      else if (serial.size() > 3 && serial[2] == 'U')
        cdromCtrl.setRegionLetter('A');
      std::string src;
      auto lc = ps1::cdrom::libcrypt::sectorsFor(fs.imagePath(), serial, &src);
      if (!lc.empty()) {
        fmt::print("[libcrypt] {} modified sectors (from {})\n", lc.size(),
                   src == "sbi" ? "the .sbi file" : "the release's known key");
        cdromCtrl.setLibCryptSectors(std::move(lc));
      }
    }
    if (!rel.base) {
      // Config addresses are the USA build's: swap in this release's, and turn
      // a feature off when any address it needs didn't port.
      auto &c = g_loadTurboCfg;
      const uint32_t b = ps1::release::addr("load_turbo.busy_word", c.busyWord);
      const uint32_t st = ps1::release::addr("load_turbo.state_byte", c.stateByte);
      const uint32_t gt = ps1::release::addr("load_turbo.gate_word", c.gateWord);
      const uint32_t tick = ps1::release::addr("load_turbo.tick_u16", c.tickWord);
      bool ok = b && st && gt && c.moduleWords.size() == 2;
      std::vector<std::pair<uint32_t, uint32_t>> words;
      for (size_t i = 0; ok && i < c.moduleWords.size(); ++i) {
        const auto a = ps1::release::addr(fmt::format("load_turbo.module_word{}", i).c_str(),
                                          c.moduleWords[i].first);
        const auto v = ps1::release::addr(
            fmt::format("load_turbo.module_word{}.value", i).c_str(), c.moduleWords[i].second);
        ok = a && v;
        words.emplace_back(a, v);
      }
      if (ok) {
        c.busyWord = b, c.stateByte = st, c.gateWord = gt, c.tickWord = tick;
        c.moduleWords = std::move(words);
      } else if (c.speed > 0.0) {
        fmt::print(stderr, "[release] load turbo is off on {}: not ported\n", rel.serial);
        c = LoadTurboConfig{}; // and none of the USA words stay in use
      }
      if (firstPersonFlag)
        firstPersonFlag = ps1::release::addr("input.first_person_flag", firstPersonFlag);
      if (rumbleActuators) {
        // The pair is +8 of the game's port record (what func_80043034 hands
        // PadSetAct); the record's base is built by lui/addiu, so it ports.
        const uint32_t rec = ps1::release::addr("input.rumble_record", rumbleActuators - 8);
        rumbleActuators = rec ? rec + 8 : 0;
        if (!rumbleActuators)
          fmt::print(stderr, "[release] rumble is off on {}: the pad record did not port\n",
                     rel.serial);
      }
    }
  }

  // The boot EXE. With the config's exe_path (a dev copy, extracted/) and a
  // mounted disc that is one of the known dumps' releases ([disc]
  // known_dumps: the release the game code comes from), it is read from
  // the disc image itself, so the image alone is enough; the file is the
  // fallback. Another release, another game, or a game without a dump table
  // keeps the config's file. An EXE given on the command line is used as given.
  ps1recomp::ElfParser parser;
  bool exeLoaded = false;
  const bool discExeKnown = [&] {
    if (!exe_from_config || !fs.image() || !g_gameFilesDb)
      return false;
    auto lock = fs.lockImage();
    const auto id = ps1::cdrom::identify(*fs.image());
    return id.filesystem && g_gameFilesDb->knowsSerial(id.serial);
  }();
  if (exe_from_config && fs.image() && g_gameFilesDb && !discExeKnown)
    fmt::print(stderr, "[disc] the mounted disc isn't a known release; boot EXE from {}\n",
               input_path);
  if (discExeKnown) {
    if (auto bytes = fs.readBootExecutable()) {
      const size_t size = bytes->size();
      exeLoaded = parser.loadPsExeBytes(std::move(*bytes));
      if (exeLoaded)
        fmt::print("[disc] boot EXE read from the disc image ({} bytes)\n", size);
      else
        fmt::print(stderr, "[disc] the disc's boot EXE didn't load: {}\n", parser.getError());
    } else {
      fmt::print(stderr, "[disc] no boot EXE on the disc image; using {}\n", input_path);
    }
  }
  if (!exeLoaded && !parser.load(input_path)) {
    fmt::print(stderr, "Failed to load ELF: {}\n", parser.getError());
    renderer.destroy();
    SDL_Quit();
    return 1;
  }

  auto sections = parser.getSections();
  int loaded_sections = 0;
  for (const auto &sec : sections) {
    if ((sec.type == ps1recomp::SectionType::Text ||
         sec.type == ps1recomp::SectionType::Data) &&
        sec.data != nullptr) {
      uint32_t phys = ps1::Memory::toPhysical(sec.vaddr);
      if (phys < ps1::Memory::RAM_SIZE) {
        std::memcpy(memory.ramPtr() + phys, sec.data, sec.size);
        loaded_sections++;
      }
    }
  }
  fmt::print("Loaded {} sections into PS1 memory.\n", loaded_sections);

  // Apply [memory_init] pre-initialization
  // Some games need specific PS1 RAM locations pre-initialized before the
  // game code runs (e.g., PsyQ BSS pointer tables that CdInit would normally
  // set up but can't due to bootstrap timing in the HLE environment).
  if (!config_path.empty()) {
    try {
      auto cfg = toml::parse(config_path);
      if (cfg.contains("memory_init")) {
        auto &mi = toml::find(cfg, "memory_init");
        if (mi.is_table()) {
          for (const auto &[key, val] : mi.as_table()) {
            uint32_t addr = std::strtoul(key.c_str(), nullptr, 0);
            uint32_t data = 0;
            if (val.is_integer()) {
              data = static_cast<uint32_t>(val.as_integer());
            } else if (val.is_string()) {
              data = std::strtoul(val.as_string().c_str(), nullptr, 0);
            }
            uint32_t phys = ps1::Memory::toPhysical(addr);
            if (phys + 4 <= ps1::Memory::RAM_SIZE) {
              memory.write32(addr, data);
              fmt::print("[memory_init] 0x{:08X} = 0x{:08X}\n", addr, data);
            } else {
              fmt::print(stderr,
                         "[memory_init] WARN: address 0x{:08X} out of RAM range\n",
                         addr);
            }
          }
        }
      }
    } catch (const std::exception &e) {
      fmt::print(stderr, "[WARN] Failed to read memory_init from config: {}\n",
                 e.what());
    }
  }

  // Main Emulation Loop
  // Game code runs in a separate thread (it never returns).
  // Main thread handles SDL events + hardware ticking + rendering.

  uint32_t entryPoint = parser.getEntryPoint();
  fmt::print("Starting emulation... Entry Point: 0x{:08X}\n", entryPoint);

  // DEBUG: verify binary data integrity at known vtable addresses
  {
    uint32_t dbgAddrs[] = {0x800549BC, 0x8005499C, 0x800549A4, 0x800549A8};
    for (auto a : dbgAddrs) {
      uint32_t phys = ps1::Memory::toPhysical(a);
      if (phys + 4 <= ps1::Memory::RAM_SIZE) {
        uint32_t val = memory.read32(a);
        fmt::print("[DBG] 0x{:08X} = 0x{:08X}\n", a, val);
      }
    }
  }
  std::atomic<bool> gameRunning{true};
  // `gameFinished` = "shutdown requested" (set by main or game thread)
  // `gameThreadDone` = "game thread lambda has returned" (set only by game
  // thread). Splitting these avoids the UAF in shutdown: previously the
  // cleanup code set `gameFinished` to request shutdown, then waited
  // `while (!gameFinished)` -- which already returned true the instant after
  // the request -- so the wait exited immediately and the still-running
  // game thread was detach()ed, leaving it racing with `Bios::~Bios()`
  // destructing `cdEventQueue_`.  See ISSUES.md #1.
  std::atomic<bool> gameFinished{false};
  std::atomic<bool> gameThreadDone{false};
  uint64_t frameCount = 0;
  // Set once PS1_VRAM_DUMP_FRAME has been honoured, so the shutdown dump does
  // not overwrite the requested frame -- both write PS1_VRAM_DUMP_PATH, and
  // the shutdown VRAM is exactly the freshly-cleared state we are avoiding.
  bool frameDumpWritten = false;

  const uint32_t shotEvery =
      std::getenv("PS1_SHOT_EVERY")
          ? std::strtoul(std::getenv("PS1_SHOT_EVERY"), nullptr, 10)
          : 0;
  const uint32_t shotFrom =
      std::getenv("PS1_SHOT_FROM")
          ? std::strtoul(std::getenv("PS1_SHOT_FROM"), nullptr, 10)
          : 0;
  const std::string shotDir =
      std::getenv("PS1_SHOT_DIR") ? std::getenv("PS1_SHOT_DIR") : "/tmp/shots";
  uint32_t lastShotBucket = 0xFFFFFFFFu;
  // GPU replay of the high-res pass: its pictures are composed on the GPU,
  // so the presenter reads them back for the hires_* shots.
  if (shotEvery)
    gpu.setGpuReplayShots(true);

  uint32_t censusFrom = 0, censusTo = 0;
  bool censusStarted = false, censusWritten = false;
  if (const char *c = std::getenv("PS1_CENSUS")) {
    censusFrom = std::strtoul(c, nullptr, 10);
    if (const char *colon = std::strchr(c, ':'))
      censusTo = std::strtoul(colon + 1, nullptr, 10);
  }

  // The interpreter is the only CPU executor. It reads the metadata file (HLE
  // functions, entry hooks, idle loops, patches): `[runtime] cpu_metadata`,
  // else generated/vagrant_story_recomp.toml. docs/notes/interpreter.md.
  // (`[runtime] cpu` and PS1_CPU are no longer read.)
  {
    std::string metadata = "generated/vagrant_story_recomp.toml";
    if (!config_path.empty()) {
      try {
        auto cfg = toml::parse(config_path);
        if (cfg.contains("runtime")) {
          const auto &rt = toml::find(cfg, "runtime");
          if (rt.contains("cpu_metadata"))
            metadata = toml::find<std::string>(rt, "cpu_metadata");
        }
      } catch (const std::exception &e) {
        fmt::print(stderr, "[cpu] config: {}\n", e.what());
      }
    }
    if (!ps1::release::isBase()) {
      // Never the USA metadata on another release: without its table, no
      // metadata (no HLE replacements, patches or hooks).
      metadata = ps1::release::current().table;
      if (metadata.empty())
        fmt::print(stderr, "[cpu] no address table for {}: running without metadata\n",
                   ps1::release::current().serial);
    }
    metadata = fromInstall(metadata);
    if (!metadata.empty()) {
      std::string err;
      if (!ps1::interp::Interpreter::instance().loadMetadata(metadata, err))
        fmt::print(stderr, "[cpu] interpreter metadata {}: {} -- running without hooks\n",
                   metadata, err);
    }
    fmt::print("[cpu] executor: interp\n");
  }

  // BSS mirror addresses (per-game polling slots)
  // Phase 2.2 retired the per-game VBlank counter BSS slot in favor of
  // `psyq_state().vsyncCounter` (atomic).  PsyQ HLE reads the singleton.
  // BUT: guest MIPS code can poll the legacy BSS address
  // directly (`MEM_READ32(0x801CF2CC)` in Rayman) -- without a write-
  // through, those polls observe 0 forever and the game thread spins.
  //
  // `[bss_mirrors]` (TOML, optional) declares which BSS slots the VBlank
  // ticker should mirror.  When set, the thread does an atomic
  // `vsyncCounter` bump AND a `mem.write32(addr, counter)` so legacy
  // polling continues to work with the current architecture.
  uint32_t vblankCounterMirror = 0;
  uint32_t cdSyncMirror = 0;
  uint32_t cdReadyMirror = 0;
  if (!config_path.empty()) {
    try {
      auto cfg = toml::parse(config_path);
      if (cfg.contains("bss_mirrors")) {
        auto &mirrors = toml::find(cfg, "bss_mirrors");
        if (mirrors.is_table()) {
          auto readAddr = [&](const char *key) {
            return readConfigU32(mirrors, "bss_mirrors", key);
          };
          vblankCounterMirror = readAddr("vblank_counter");
          cdSyncMirror = readAddr("cd_sync_byte");
          cdReadyMirror = readAddr("cd_ready_byte");
          if (vblankCounterMirror != 0)
            fmt::print("[bss_mirrors] vblank_counter = 0x{:08X}\n",
                       vblankCounterMirror);
          if (cdSyncMirror != 0)
            fmt::print("[bss_mirrors] cd_sync_byte   = 0x{:08X}\n",
                       cdSyncMirror);
          if (cdReadyMirror != 0)
            fmt::print("[bss_mirrors] cd_ready_byte  = 0x{:08X}\n",
                       cdReadyMirror);
        }
      }
    } catch (const std::exception &e) {
      fmt::print(stderr, "Failed to parse config: {}\n", e.what());
      return 1;
    }

    // `[timing]` (TOML, optional): games that drive their frame delta off a
    // root counter register an IRQ callback that increments a word in their
    // own BSS.  This runtime models interrupts cooperatively and never fires
    // it, so the word stays frozen and every time-driven wait crawls.  These
    // two keys let the VSync HLE advance it at the right rate instead.
    try {
      auto cfg = toml::parse(config_path);
      if (cfg.contains("timing")) {
        auto &t = toml::find(cfg, "timing");
        auto readU32 = [&](const char *key) {
          return readConfigU32(t, "timing", key);
        };
        auto &st = ps1::psyq::psyq_state();
        st.rcntTickAddr = readU32("rcnt_tick_addr");
        st.rcntTicksPerVBlank = readU32("rcnt_ticks_per_vblank");
        st.gpuEnvAddr = ps1::release::addr("timing.gpu_env_addr", readU32("gpu_env_addr"));
        st.intrStackTop = readU32("intr_stack_top");
        if (t.contains("pal_ending_words"))
          for (const auto &w : toml::find(t, "pal_ending_words").as_array()) {
            const auto &pair = w.as_array();
            auto num = [](const toml::value &x) -> uint32_t {
              if (x.is_string())
                if (auto n = ps1::parseConfigU32(x.as_string()))
                  return *n;
              if (!x.is_integer() || x.as_integer() < 0 || x.as_integer() > 0xFFFFFFFF)
                throw std::runtime_error("pal_ending_words: expected 32-bit integers");
              return static_cast<uint32_t>(x.as_integer());
            };
            if (pair.size() != 2)
              throw std::runtime_error("pal_ending_words: expected [address, value] pairs");
            g_palEndingWords.emplace_back(num(pair[0]), num(pair[1]));
          }
        if (st.intrStackTop != 0)
          fmt::print("[timing] interrupt stack top at 0x{:08X}\n", st.intrStackTop);
        if (st.gpuEnvAddr != 0)
          fmt::print("[timing] libgpu env block at 0x{:08X}\n", st.gpuEnvAddr);
        if (st.rcntTickAddr != 0 && st.rcntTicksPerVBlank != 0)
          fmt::print("[timing] rcnt tick 0x{:08X} += {} per VBlank\n",
                     st.rcntTickAddr, st.rcntTicksPerVBlank);
      }
    } catch (const std::exception &e) {
      fmt::print(stderr, "Failed to parse config: {}\n", e.what());
      return 1;
    }
  }
  bios.setBssMirrors(cdSyncMirror, cdReadyMirror);

  // VBlank ticker thread
  // The game spins polling psyq_state().vsyncCounter (and PsyQ HLE wraps
  // VSync to read the same singleton).  This dedicated 60 Hz thread is
  // independent of SDL rendering, so the tick advances at the right rate
  // and the game's VSync wait exits quickly.
  //
  // Phase 3.2: this thread no longer calls `bios.triggerVBlankEvent()`
  // directly.  That call writes non-atomic state -- `drawSync.status[]`,
  // event-system flags, queued swap callback -- which was racing with the
  // game thread.  Instead we just bump the atomic counter and raise the
  // `vblankPending` flag; `hle_VSync`, running on the game thread, drains
  // the flag at the end of its wait and runs `triggerVBlankEvent` there.
  // `gpu.snapshotDisplayBuffer` and `bios.updatePadBuffers` stay here --
  // they own their own thread safety (renderer double-buffer / atomic
  // pad state) and are out of scope for 3.2.
  //
  // BSS mirror (`vblankCounterMirror`): when set via `[bss_mirrors]`, also
  // write-through to a PS1 RAM address so guest MIPS code that polls
  // the legacy slot directly keeps working -- see comment block above.
  const bool watchGlobals = std::getenv("PS1_WATCH_GLOBALS") != nullptr;
  const uint32_t autoStartVsync =
      std::getenv("PS1_AUTO_START")
          ? std::strtoul(std::getenv("PS1_AUTO_START"), nullptr, 10)
          : 0;
  const uint32_t autoStartHold =
      std::getenv("PS1_AUTO_START_HOLD")
          ? std::strtoul(std::getenv("PS1_AUTO_START_HOLD"), nullptr, 10)
          : 8;
  // `PS1_AUTO_CROSS=<period>` taps X every <period> VBlanks. Menus advance on
  // X, so an unattended run otherwise sits on the first screen that waits for
  // it -- which reads as a hang but is the game doing exactly what it should.
  const uint32_t autoCrossEvery =
      std::getenv("PS1_AUTO_CROSS")
          ? std::strtoul(std::getenv("PS1_AUTO_CROSS"), nullptr, 10)
          : 0;
  // `PS1_AUTO_CROSS=<period>,<until>` stops at VBlank <until>, so an input
  // script can take over (menus, where a stray X would pick an entry).
  const uint32_t autoCrossUntil = [] {
    const char *e = std::getenv("PS1_AUTO_CROSS");
    const char *comma = e ? std::strchr(e, ',') : nullptr;
    return comma ? static_cast<uint32_t>(std::strtoul(comma + 1, nullptr, 10)) : 0xFFFFFFFFu;
  }();
  // `PS1_METRICS=<period>` prints a per-<period>-VBlank delta panel: how many
  // yield points the guest code hit, how many reached the drain slow
  // path, how many were refused as re-entrant, and where dispatched callback
  // time actually went.  One run answers "is the drain the bottleneck", "is a
  // callback being dispatched in a burst" and "which callback is slow" at
  // once, instead of one hypothesis per rebuild.
  // Named apart from PS1_METRICS, which metrics.cpp already reads as the
  // output path for the shutdown JSON.
  const bool inputTrace = std::getenv("PS1_INPUT_TRACE") != nullptr;
  const bool canary = std::getenv("PS1_CANARY") != nullptr;
  // The globals the corruption hits live around 0x80060000; grab 16 KB there.
  constexpr uint32_t kCanaryBase = 0x80054000u;
  constexpr uint32_t kCanarySize = 0x10000u;
  const uint32_t metricsEvery =
      std::getenv("PS1_DRAIN_METRICS")
          ? std::strtoul(std::getenv("PS1_DRAIN_METRICS"), nullptr, 10)
          : 0;
  // `PS1_INPUT_SCRIPT="600:down,wait:0x800F51C0=0,+30:cross"` -- scripted
  // presses at fixed VBlanks, after RAM conditions, or relative to the step
  // before (runtime/input/input_script.h). A scripted run is repeatable, so a
  // screenshot taken after a press is evidence about that press rather than
  // about when a human hit the key.
  ps1::input::InputScript inputScript;
  if (const char *scriptEnv = std::getenv("PS1_INPUT_SCRIPT")) {
    std::vector<std::string> errors;
    // `@path`: read the script from a file (an environment variable is capped
    // at 32767 characters on Windows, too little for a long repeated pattern).
    std::string scriptText = scriptEnv;
    if (scriptText.size() > 1 && scriptText[0] == '@') {
      std::ifstream sf(scriptText.substr(1), std::ios::binary);
      scriptText.assign(std::istreambuf_iterator<char>(sf), {});
      while (!scriptText.empty() && (scriptText.back() == 10 || scriptText.back() == 13))
        scriptText.pop_back();
    }
    inputScript = ps1::input::InputScript::parse(
        ps1::input::InputScript::forRelease(scriptText, ps1::release::isBase()), &errors);
    // The scripts' RAM markers are USA addresses: other releases get theirs
    // (the steps' text, and so the log, stays as written).
    if (!ps1::release::isBase()) {
      bool moved = false;
      inputScript.remapAddresses([&](uint32_t a) {
        const char *unported = nullptr;
        const uint32_t r = ps1::release::scriptAddr(a, &unported);
        if (unported)
          fmt::print(stderr, "[script] {} isn't ported to this release: left at 0x{:08X}\n",
                     unported, a);
        moved |= r != a;
        return r;
      });
      if (moved)
        fmt::print(stderr, "[script] RAM markers moved to {}'s addresses\n",
                   ps1::release::current().serial);
    }
    for (const auto &e : errors)
      fmt::print(stderr, "[script] ignored {}\n", e);
    for (const auto &st : inputScript.steps())
      fmt::print(stderr, "[script] step {}\n", st.text);
  }
  // `PS1_STEP=<dir>`: lockstep control through the FIFOs <dir>/obs and
  // <dir>/cmd, which the client creates and opens in that order (see
  // runtime/step_control.h).  Time then advances only on a `step` command.
  std::unique_ptr<std::ofstream> stepOut;
  std::unique_ptr<std::ifstream> stepIn;
  std::unique_ptr<ps1::StepControl> step;
  // In lockstep mode the host's keyboard/pad feed this shadow instead of the
  // game; the client reads it with `hostpad` and decides what to send.
  ps1::input::InputController hostShadow;
  ps1::input::HeldButtons held;
  if (const char *dir = std::getenv("PS1_STEP")) {
    stepOut = std::make_unique<std::ofstream>(std::string(dir) + "/obs");
    stepIn = std::make_unique<std::ifstream>(std::string(dir) + "/cmd");
    if (!*stepOut || !*stepIn) {
      fmt::print(stderr, "PS1_STEP: cannot open {}/obs and {}/cmd\n", dir, dir);
      return 1;
    }
    // Busy polls per VBlank in loops that never call VSync (see
    // step_control.h); `PS1_STEP_SPIN` overrides it.
    const char *spin = std::getenv("PS1_STEP_SPIN");
    step = std::make_unique<ps1::StepControl>(
        *stepIn, *stepOut,
        ps1::StepControl::Hooks{
            [&](uint32_t a) { return memory.read32(a); },
            [&](uint32_t a, uint32_t v) { memory.write32(a, v); },
            [&](const std::string &p) { return ps1::gpu::writeVramPpm(gpu, p.c_str()); },
            [&input, held = uint16_t{0}](uint16_t mask) mutable {
              input.release(held, 0);
              input.press(mask, 0);
              held = mask;
            },
            [&](uint32_t addr, uint32_t len) {
              // FNV-1a over guest RAM, wrapping inside the 2 MB.
              const uint8_t *ram = memory.ramPtr();
              uint64_t h = 1469598103934665603ull;
              for (uint32_t i = 0; i < len; ++i)
                h = (h ^ ram[(addr + i) & 0x1FFFFF]) * 1099511628211ull;
              return h;
            },
            [&held] { return held.mask(); }},
        spin ? std::strtoul(spin, nullptr, 10) : 1024);
    g_spuOnGameThread = true; // shortcut: silent; queue the samples if audio is wanted
    spu.setRealtimeScheduling(false); // lockstep mixes once a frame, deterministically
    fmt::print(stderr, "[step] lockstep control on {}\n", dir);
  }

  // VBlank tick -- runs on the GAME thread, driven from its yield points.
  //
  // This used to be a 60 Hz thread of its own.  That put the host clock, the
  // pad-buffer refresh and the VRAM snapshot on a different thread from the
  // guest code, and the resulting race corrupted ~180 KB of guest globals
  // in a single frame in roughly one run out of four.  It was a Heisenbug:
  // adding any work at all to that thread made it vanish, which is why every
  // probe aimed at it came back clean.  RecompOne -- the reference runtime that
  // reaches gameplay -- is single-threaded for the same reason.
  //
  // Called from `Bios::drainPendingCallbacks` (every ~1024 yield points) and
  // from the VSync wait, so the clock still advances inside spin-waits that
  // never call VSync, such as the NSF loader.
  // Wall-clock start of the current frame. Outside lockstep, timer register
  // access advances the root counters to the scanline this maps to, so they
  // move through the frame (VSync(1) waits on timer 1's hblank count).
  auto frameStart = std::chrono::steady_clock::now();
  // Wall-clock length of the current frame: 16667 us at 1x, shorter when
  // fast-forwarding (fixed per frame, so a speed change mid-frame can't make
  // the line clock run backwards).
  static std::atomic<int64_t> framePeriodUs{16667};
  framePeriodUs.store(static_cast<int64_t>(double(frameUs()) / currentSpeed()));
  if (!step) {
    timers.setLineClock(
        [&frameStart] {
          using namespace std::chrono;
          const auto us = duration_cast<microseconds>(steady_clock::now() - frameStart).count();
          const int64_t period = framePeriodUs.load(std::memory_order_relaxed);
          // Stop one line short so endFrame always ticks the last line (the
          // VBlank edge).
          return static_cast<uint32_t>(
              std::clamp<int64_t>(us * linesPerFrame() / period, 0, linesPerFrame() - 1));
        },
        CYCLES_PER_SCANLINE);
  }

  // Root counters armed through SetRCnt/StartRCnt in interrupt mode deliver
  // their BIOS event (class 0xF2000000+n, spec 2) at the programmed rate,
  // spaced through the frame by guest time. On hardware the kernel's IRQ
  // handler does this; the game's own libetc dispatcher (native_irq) never
  // does. Vagrant Story's sound driver is the handler on counter 2: target
  // 0x44E8 at sysclk/8 = 240 Hz, four ticks a frame. `frameFrac` is how far
  // through the frame guest time is; returns the number delivered.
  // The current frame's share of root-counter time (under the load turbo base/turbo
  // speed, so the sound driver keeps real time), fixed
  // per frame like framePeriodUs, so `due` never runs backwards.
  double rcScale = 1.0, nextRcScale = 1.0;
  // `startNs`/`periodNs` (steady clock) place the frame in wall time, so each
  // tick carries the time it was due (0: unknown, as in lockstep).
  auto rootCounterEvents = [&bios, &rcScale](double frameFrac, bool frameEnd, int64_t startNs,
                                              int64_t periodNs) {
    static uint64_t delivered[3] = {};
    static double owedAtStart[3] = {};
    int count = 0;
    for (int n = 0; n < 3; ++n) {
      const auto &c = ps1::psyq::psyq_state().rootCounters[n];
      if (!bios.nativeIrq() || !c.running || !(c.mode & 0x1000) || c.target == 0) {
        owedAtStart[n] = static_cast<double>(delivered[n]); // no catch-up later
        continue;
      }
      // Counter 2 counts sysclk/8, 0 and 1 the system clock (dot-clock and
      // hblank sources aren't modelled). Capped so a tiny target can't flood.
      const double clock = n == 2 ? 33868800.0 / 8 : 33868800.0;
      const double perFrame = std::min(clock / c.target / 60.0, 64.0) * rcScale;
      const double due = owedAtStart[n] + perFrame * std::clamp(frameFrac, 0.0, 1.0);
      while (static_cast<double>(delivered[n]) + 1.0 <= due) {
        const double dueFrac =
            std::clamp((static_cast<double>(delivered[n]) + 1.0 - owedAtStart[n]) / perFrame, 0.0,
                       1.0);
        bios.triggerRootCounterEvent(
            n, startNs ? startNs + static_cast<int64_t>(dueFrac * static_cast<double>(periodNs))
                       : 0);
        ++delivered[n];
        ++count;
      }
      if (frameEnd)
        owedAtStart[n] += perFrame;
    }
    return count;
  };

  // Save states (runtime/save_state.h): the devices, and the host's own
  // state (the game hooks) as the last section.
  ps1::savestate::Machine stateMachine;
  stateMachine.ctx = &ctx;
  stateMachine.mem = &memory;
  stateMachine.gpu = &gpu;
  stateMachine.spu = &spu;
  stateMachine.dma = &dma;
  stateMachine.cdrom = &cdromCtrl;
  stateMachine.timers = &timers;
  stateMachine.irq = &irqCtrl;
  stateMachine.input = &input;
  stateMachine.mdec = &mdec;
  stateMachine.bios = &bios;
  stateMachine.saveHost = [](ps1::state::Writer &w) {
    vs_chest_save_state(w);
    vs_forest_save_state(w);
    vs_savelist_save_state(w);
    vs_confirm_save_state(w);
    vs_widescreen_save_state(w);
  };
  stateMachine.loadHost = [](ps1::state::Reader &r) {
    vs_chest_load_state(r);
    vs_forest_load_state(r);
    vs_savelist_load_state(r);
    vs_confirm_load_state(r);
    vs_widescreen_load_state(r);
    vs_title_load_state();
    vs_warp_cancel();
    vs_actions_cancel();
  };
  // At the end of a VBlank's work (vblankTick, game thread): a save waits
  // for the interpreter's next safe point (a few yields at most); a load
  // unwinds the game thread to its top, which applies it and resumes.
  auto handleStateRequests = [&](uint32_t vblank) {
    static uint32_t saveWaited = 0;
    {
      static const uint32_t every = [] {
        const char *e = std::getenv("PS1_REPORT_STATE_EVERY");
        return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 9000u;
      }();
      if (g_rollReset) { // the first call, or just after a state load
        g_rollReset = false;
        g_rollN = 0;
        g_rollNext = vblank + (g_rollNext == 0 ? every : 60);
      }
      auto &in = ps1::interp::Interpreter::instance();
      if (every && vblank >= g_rollNext && in.atSafePoint()) {
        const auto t0 = std::chrono::steady_clock::now();
        if (g_rollN == 2) {
          g_roll[0] = std::move(g_roll[1]);
          g_rollN = 1;
        }
        g_roll[g_rollN++] = {vblank, std::make_shared<std::vector<uint8_t>>(ps1::savestate::capture(
                                         stateMachine, in.resumePc(), in.resumeVia()))};
        g_rollNext = vblank + every;
        fmt::print("[bugreport] vsync={}: rolling state {} KB in {:.1f} ms\n", vblank,
                   g_roll[g_rollN - 1].body->size() / 1024,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                       .count());
      }
    }
    // Test runs: PS1_STATE_SAVE_AT=<vblank> / PS1_STATE_LOAD_AT=<vblank>
    // save to / load from the current slot (PS1_STATE_SLOT) at that VBlank.
    {
      static const uint32_t saveAt = std::getenv("PS1_STATE_SAVE_AT")
                                         ? std::strtoul(std::getenv("PS1_STATE_SAVE_AT"), nullptr, 10)
                                         : 0;
      static const uint32_t loadAt = std::getenv("PS1_STATE_LOAD_AT")
                                         ? std::strtoul(std::getenv("PS1_STATE_LOAD_AT"), nullptr, 10)
                                         : 0;
      static bool saved = false, loaded = false;
      if (saveAt && !saved && vblank >= saveAt) {
        saved = true;
        requestStateSave("PS1_STATE_SAVE_AT");
      }
      // After the save is on disk (loading needs the file).
      if (loadAt && !loaded && vblank >= loadAt &&
          g_stateSaveRequest.load(std::memory_order_relaxed) < 0 &&
          !g_stateWriting.load(std::memory_order_acquire)) {
        loaded = true;
        requestStateLoad("PS1_STATE_LOAD_AT");
      }
    }
    if (const int slot = g_stateSaveRequest.load(std::memory_order_acquire); slot >= 0) {
      if (g_stateWriting.load(std::memory_order_acquire)) {
        // The last one is still being written: wait for it.
      } else if (ps1::interp::Interpreter::instance().atSafePoint()) {
        g_stateSaveRequest.store(-1, std::memory_order_relaxed);
        saveWaited = 0;
        const auto t0 = std::chrono::steady_clock::now();
        auto &in = ps1::interp::Interpreter::instance();
        auto body = std::make_shared<std::vector<uint8_t>>(
            ps1::savestate::capture(stateMachine, in.resumePc(), in.resumeVia()));
        auto info = std::make_shared<ps1::savestate::Info>();
        info->game = g_stateGame;
        info->build = ps1::savestate::currentBuild();
        info->cpu = 1;
        info->vblank = vblank;
        info->time = static_cast<int64_t>(std::time(nullptr));
        {
          static std::vector<ps1::gpu::Color16> shotVram;
          std::vector<uint8_t> rgb;
          uint32_t w = 0, h = 0;
          ps1::gpu::DisplayState ds;
          ps1::gpu::composeDisplaySnapshot(gpu, shotVram, ds, rgb, w, h);
          info->thumb = ps1::savestate::makeThumb(rgb, w, h);
        }
        const std::string path = ps1::savestate::slotPath(g_stateDir, g_stateGame, slot);
        fmt::print("[state] vsync={} slot {}: captured {} KB at pc 0x{:08X} in {:.1f} ms\n",
                   vblank, slot, body->size() / 1024, in.resumePc(),
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                       .count());
        // Compressing and writing happen off the game thread.
        g_stateWriting.store(true, std::memory_order_release);
        std::thread([body, info, path, slot] {
          std::string err;
          const bool ok = ps1::savestate::writeFile(path, *info, *body, err);
          if (ok) {
            fmt::print("[state] saved {}\n", path);
            showStateSlot(ps1::gpu::OsdBanner::StateSaved, slot, 2000);
          } else {
            fmt::print(stderr, "[state] {}: {}\n", path, err);
            ps1::gpu::osd().showState(ps1::gpu::OsdBanner::StateFailed, slot, 3000);
          }
          g_stateWriting.store(false, std::memory_order_release);
        }).detach();
      } else if (++saveWaited > 600) {
        // Ten seconds without one (the game sat in an HLE wait or an
        // interrupt handler at every VBlank): give up rather than surprise.
        g_stateSaveRequest.store(-1, std::memory_order_relaxed);
        saveWaited = 0;
        ps1::gpu::osd().showState(ps1::gpu::OsdBanner::StateFailed, slot, 3000);
        fmt::print(stderr, "[state] no safe point in 600 VBlanks: not saved\n");
      }
    }
    // PS1_STATE_LOAD=<file>: a state to load at the first VBlank (test runs).
    static std::string loadFile = [] {
      const char *e = std::getenv("PS1_STATE_LOAD");
      return std::string(e ? e : "");
    }();
    // A load waits for a save still being written (or still waiting).
    if (g_stateWriting.load(std::memory_order_acquire) ||
        g_stateSaveRequest.load(std::memory_order_acquire) >= 0)
      return;
    const int slot = g_stateLoadRequest.exchange(-1, std::memory_order_acq_rel);
    if (slot < 0 && loadFile.empty())
      return;
    const std::string path =
        slot >= 0 ? ps1::savestate::slotPath(g_stateDir, g_stateGame, slot) : loadFile;
    loadFile.clear();
    ps1::savestate::Info info;
    StateLoadRestart req;
    std::string err;
    const auto problem = ps1::savestate::readFile(path, g_stateGame,
                                                  ps1::savestate::currentBuild(), info,
                                                  req.body, err);
    if (problem != ps1::savestate::Problem::None) {
      using P = ps1::savestate::Problem;
      const auto banner = problem == P::Missing                                  ? ps1::gpu::OsdBanner::StateEmpty
                          : problem == P::OtherBuild || problem == P::OtherGame ? ps1::gpu::OsdBanner::StateMismatch
                                                                                 : ps1::gpu::OsdBanner::StateBad;
      ps1::gpu::osd().showState(banner, std::max(slot, 0), 3000);
      fmt::print(stderr, "[state] can't load {}: {}\n", path, err);
      return;
    }
    fmt::print("[state] vsync={} loading {} (saved at vsync {}, {})\n", vblank, path,
               info.vblank, info.cpu ? "interp" : "old recomp build");
    req.slot = slot;
    req.path = path;
    req.vblank = info.vblank;
    throw req; // to the game thread's top (gameThread below)
  };

  auto vblankTick = [&](bool waiting) {
    using namespace std::chrono;
    int64_t endStartNs = 0, endPeriodNs = 0; // the ending frame in wall time (not in lockstep)
    // The CD drive runs on guest time, in slices between VBlanks: whole
    // VBlanks so far (g_hwTicks) plus the current frame's progress, the same
    // clock the scanline counter reads. It waits for the game to acknowledge
    // each sector, so ticking it once per VBlank capped reads at 60
    // sectors/s; a 2x stream (STR movies) needs 150.
    // On guest time the drive turns exactly 2.5 sectors (2x) per VBlank
    // whatever the host does: when the game thread runs late the VBlank
    // schedule catches up (up to six frames) and the drive with it; a longer
    // stall that the schedule drops (resync) is dropped by the drive too.
    // Fast forward shortens the frame, so the drive speeds up with it. On
    // wall-clock slices the drive and the VBlanks drifted apart (truncated
    // microseconds, resyncs), which moved movie frames across VBlank edges:
    // more 3- and 5-VBlank gaps than on hardware.
    static uint64_t cdLast = 0;
    static bool cdStarted = false;
    auto cdSlice = [&] {
      const int64_t periodUs = framePeriodUs.load(std::memory_order_relaxed);
      const auto inFrameUs = duration_cast<microseconds>(steady_clock::now() - frameStart).count();
      const double frac = std::clamp(static_cast<double>(inFrameUs) / static_cast<double>(periodUs),
                                     0.0, 1.0);
      const uint32_t cpf = cyclesPerFrame();
      const uint64_t t = g_hwTicks.load(std::memory_order_relaxed) * cpf +
                         static_cast<uint64_t>(frac * cpf);
      if (!cdStarted || g_stateResyncCd) {
        // A loaded state starts the drive's clock afresh, like the session.
        cdStarted = true;
        g_stateResyncCd = false;
        cdLast = t;
      }
      // Half a guest millisecond at least per slice (as before, in wall time
      // at 1x), so the drive's lock isn't taken on every poll.
      constexpr uint64_t kMinSliceCycles = CPU_CLOCK / 2000;
      if (t < cdLast + kMinSliceCycles)
        return;
      const uint64_t cycles = t - cdLast;
      cdLast = t;
      // Wall time since the last slice, for the drive's overrun hold (see
      // CdromController::tick): catch-up VBlanks give the drive full frames
      // microseconds apart, which must not count as the game ignoring a
      // sector.
      static auto cdLastWall = steady_clock::now();
      const auto wallNow = steady_clock::now();
      const int64_t wallUs = duration_cast<microseconds>(wallNow - cdLastWall).count();
      cdLastWall = wallNow;
      const uint32_t wallCycles =
          static_cast<uint32_t>(std::clamp<int64_t>(wallUs, 0, 6 * 16667) * 338688 / 10000);
      const double speed = currentSpeed();
      // CD audio queued at the old speed would play late (or early) for the
      // rest of the stream: start afresh.
      static double lastSpeed = speed;
      if (speed != lastSpeed) {
        lastSpeed = speed;
        spu.flushCdAudio();
      }
      cdromCtrl.setSpeed(speed);
      // Bounded for safety: the VBlank schedule never replays more than six
      // frames at once.
      cdromCtrl.tick(static_cast<uint32_t>(std::min<uint64_t>(cycles, 8ull * cyclesPerFrame())),
                     wallCycles);
    };
    if (step) {
      // Lockstep: the client decides when the next VBlank happens.
      if (!step->poll(ps1::psyq::psyq_state().vsyncCounter.load(
                          std::memory_order_acquire),
                      waiting)) {
        if (step->ended())
          g_shutdown_requested = 1;
        return;
      }
    } else {
      static auto next = steady_clock::now();
      auto now = steady_clock::now();
      if (g_stateResyncFrame) {
        // A loaded state resumes at the start of a frame: the next VBlank is
        // a whole frame away (the load itself took host time).
        g_stateResyncFrame = false;
        frameStart = now;
        next = now + microseconds(framePeriodUs.load(std::memory_order_relaxed));
      }
      if (now < next) {
        cdSlice();
        auto frameFrac = [&] {
          return static_cast<double>((steady_clock::now() - frameStart).count()) /
                 static_cast<double>((next - frameStart).count());
        };
        const int64_t startNs =
            duration_cast<nanoseconds>(frameStart.time_since_epoch()).count();
        const int64_t periodNs = duration_cast<nanoseconds>(next - frameStart).count();
        if (rootCounterEvents(frameFrac(), false, startNs, periodNs))
          return; // let the game thread run the handlers
        // A guest idle loop (Bios::idleWait) has nothing to do until the
        // next tick, so sleep until it rather than spin -- in short steps,
        // returning early when the drive raises an interrupt so the game can
        // take the sector. Other waiting callers (the VSync HLE) keep
        // polling as before.
        if (!waiting || !bios.idleWaiting())
          return;
        while ((now = steady_clock::now()) < next) {
          // Any unmasked interrupt (a CD event queued by cdSlice drains
          // inline on this thread and sets I_STAT) ends the sleep, and so
          // does a CD sector that is due: with gated delivery the drive
          // only flags it, and the game's next yield point announces it.
          // Sleeping to the VBlank instead held a fast load to one bank of
          // sectors (kBankSectors) a frame.
          if (irqCtrl.hasPendingInterrupt() ||
              (cdromCtrl.deliveryHint() && cdromCtrl.deliveryDue()))
            return;
          // During a fast load the next sector is due within a fraction of
          // a millisecond, but a sleep can last until the next VBlank
          // (Windows' default timer granularity is 15.6 ms; a hidden
          // window doesn't get the 1 ms SDL asks for), which held a load
          // to one bank of sectors a frame. Yield instead, while the game
          // keeps taking sectors: a read it abandoned (sectors announced,
          // then dropped by the overrun hold) goes back to sleeping.
          static uint32_t lastTaken = 0, lastReads = 0;
          static steady_clock::time_point lastTakenAt{};
          if (const uint32_t d = cdromCtrl.sectorsTaken(), r = cdromCtrl.readsStarted();
              d != lastTaken || r != lastReads) {
            lastTaken = d;
            lastReads = r;
            lastTakenAt = now;
          }
          {
            ps1::prof::Scope profIdle_(ps1::prof::Idle);
            if (cdromCtrl.fastReading() && now - lastTakenAt < milliseconds(100))
              std::this_thread::yield();
            else if (ps1::gpu::pacingShared().lock.load(std::memory_order_relaxed))
              // Paced presentation: the VBlank must land on its slot, not on
              // the OS timer tick (15.6 ms on Windows when the 1 ms request
              // isn't granted), which beats against 60 Hz.
              preciseSleepUntil(std::min(next, now + microseconds(1000)));
            else
              std::this_thread::sleep_until(std::min(next, now + microseconds(1000)));
          }
          cdSlice();
          if (rootCounterEvents(frameFrac(), false, startNs, periodNs))
            return;
        }
      }
      // ~60 Hz on a fixed schedule: stepping from `now` let every late poll
      // push the next tick back, measured as 58.1 VBlanks/s.  A long stall
      // resyncs rather than replaying a burst of ticks.
      // The frame that starts now, at the current speed.
      // Speed and root-counter scale from one reading, so they agree.
      const double frameSpeed = currentSpeed();
      nextRcScale = loadTurboActive() ? g_baseSpeed / frameSpeed : 1.0;
      const auto period = microseconds(static_cast<int64_t>(double(frameUs()) / frameSpeed));
      framePeriodUs.store(period.count(), std::memory_order_relaxed);
      // The frame that ends now, for the rest of its root-counter ticks.
      endStartNs = duration_cast<nanoseconds>(frameStart.time_since_epoch()).count();
      endPeriodNs = duration_cast<nanoseconds>(next - frameStart).count();
      // Paced presentation (black frame insertion, Classic Framerate;
      // frame_pacing.h): the VBlanks follow the display's 60 Hz periods, a
      // little before each begins, so every period shows exactly one new
      // guest frame. At most 0.25% of a frame per VBlank, plus the display's
      // own rate (within 0.5% of 60 Hz). Off: the fixed 60 Hz schedule.
      int64_t lockNs = 0;
      if (auto &ps = ps1::gpu::pacingShared();
          ps.lock.load(std::memory_order_relaxed) && frameSpeed == 1.0 &&
          !g_pal50.load(std::memory_order_relaxed)) { // the lock follows 60 Hz periods
        const int64_t slotP = std::clamp<int64_t>(
            ps.slotPeriodNs.load(std::memory_order_relaxed), 16583000, 16750000);
        const int64_t pNs = duration_cast<nanoseconds>(period).count();
        const int64_t nextNs = duration_cast<nanoseconds>((next + period).time_since_epoch()).count();
        // The snapshot is due this long before the period starts: slack for
        // a game thread that reaches its VBlank late (PS1_PACE_LEAD_US).
        static const int64_t kLeadNs = [] {
          const char *e = std::getenv("PS1_PACE_LEAD_US");
          const long us = e ? std::strtol(e, nullptr, 10) : 0;
          return us > 0 && us < 12000 ? us * 1000LL : 5000000LL;
        }();
        lockNs = (slotP - pNs) +
                 ps1::gpu::phaseLockAdjustNs(nextNs, pNs,
                                             ps.slotStartNs.load(std::memory_order_relaxed),
                                             slotP, kLeadNs);
      }
      next += period + nanoseconds(lockNs);
      // Resync after six frames of backlog, at any speed (100 ms at 1x).
      if (now - next > 6 * period) {
        // Guest time (VBlanks, and the CD drive with them) not replayed.
        g_cdClippedUs += static_cast<uint64_t>(duration_cast<microseconds>(now - next).count());
        next = now + period;
      }
      // The frame that starts now began at its scheduled time, not when this
      // pump happened to run: phasing the line clock to a late pump would
      // shorten the frame and VSync(1) might never reach line 248.
      frameStart = next - period;
    }

    // Hardware tick, paced by the wall clock rather than by presentation.
    g_hwTicks.fetch_add(1, std::memory_order_relaxed);
    // The rest of the frame's root-counter ticks (all of them in lockstep).
    rootCounterEvents(1.0, true, endStartNs, endPeriodNs);
    // The frame that starts now: its period was set above at currentSpeed().
    rcScale = std::min(nextRcScale, 1.0);
    if (!step)
      loadTurboUpdate(memory);
    palRateUpdate(memory);
    // Lockstep keeps one deterministic CD tick per VBlank; otherwise the
    // drive gets the guest time since its last slice (see cdSlice above).
    if (step)
      cdromCtrl.tick(cyclesPerFrame());
    else
      cdSlice();

    // Finish the frame's scanlines (register reads may already have ticked
    // some: see the line clock below) and start the next frame's clock.
    const uint32_t timerIrqs = timers.endFrame(linesPerFrame(), CYCLES_PER_SCANLINE);
    if (timerIrqs & ps1::IRQ_TMR0)
      irqCtrl.raiseInterrupt(ps1::IRQ_TMR0);
    if (timerIrqs & ps1::IRQ_TMR1)
      irqCtrl.raiseInterrupt(ps1::IRQ_TMR1);
    if (timerIrqs & ps1::IRQ_TMR2)
      irqCtrl.raiseInterrupt(ps1::IRQ_TMR2);
    irqCtrl.raiseInterrupt(ps1::IRQ_VBLANK);
    // The CDROM event is raised by the interrupt callback from pushResponse;
    // only the hardware line is asserted here.
    if (cdromCtrl.hasInterrupt())
      irqCtrl.raiseInterrupt(ps1::IRQ_CDROM);
    // IRQ_DMA is raised on DICR bit 31's rising edge (dma.setIrqCallback),
    // not re-raised every VBlank while the bit stays high.
    if (input.hasInterrupt()) {
      irqCtrl.raiseInterrupt(ps1::IRQ_PAD_MC);
      input.clearInterrupt();
    }
    if (spu.hasIrq()) {
      irqCtrl.raiseInterrupt(ps1::IRQ_SPU);
      spu.clearIrq();
    }

    // Snapshot first: the presenter wakes on the counter bump below.
    {
      // PS1_PRESENT_TIMING=1: the snapshot's cost too (VBlank thread).
      static const bool snapTiming = [] {
        const char *e = std::getenv("PS1_PRESENT_TIMING");
        return e && *e && std::strcmp(e, "0") != 0;
      }();
      const auto t0 = std::chrono::steady_clock::now();
      {
        ps1::prof::Scope prof_(ps1::prof::Snapshot);
        gpu.snapshotDisplayBuffer();
      }
      if (snapTiming) {
        static double sum = 0, worst = 0;
        static int n = 0;
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count();
        sum += ms;
        worst = std::max(worst, ms);
        // (PS1_PRESENT_TIMING_N=<n>: report every n VBlanks, not 600; the
        // regress `pgxp` check wants a line inside a short scene.)
        static const int every = [] {
          const char *e = std::getenv("PS1_PRESENT_TIMING_N");
          const int v = e ? std::atoi(e) : 0;
          return v > 0 ? v : 600;
        }();
        if (++n == every) {
          // The shadow pass (game thread) per VBlank over the same span.
          uint64_t p3 = 0, pp = 0, pm = 0;
          gpu.takePreciseStats(p3, pp, &pm);
          fmt::print("[perf] snapshot {}x: {:.3f} ms avg, {:.3f} max ({} VBlanks); shadow "
                     "pass {:.2f} ms per VBlank; clean geometry {} of {} 3D polygons ({} "
                     "partly)\n",
                     gpu.internalRes(), sum / n, worst, every, gpu.takeHiResNanos() / 1e6 / n, pp, p3,
                     pm);
          sum = worst = 0;
          n = 0;
        }
      }
    }
    // PS1_RAM_EVERY=<n> (with PS1_SHOT_DIR): main RAM and scratchpad every n
    // VBlanks, on the game thread, as ram_<vblank>.bin / scratch_<vblank>.bin
    // (state comparisons with a reference emulator; game data, never commit).
    {
      static const uint32_t ramEvery = [] {
        const char *e = std::getenv("PS1_RAM_EVERY");
        return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
      }();
      static const char *ramDir = std::getenv("PS1_SHOT_DIR");
      const uint32_t v = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed) + 1;
      if (ramEvery && ramDir && v % ramEvery == 0) {
        auto dump = [&](const char *kind, const uint8_t *p, size_t n) {
          if (std::FILE *f = std::fopen(fmt::format("{}/{}_{:05}.bin", ramDir, kind, v).c_str(), "wb")) {
            std::fwrite(p, 1, n, f);
            std::fclose(f);
          }
        };
        dump("ram", memory.ramPtr(), 2 * 1024 * 1024);
        dump("scratch", memory.scratchpadPtr(), 1024);
      }
      // PS1_SP_EVERY=<n>: the guest $sp at this yield point, and the lowest
      // seen so far, every n VBlanks (finds a stack that drifts down).
      {
        static const uint32_t spEvery = [] {
          const char *e = std::getenv("PS1_SP_EVERY");
          return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
        }();
        static uint32_t spMin = 0xFFFFFFFFu;
        if (spEvery) {
          const uint32_t sp = static_cast<uint32_t>(ctx.r[29]);
          if (sp >= 0x80000000u && sp < spMin)
            spMin = sp;
          if (v % spEvery == 0) {
            // The host stack too, outermost frames last: if it deepens with
            // $sp, guest code is recursing where the game meant to jump.
            void *fr[62];
            const int d = backtrace(fr, 62);
#if defined(_WIN32)
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
#else
            const uintptr_t base = 0;
#endif
            std::string line;
            for (int i = 0; i < d; ++i) {
              const uintptr_t a = reinterpret_cast<uintptr_t>(fr[i]);
              line += (base && a >= base && a - base < 0x40000000u)
                          ? fmt::format(" +{:X}", a - base)
                          : fmt::format(" ?{:X}", a);
            }
            fmt::print(stderr, "[sp] vsync={} sp=0x{:08X} min=0x{:08X} depth={}{}\n", v, sp,
                       spMin, d, line);
          }
        }
      }
      // Prompt icons: repaint the game's button icons for the device in use
      // at once when it changes, and every 10 VBlanks in case the game
      // reloaded them (cheap when nothing changed: a CRC per slot).
      // `PS1_PROMPTS` may schedule switches for test runs (bindings.h).
      static const ps1::input::PromptSchedule promptSchedule = [] {
        ps1::input::PromptSchedule s;
        std::string err;
        if (const char *e = std::getenv("PS1_PROMPTS"); e && !s.parse(e, err))
          fmt::print(stderr, "[icons] PS1_PROMPTS ignored: {}\n", err);
        return s;
      }();
      static int lastPromptSel = INT_MIN;
      static bool lastSwapped = false;
      int sel = g_promptIcons.load(std::memory_order_relaxed);
      if (auto scheduled = promptSchedule.at(v))
        sel = *scheduled;
      // While the confirm/cancel swap is in effect, the game's Circle comes
      // from the button bound to Cross (and back): show that one's icon. The
      // game's own icons can't show it, so PlayStation ones stand in.
      const bool swapped = g_confirmSwapped.load(std::memory_order_relaxed);
      if (!iconSwap.empty() && (v % 10 == 0 || sel != lastPromptSel || swapped != lastSwapped)) {
        lastPromptSel = sel;
        lastSwapped = swapped;
        const int shown = sel < 0 && swapped ? 1 + static_cast<int>(ps1::input::PadFamily::PlayStation) : sel;
        const bool keyboard = shown == 0;
        const auto family = static_cast<ps1::input::PadFamily>(shown > 0 ? shown - 1 : 0);
        const std::string familyName =
            shown < 0 ? std::string() : keyboard ? "keyboard" : ps1::input::iconFamily(family);
        const int n = iconSwap.apply(gpu, [&](uint16_t button) -> std::pair<std::string, std::string> {
          if (shown < 0)
            return {};
          if (swapped && (button == ps1::input::BTN_CROSS || button == ps1::input::BTN_CIRCLE))
            button = static_cast<uint16_t>(button ^ (ps1::input::BTN_CROSS | ps1::input::BTN_CIRCLE));
          return {familyName, ps1::input::promptIconName(g_bindings, button, keyboard, family)};
        }, familyName);
        if (n || iconSwap.clutWritten())
          fmt::print("[icons] repainted {} slot{} ({}{}){} at vsync {}\n", n, n == 1 ? "" : "s",
                     shown < 0 ? "game's own" : familyName, swapped ? ", confirm swapped" : "",
                     iconSwap.clutWritten() ? " and the CLUT" : "", v);
      }
      // PS1_VRAM_EVERY=<n>: raw VRAM (1024x512 16-bit words, little-endian) as
      // vram_<vblank>.bin. Unlike the PPM dumps it keeps bit 15, which 4-bit
      // and 8-bit texture pages need. Read without a lock: a frame being drawn
      // may be half-updated.
      static const uint32_t vramEvery = [] {
        const char *e = std::getenv("PS1_VRAM_EVERY");
        return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
      }();
      if (vramEvery && ramDir && v % vramEvery == 0) {
        static_assert(sizeof(ps1::gpu::Color16) == 2);
        if (std::FILE *f = std::fopen(fmt::format("{}/vram_{:05}.bin", ramDir, v).c_str(), "wb")) {
          std::fwrite(gpu.getVRAM(), 2, ps1::gpu::GPU::VRAM_WIDTH * ps1::gpu::GPU::VRAM_HEIGHT, f);
          std::fclose(f);
        }
      }
    }
    {
      uint32_t newCount = ps1::psyq::psyq_state().vsyncCounter.fetch_add(
          1, std::memory_order_release) + 1;
      ps1::gpu::noteVBlankTime(newCount, ps1::gpu::steadyNowNs());
      // PS1_GP0_EVERY=<n> (with PS1_SHOT_DIR): every n VBlanks, write the GP0
      // packets of the next frame that draws something to gp0_<vblank>.txt,
      // so each filmstrip shot has the primitives that made it. At high
      // speed VBlanks bunch up and many intervals draw nothing, hence "next
      // frame that draws".
      {
        static const uint32_t gp0Every = [] {
          const char *e = std::getenv("PS1_GP0_EVERY");
          return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
        }();
        static bool gp0Pending = false;
        static uint32_t gp0ArmedAt = 0; // names the file after its shot
        if (gp0Every) {
          if (gp0Pending && gpu.packetLogLines() >= 32) {
            const char *dir = std::getenv("PS1_SHOT_DIR");
            const std::string path =
                fmt::format("{}/gp0_{:05}.txt", dir ? dir : ".", gp0ArmedAt);
            if (std::FILE *f = std::fopen(path.c_str(), "wb")) {
              const std::string log = gpu.takePacketLog();
              std::fwrite(log.data(), 1, log.size(), f);
              std::fclose(f);
            }
            gp0Pending = false;
          }
          if (newCount % gp0Every == 0 && !gp0Pending) {
            gp0Pending = true;
            gp0ArmedAt = newCount;
          }
          gpu.takePacketLog(); // start each interval empty
          gpu.setPacketDump(gp0Pending);
        }
      }
      ps1::psyq::psyq_state().vblankPending.store(
          true, std::memory_order_release);
      ps1::psyq::applyRootCounterTicks(&ctx, 1);
      if (step) {
        static int16_t spuOut[735 * 2]; // 44100 Hz / 60 VBlanks, stereo
        spu.generateSamples(spuOut, 735);
      }
      if (vblankCounterMirror != 0) {
        memory.write32(vblankCounterMirror, newCount);
      }
      // PS1_MOVIE_STATS=1: once a second (60 VBlanks), CD sectors read and
      // delivered, MDEC decode commands and the CD mode -- to check a movie's
      // frame rate against the disc's (2x = 150 sectors/s).
      {
        static const bool movieStats = std::getenv("PS1_MOVIE_STATS") != nullptr;
        static uint32_t lastRead = 0, lastDel = 0, lastDec = 0;
        // Spacing of decodes (VBlanks between successive decode commands),
        // printed with each line: a smooth movie shows an even pattern.
        static uint32_t prevDecodes = 0, prevDecodeAt = 0;
        static std::string gaps;
        if (movieStats && mdec.decodeCount() != prevDecodes) {
          if (prevDecodeAt)
            gaps += fmt::format(" {}", newCount - prevDecodeAt);
          prevDecodes = mdec.decodeCount();
          prevDecodeAt = newCount;
        }
        if (movieStats && newCount % 60 == 0 && !gaps.empty()) {
          fmt::print(stderr, "[movie-stats]   decode gaps:{}\n", gaps);
          gaps.clear();
        }
        if (movieStats && newCount % 60 == 0) {
          const uint32_t r = cdromCtrl.sectorsRead(), dl = cdromCtrl.sectorsDelivered(),
                         dc = mdec.decodeCount();
          static uint64_t lastStall = 0, lastCap = 0;
          static uint32_t lastTicks = 0;
          const uint64_t st = cdromCtrl.stalledCycles();
          // Host time for these 60 VBlanks: ~1000 ms when the guest runs at
          // full speed, so decodes per line are also frames per real second.
          static auto lastWall = std::chrono::steady_clock::now();
          const auto wallNow = std::chrono::steady_clock::now();
          const long long wallMs =
              std::chrono::duration_cast<std::chrono::milliseconds>(wallNow - lastWall).count();
          lastWall = wallNow;
          fmt::print(stderr,
                     "[movie-stats] vsync={} sectors={} delivered={} decodes={} mode=0x{:02X} "
                     "stalled={:.0f}ms capped={:.0f}ms ticks={} overruns={} wall={}ms\n", newCount,
                     r - lastRead, dl - lastDel, dc - lastDec, cdromCtrl.modeByte(),
                     (st - lastStall) / 33868.8, (cdromCtrl.cappedCycles() - lastCap) / 33868.8,
                     cdromCtrl.tickCalls() - lastTicks, cdromCtrl.overrunDrops(), wallMs);
          lastStall = st;
          lastCap = cdromCtrl.cappedCycles();
          lastTicks = cdromCtrl.tickCalls();
          static uint64_t lastClip = 0;
          static uint32_t lastXa = 0;
          const auto cdAudio = spu.cdAudioStats();
          fmt::print(stderr,
                     "[movie-stats]   clipped={}ms xaSectors={} xaQueued={} xaDry={} "
                     "xaDropped={} passed={}\n",
                     (g_cdClippedUs - lastClip) / 1000, cdromCtrl.xaSectorsPlayed() - lastXa,
                     cdAudio.queuedFrames, cdAudio.underruns, cdAudio.framesDropped,
                     cdromCtrl.passedSectors());
          lastXa = cdromCtrl.xaSectorsPlayed();
          lastClip = g_cdClippedUs;
          lastRead = r;
          lastDel = dl;
          lastDec = dc;
        }
      }
      // --skipintro, movie part: the game skips the intro FMV on START. Once
      // the MDEC has decoded a few frames' worth, tap START (once a second
      // until the movie stops), at most 5 taps a session. Settings > System >
      // Skip intro movie does the same for every movie that plays while TITLE
      // is resident (the boot one and the idle title's replays; never the
      // ending's), its tap count starting over with each movie.
      // A tap under way is always finished (START never stays held).
      static uint32_t lastDecodes = 0, lastDecodeAt = 0, movieStart = 0, tapAt = 0, taps = 0;
      const bool skipMovie = g_skipIntro || (g_skipIntroMovie.load(std::memory_order_relaxed) &&
                                             vs_title_resident(memory.ramPtr()));
      if (skipMovie || tapAt != 0) {
        // A movie decodes every few VBlanks (15 fps), so "playing" means
        // decodes for 30 VBlanks with no gap over 20.
        const uint32_t d = mdec.decodeCount();
        if (d != lastDecodes) {
          lastDecodes = d;
          lastDecodeAt = newCount;
          if (movieStart == 0)
            movieStart = newCount;
        } else if (movieStart != 0 && newCount - lastDecodeAt > 20) {
          movieStart = 0;
          if (!g_skipIntro)
            taps = 0; // the setting: the next movie gets its own taps
        }
        // --skipintro waits 30 VBlanks of decoding; the setting taps after 2,
        // before the movie's opening fade to white shows.
        const uint32_t settle = g_skipIntro ? 30 : 2;
        if (skipMovie && taps < 5 && movieStart != 0 && newCount - movieStart >= settle &&
            tapAt == 0) {
          input.press(ps1::input::BTN_START, 0);
          tapAt = newCount;
          ++taps;
          fmt::print(stderr, "[skipintro] START @vsync={} (movie playing)\n", newCount);
        } else if (tapAt != 0 && newCount == tapAt + 20) { // long enough at any speed
          input.release(ps1::input::BTN_START, 0);
        } else if (tapAt != 0 && newCount >= tapAt + 60) {
          tapAt = 0;
        }
      }
      if (autoStartVsync != 0) {
        if (newCount == autoStartVsync) {
          input.press(ps1::input::BTN_START, 0);
          fmt::print(stderr, "[auto] START press @vsync={}\n", newCount);
        } else if (newCount == autoStartVsync + autoStartHold) {
          input.release(ps1::input::BTN_START, 0);
          fmt::print(stderr, "[auto] START release @vsync={}\n", newCount);
        }
      }
      // Test hook for the crash log: PS1_TEST_CRASH=<vblank>[:segv|terminate|abort|thread]
      {
        static const char *tc = std::getenv("PS1_TEST_CRASH");
        static const uint32_t tcAt = tc ? static_cast<uint32_t>(std::strtoul(tc, nullptr, 10)) : 0;
        if (tc && newCount >= tcAt) {
          const char *colon = std::strchr(tc, ':');
          const char *kind = colon ? colon + 1 : "segv";
          if (std::strcmp(kind, "quit") == 0) { // graceful quit, to test last_played.log
            static bool asked = false;
            if (!asked) {
              asked = true;
              fmt::print("[test] PS1_TEST_CRASH: quitting gracefully at vsync {}\n", newCount);
              g_shutdown_requested = 1;
            }
          } else {
            ps1::debug::crashForTest(kind);
          }
        }
      }
      if (!inputScript.empty()) {
        // The script's clock, which never goes back over a state load: every
        // `[script] vsync=` line uses it, as the shot names do (tools/regress.py
        // maps those lines to shots).
        const uint32_t scriptVsync = newCount + g_stateVblankShift.load(std::memory_order_relaxed);
        const auto events = inputScript.step(
            scriptVsync,
            [&memory](uint32_t addr) { return memory.read8(addr); },
            [](const std::string &line) { fmt::print(stderr, "{}\n", line); });
        for (const auto &e : events) {
          if (e.button == ps1::input::InputScript::kFastForward) {
            g_fastForwardScript.store(e.down, std::memory_order_relaxed);
            fmt::print(stderr, "[script] vsync={} {} fast forward\n", scriptVsync,
                       e.down ? "down" : "up");
          } else if (e.button == ps1::input::InputScript::kSettings) {
            if (e.down) {
              fmt::print(stderr, "[script] vsync={} settings\n", scriptVsync);
              requestTitleSettings("script", 1200);
            }
          } else if (e.button == ps1::input::InputScript::kDebugMenu) {
            if (e.down) {
              fmt::print(stderr, "[script] vsync={} debug menu\n", scriptVsync);
              requestDebugMenu("script");
            }
          } else if (e.button == ps1::input::InputScript::kStateSave) {
            if (e.down)
              requestStateSave("script");
          } else if (e.button == ps1::input::InputScript::kStateLoad) {
            if (e.down)
              requestStateLoad("script");
          } else if (e.button == ps1::input::InputScript::kMap) {
            g_mapScriptDown.store(e.down, std::memory_order_relaxed);
            if (e.down)
              fmt::print(stderr, "[script] vsync={} map button\n", scriptVsync);
          } else if (e.button == ps1::input::InputScript::kSdlKey ||
                     e.button == ps1::input::InputScript::kSdlPad) {
            // A real SDL press through the player's bindings (`key=P`, `pad=x`).
            const auto &st = inputScript.steps()[static_cast<size_t>(e.step)];
            SDL_Event pe{};
            if (e.button == ps1::input::InputScript::kSdlKey) {
              const SDL_Keycode k = SDL_GetKeyFromName(st.arg.c_str());
              pe.type = e.down ? SDL_KEYDOWN : SDL_KEYUP;
              pe.key.state = e.down ? SDL_PRESSED : SDL_RELEASED;
              pe.key.keysym.sym = k;
              pe.key.keysym.scancode = SDL_GetScancodeFromKey(k);
            } else {
              pe.type = e.down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
              pe.cbutton.which = -1; // no real pad
              pe.cbutton.button = static_cast<Uint8>(SDL_GameControllerGetButtonFromString(st.arg.c_str()));
              pe.cbutton.state = e.down ? SDL_PRESSED : SDL_RELEASED;
            }
            SDL_PushEvent(&pe);
            if (e.down)
              fmt::print(stderr, "[script] vsync={} {} {}\n", scriptVsync,
                         e.button == ps1::input::InputScript::kSdlKey ? "key" : "pad", st.arg);
          } else if (e.button == ps1::input::InputScript::kAxes) {
            if (e.down) { // sets the sticks; the matching "up" is not an event
              uint32_t a = 0;
              const auto &st = inputScript.steps()[static_cast<size_t>(e.step)];
              if (ps1::input::InputScript::parseAxes(st.arg, a)) {
                input.setAnalog(0, a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
                fmt::print(stderr, "[script] vsync={} axes {}\n", scriptVsync, st.arg);
              }
            }
          } else if (e.button == ps1::input::InputScript::kBugReport) {
            if (e.down) {
              g_bugReportRequest.store(kReportScript, std::memory_order_relaxed);
              fmt::print(stderr, "[script] vsync={} bug report\n", scriptVsync);
            }
          } else if (e.down) {
            dismissDumpNotice(); // a scripted press counts as the player's
            input.press(e.button, 0);
            fmt::print(stderr, "[script] vsync={} down {}\n", scriptVsync,
                       ps1::input::padButtonName(e.button));
          } else {
            input.release(e.button, 0);
          }
        }
      }
      // Bug reports: the pads every VBlank, the picture once a second (the
      // last 30 kept), and on request a copy of everything for the writer
      // thread. The copy is ~12 MB of memcpy at one VBlank; PNG encoding and
      // file writes happen off this thread.
      {
        static ps1::debug::PadLog padLog;
        static ps1::debug::Ring<ps1::debug::BugReportFrame> shotRing(30);
        static std::vector<ps1::gpu::Color16> shotVram;
        padLog.record(newCount, input.buttonState(0), input.buttonState(1));
        ps1::debug::setCurrentVblank(newCount);
        if (auto *states = ps1::debug::stateRing())
          states->push(sampleGameState(memory, newCount));
        static_assert(sizeof(ps1::gpu::Color16) == 2);
        g_secondScreen.gameTick(&fs, memory, reinterpret_cast<const uint16_t *>(gpu.getVRAM()));
        vs_minimap_set_hidden(g_hideMinimap.load(std::memory_order_relaxed) &&
                              g_secondScreen.showing());
        g_bestiary.gameTick(&fs, memory);
        if (auto *ins = ps1::debug::inputRing())
          ins->push(newCount, input.buttonState(0), input.analogPacked(0));
        // PS1_PGXP_AB=<n> (A/B captures, debug): Geometry is Clean for n
        // VBlanks, then Original for n, and so on.
        static const int pgxpAB = [] {
          const char *e = std::getenv("PS1_PGXP_AB");
          return e ? std::atoi(e) : 0;
        }();
        if (pgxpAB > 0 && newCount % pgxpAB == 0) {
          const bool clean = (newCount / pgxpAB) % 2 == 0;
          gpu.setPreciseGeometry(clean);
          fmt::print(stderr, "[display] vsync={} geometry: {}\n", newCount,
                     clean ? "clean" : "original");
        }
        if (gpu.wideWidth() > 320) {
          // Full-screen menus and cutscenes are 4:3 (vs_widescreen.cpp; a
          // cutscene switches at BATTLE's frame swap, this only follows).
          static bool lastMenu = false;
          // (USA addresses; off where the release didn't port them.)
          const uint32_t menuAddr = ps1::release::addr("vs.menu_state", 0x800F51C0);
          const uint32_t bw0 = ps1::release::addr("load_turbo.module_word0", 0x8009723C);
          const uint32_t bw1 = ps1::release::addr("load_turbo.module_word1", 0x800C8C50);
          const bool menu = menuAddr && vs_fullscreen_menu(memory.read8(menuAddr));
          if (menu != lastMenu)
            fmt::print(stderr, "[display] vsync={} full-screen menu {}: {}\n", newCount,
                       menu ? "open" : "closed", menu ? "4:3" : "wide");
          lastMenu = menu;
          const bool battle =
              bw0 && bw1 &&
              memory.read32(bw0) == ps1::release::addr("load_turbo.module_word0.value", 0x3C071F80u) &&
              memory.read32(bw1) == ps1::release::addr("load_turbo.module_word1.value", 0x27BDFFD8u);
          gpu.setPillarbox(menu || vs_cutscene_43(battle));
          if (!battle)
            gpu.setCutscene(false); // BATTLE gone (ending, title): no cinematic
        }
        auto grab = [&](ps1::debug::BugReportFrame &f) {
          ps1::gpu::DisplayState ds;
          f.vblank = newCount;
          ps1::gpu::composeDisplaySnapshot(gpu, shotVram, ds, f.rgb, f.w, f.h);
        };
        if (newCount % 60 == 0) {
          ps1::debug::BugReportFrame f;
          grab(f);
          shotRing.push(std::move(f));
        }
        if (const int trig = g_bugReportRequest.exchange(kReportNone, std::memory_order_relaxed)) {
          if (g_bugReports.busy()) {
            ps1::gpu::osd().showBanner(ps1::gpu::OsdBanner::ReportBusy, 2000);
            fmt::print(stderr, "[bugreport] still writing the last one; ignored\n");
          } else {
            const auto captureStart = steady_clock::now();
            ps1::debug::BugReportCapture c;
            c.trigger = trig == kReportKey ? "key" : trig == kReportPad ? "pad" : "script";
            c.vblank = newCount;
            c.wallTime = std::time(nullptr);
            char when[32] = {};
            std::tm localNow{};
#if defined(_WIN32)
            localtime_s(&localNow, &c.wallTime);
#else
            localtime_r(&c.wallTime, &localNow);
#endif
            std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &localNow);
            c.inputs = padLog.changes();
            auto fillInputScript = [](ps1::debug::BugReportCapture &c) {
              if (auto *ins = ps1::debug::inputRing(); ins && ins->size() > 0) {
                c.inputScript = ps1::debug::inputScriptText(*ins);
                c.summary.hasInputs = !c.inputScript.empty();
                c.summary.inputsFrom = ins->at(0).vblank;
                c.summary.inputsTo = ins->at(ins->size() - 1).vblank;
              }
            };
            fillInputScript(c);
            // From the oldest rolling state the input ring still reaches:
            // inputs.txt then starts right after it (start.state).
            if (auto *ins = ps1::debug::inputRing(); ins && !g_rollReset) {
              for (int i = 0; i < g_rollN; ++i) {
                const std::size_t first = ins->indexAfter(g_roll[i].vblank);
                if (first >= ins->size() || g_roll[i].body->size() > (32u << 20))
                  continue;
                c.inputScript = ps1::debug::inputScriptText(*ins, first);
                c.summary.inputsFrom = ins->at(first).vblank;
                c.summary.hasInputs = !c.inputScript.empty();
                c.summary.hasState = true;
                c.stateBody = g_roll[i].body;
                c.stateInfo.game = g_stateGame;
                c.stateInfo.build = ps1::savestate::currentBuild();
                c.stateInfo.cpu = 1;
                c.stateInfo.vblank = g_roll[i].vblank;
                c.stateInfo.time = static_cast<int64_t>(std::time(nullptr));
                break;
              }
            }
            if (auto *states = ps1::debug::stateRing()) {
              c.states.reserve(states->size());
              for (std::size_t i = 0; i < states->size(); ++i)
                c.states.push_back(states->at(i));
            }
            if (auto *ev = ps1::debug::eventRing()) {
              c.events = ev->text(newCount);
              c.summary.lastEvents = ev->last(10);
            }
            c.summary.build = ps1::debug::buildGitHash();
            c.summary.built = ps1::debug::buildDate();
            c.summary.time = when;
            c.summary.trigger = c.trigger;
            c.summary.vblank = newCount;
            if (!c.states.empty()) {
              c.summary.zone = c.states.back().zone;
              c.summary.room = c.states.back().room;
              c.summary.hasPos = c.states.back().hasPos;
              c.summary.posX = c.states.back().posX;
              c.summary.posY = c.states.back().posY;
              c.summary.posZ = c.states.back().posZ;
              c.summary.facing = c.states.back().facing;
              fillRoomTitle(c.summary, &fs, true);
            }
            grab(c.current);
            c.shots = shotRing.items();
            auto blob = [&](const char *name, const void *p, size_t n) {
              const auto *b = static_cast<const uint8_t *>(p);
              c.blobs.emplace_back(name, std::vector<uint8_t>(b, b + n));
            };
            blob("ram.bin", memory.ramPtr(), 2 * 1024 * 1024);
            blob("scratchpad.bin", memory.scratchpadPtr(), 1024);
            blob("vram.bin", gpu.getVRAM(),
                 ps1::gpu::GPU::VRAM_WIDTH * ps1::gpu::GPU::VRAM_HEIGHT * 2);
            blob("spu_ram.bin", spu.soundRamPtr(), 512 * 1024);
            for (int slot = 0; slot < 2; ++slot) {
              auto &card = input.getMemoryCard(slot);
              if (card.isPresent())
                blob(slot == 0 ? "card1.mcd" : "card2.mcd", card.image().data(),
                     card.image().size());
            }
            // The guest registers at this VBlank (where the game yielded).
            static const char *kGpr[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
                                           "t0",   "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                           "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7",
                                           "t8",   "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
            ps1::debug::JsonObject regs;
            for (int i = 0; i < 32; ++i)
              regs.str(kGpr[i], fmt::format("0x{:08X}", ctx.r[i]));
            regs.str("pc", fmt::format("0x{:08X}", ctx.pc))
                .str("hi", fmt::format("0x{:08X}", ctx.hi))
                .str("lo", fmt::format("0x{:08X}", ctx.lo))
                .str("sr", fmt::format("0x{:08X}", ctx.cop0[12]))
                .str("cause", fmt::format("0x{:08X}", ctx.cop0[13]))
                .str("epc", fmt::format("0x{:08X}", ctx.cop0[14]));
            c.texts.emplace_back("regs.json", regs.text());
            c.texts.emplace_back("setup.txt", runSetupText(argc, argv));
            auto &filt = ps1::gpu::filterSettings();
            c.info.str("build", ps1::debug::buildGitHash())
                .str("built", ps1::debug::buildDate())
                .str("time", when)
                .str("trigger", c.trigger)
                .num("vblank", newCount)
                .num("speed", currentSpeed())
                .boolean("fast_forward", fastForwardActive())
                .str("renderer", renderer_name.empty() ? "default" : renderer_name)
                .str("config", config_path)
                .str("controls", g_controlsPath)
                .str("disc", explicit_disc_path)
                .boolean("true_color", gpu.trueColor())
                .str("filter", ps1::gpu::screenFilterName(filt.current()))
                .str("signal", ps1::gpu::videoSignalName(filt.currentSignal()))
                .str("scaling", ps1::gpu::scalingName(filt.currentScaling()))
                .num("pad_changes", static_cast<double>(c.inputs.size()))
                .num("shots", static_cast<double>(c.shots.size()));
            if (!config_path.empty())
              c.copies.emplace_back(config_path);
            if (!g_controlsPath.empty())
              c.copies.emplace_back(g_controlsPath);
            // Shown before the writer can finish, so "saved" replaces it.
            ps1::gpu::osd().showBanner(ps1::gpu::OsdBanner::ReportSaving, 60000);
            fmt::print("[bugreport] vsync={} ({}): copied in {:.1f} ms; saving under {}\n",
                       newCount, c.trigger,
                       duration<double, std::milli>(steady_clock::now() - captureStart).count(),
                       g_bugReports.root().string());
            g_bugReports.submit(std::move(c));
          }
        }
      }
      if (autoCrossEvery != 0 && newCount <= autoCrossUntil + 8) {
        const uint32_t phase = newCount % autoCrossEvery;
        if (phase == 0 && newCount <= autoCrossUntil)
          input.press(ps1::input::BTN_CROSS, 0);
        else if (phase == 8)
          input.release(ps1::input::BTN_CROSS, 0);
      }
      if (g_guardArmAt != 0 && !g_guardArmed && newCount >= g_guardArmAt)
        armWriteGuard();
      if (watchGlobals) {
        // GOOL actor state, named from the c1c decompilation's absolute
        // addresses: whether the Crash object exists at all, how many objects
        // are live, and how many the renderer accepted this frame.
        // goolobj field offsets from the c1c decompilation's struct.
        const uint32_t co = memory.read32(0x800566B4u);
        if (co) {
          fmt::print(stderr,
                     "[crash] state={} statusa=0x{:08X} statusb=0x{:08X} "
                     "statusc=0x{:08X} trans=({},{},{}) scale=({},{},{}) "
                     "animseq=0x{:08X} animframe={} displaymode=0x{:X} "
                     "entity=0x{:08X} zindex={} globanimflags=0x{:08X} src189C=0x{:08X} stateflags=0x{:08X} local=0x{:08X} "
                     "nsmagic=0x{:08X} nstype={} items={} item0=0x{:08X} category=0x{:X} "
                     "execanims=0x{:08X} animidx={} pc=0x{:08X} nsid=0x{:08X}\n",
                     memory.read32(co + 44), memory.read32(co + 200),
                     memory.read32(co + 204), memory.read32(co + 208),
                     (int32_t)memory.read32(co + 128),
                     (int32_t)memory.read32(co + 132),
                     (int32_t)memory.read32(co + 136),
                     (int32_t)memory.read32(co + 152),
                     (int32_t)memory.read32(co + 156),
                     (int32_t)memory.read32(co + 160),
                     memory.read32(co + 264), memory.read32(co + 268),
                     memory.read32(co + 296), memory.read32(co + 272),
                     memory.read32(co + 312), memory.read32(0x800618B0u),
                     memory.read32(0x8006189Cu), memory.read32(co + 288), memory.read32(co + 32),
                     // nsentry: magic, id, type, itemcount, items[]; the
                     // render gate reads category from items[0]+4.
                     nsw(memory, co, 0), nsw(memory, co, 8), nsw(memory, co, 12),
                     nsw(memory, co, 16), nsCategory(memory, co),
                     // items[5] is the exec's animation table; the render gate
                     // indexes it with the ChangeAnim instruction's anim field.
                     nsw(memory, co, 16 + 5 * 4),
                     (memory.read32(co + 264) - nsw(memory, co, 16 + 5 * 4)) / 4,
                     memory.read32(co + 224), nsw(memory, co, 4));
        }
        fmt::print(stderr,
                   "[lvl] nextlevelid={} zone=0x{:08X} pad=0x{:08X}\n",
                   (int32_t)memory.read32(0x80056714u),
                   memory.read32(0x80057914u), memory.read32(0x8005E71Cu));
        fmt::print(stderr,
                   "[watch] vsync={} ticks={} frames_elapsed={} vblank={} "
                   "title_state={} pad0=0x{:08X} raw=0x{:04X} "
                   "exit=0x{:08X} p={:08X} p32={:04X}\n",
                   newCount, memory.read32(0x80034520u),
                   memory.read32(0x80060E04u), memory.read32(0x800549F0u),
                   memory.read32(0x800618D4u), memory.read32(0x8005E71Cu),
                   input.buttonState(0), memory.read32(0x80061994u),
                   memory.read32(0x8005791Cu),
                   memory.read32(0x8005791Cu)
                       ? memory.read16(memory.read32(0x8005791Cu) + 32)
                       : 0xFFFF);
      }
      // `PS1_INPUT_TRACE=1`: log only on change, so a human play session
      // produces a short readable record of what the game actually received
      // for each key press instead of thousands of identical lines.
      if (inputTrace) {
        const uint16_t raw = input.buttonState(0);
        const uint32_t gamePad = memory.read32(0x8005E71Cu);
        const uint32_t st = memory.read32(0x800618D4u);
        const int32_t nextLevel = (int32_t)memory.read32(0x80056714u);
        static uint16_t prevRaw = 0xFFFF;
        static uint32_t prevGamePad = 0, prevSt = 0xFFFFFFFFu;
        static int32_t prevNext = 0x7FFFFFFF;
        if (raw != prevRaw || gamePad != prevGamePad || st != prevSt ||
            nextLevel != prevNext) {
          fmt::print(stderr,
                     "[input] vsync={} tecla_raw=0x{:04X} pad[0]=0x{:08X} "
                     "pad[4]=0x{:08X} pad[8]=0x{:08X} pad[12]=0x{:08X} "
                     "title_state={} nextlevelid={} dono_carga=0x{:08X} "
                     "fila=0x{:08X}/0x{:08X} audio=[{},{},0x{:08X}] slot_som=0x{:08X}\n",
                     newCount, raw, gamePad, memory.read32(0x8005E720u),
                     memory.read32(0x8005E724u), memory.read32(0x8005E728u),
                     st, nextLevel,
                     // 0x8005CFB4 is the load pipeline's owner slot: state 10
                     // waits for it to read 0, state 11 waits for it to name
                     // its own request.  A stale owner deadlocks every load.
                     memory.read32(0x8005CFB4u), memory.read32(0x8005CFA8u),
                     memory.read32(0x8005CFACu), memory.read32(0x8005594Cu),
                     memory.read32(0x80055914u), memory.read32(0x800559A0u),
                     // 0x80055918 is the sound-tick's callback slot.  While it
                     // is zero the tick delivers Event(0xF0000009,0x20), which
                     // is what the level loader waits on; once the game
                     // registers a handler there the tick calls that instead
                     // and the event stops arriving.
                     memory.read32(0x80055918u));
          prevRaw = raw;
          prevGamePad = gamePad;
          prevSt = st;
          prevNext = nextLevel;
        }
      }
      // `PS1_CANARY=1`: the boot instability corrupts ~180 KB of globals
      // between two consecutive VBlanks with no bulk transfer to blame, so
      // catching the value is not enough -- we need the *shape*.  Keep a
      // rolling copy of the globals region and, the first time the game state
      // goes obviously wrong, write the previous and current copies out.
      // Recognisable data in the "after" copy means something was written to
      // the wrong place; noise means code ran wild.
      if (canary) {
        static std::vector<uint8_t> prev(kCanarySize), cur(kCanarySize);
        static bool primed = false, fired = false;
        for (uint32_t i = 0; i < kCanarySize; ++i)
          cur[i] = memory.read8(kCanaryBase + i);
        // Trigger on the fill pattern itself: the level load overwrites the
        // globals with a repeating word, so a known-small global holding it is
        // an unambiguous "corruption happened here" signal.
        const uint32_t ts = memory.read32(0x800618D4u);
        const uint32_t gaf = memory.read32(0x800618B0u);
        const bool wrecked = ts > 1000 || (gaf & 0xFF000000u) != 0;
        if (!fired && primed && wrecked) {
          fired = true;
          FILE *fa = std::fopen("/tmp/canary_antes.bin", "wb");
          FILE *fb = std::fopen("/tmp/canary_depois.bin", "wb");
          if (fa) { std::fwrite(prev.data(), 1, prev.size(), fa); std::fclose(fa); }
          if (fb) { std::fwrite(cur.data(), 1, cur.size(), fb); std::fclose(fb); }
          uint32_t diff = 0;
          for (uint32_t i = 0; i < kCanarySize; ++i)
            if (prev[i] != cur[i]) ++diff;
          fmt::print(stderr,
                     "[CANARIO] vsync={} title_state={} globanimflags=0x{:08X} bytes_alterados={}/{} "
                     "-- despejado em /tmp/canary_{{antes,depois}}.bin\n",
                     newCount, ts, gaf, diff, kCanarySize);
        }
        prev.swap(cur);
        primed = true;
      }
      if (metricsEvery != 0 && newCount % metricsEvery == 0) {
        static ps1::bios::Bios::DrainMetrics prev{};
        static uint32_t prevTicks = 0;
        static uint64_t prevCalls[ps1::bios::EventSystem::kMaxCallbackStats]{};
        static uint64_t prevNanos[ps1::bios::EventSystem::kMaxCallbackStats]{};
        const auto m = bios.drainMetrics();
        const uint32_t ticks = memory.read32(0x80034520u);
        fmt::print(stderr,
                   "[metrics] vsync={} ticks=+{} yields=+{} slow=+{} "
                   "nested=+{} queued=+{} nostack=+{}\n",
                   newCount, ticks - prevTicks, m.calls - prev.calls,
                   m.slow - prev.slow, m.nested - prev.nested,
                   m.dispatched - prev.dispatched, m.noStack - prev.noStack);
        const auto *st = bios.eventSystem().callbackStats();
        for (std::size_t i = 0; i < ps1::bios::EventSystem::kMaxCallbackStats;
             ++i) {
          const uint32_t pc = st[i].pc.load(std::memory_order_relaxed);
          if (pc == 0)
            break;
          const uint64_t c = st[i].calls.load(std::memory_order_relaxed);
          const uint64_t n = st[i].nanos.load(std::memory_order_relaxed);
          const uint64_t dc = c - prevCalls[i];
          const uint64_t dn = n - prevNanos[i];
          prevCalls[i] = c;
          prevNanos[i] = n;
          if (dc == 0)
            continue;
          fmt::print(stderr, "[metrics]   cb 0x{:08X} calls=+{} ms=+{:.2f}\n",
                     pc, dc, dn / 1e6);
        }
        prev = m;
        prevTicks = ticks;
      }
      // `PS1_POKE=<addr>:<from>:<to>` rewrites a guest word whenever it holds
      // <from> -- e.g. redirect the level the game asks for, to test any level
      // without playing up to it.
      static const auto poke = []() -> std::array<uint32_t, 3> {
        const char *e = std::getenv("PS1_POKE");
        std::array<uint32_t, 3> v{};
        if (e && std::sscanf(e, "%x:%x:%x", &v[0], &v[1], &v[2]) != 3)
          v = {};
        return v;
      }();
      if (poke[0] != 0 && memory.read32(poke[0]) == poke[1]) {
        memory.write32(poke[0], poke[2]);
        fmt::print(stderr, "[poke] 0x{:08X}: 0x{:X} -> 0x{:X}\n", poke[0],
                   poke[1], poke[2]);
      }
      // The debug menu: hold the game here, between VBlanks' work, while the
      // main thread shows it (cheats switched there apply just below). The
      // frame schedule and the CD's wall-clock slices resync after a long
      // stall by themselves (see above), so the game carries on as after a
      // host hitch.
      if (g_debug && g_debugMenuRequest.exchange(false, std::memory_order_acq_rel))
        pauseGameForDebugMenu(cdromCtrl.virtualFs());
      // Save states: saved here, between VBlanks' work; a load throws to
      // the game thread's top and resumes from there.
      handleStateRequests(newCount);
      // The app went to the background: hold here, the same way, until it
      // is back (or the host quits). Nothing else waits on this thread.
      while (g_appBackground.load(std::memory_order_acquire) &&
             !g_hostQuitting.load(std::memory_order_acquire) && !g_shutdown_requested)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      // The fast-forward indicator (runtime/gpu/osd.h), for the presenters
      // and the display dumps.
      ps1::gpu::osd().fastForward.store(fastForwardActive(), std::memory_order_relaxed);
      if (g_debug && g_cheats.anyEnabled())
        g_cheats.apply(
            [&memory](uint32_t a, int size) -> uint32_t {
              return size == 1 ? memory.read8(a) : size == 2 ? memory.read16(a) : memory.read32(a);
            },
            [&memory](uint32_t a, int size, uint32_t v) {
              if (size == 1)
                memory.write8(a, static_cast<uint8_t>(v));
              else if (size == 2)
                memory.write16(a, static_cast<uint16_t>(v));
              else
                memory.write32(a, v);
            });
      gpu.onVBlank();
      input.latchFrame();
      if (ps1::gpu::pacingShared().latency.load(std::memory_order_relaxed) &&
          currentSpeed() <= 1.01)
        g_pollProbe.noteLatch(ps1::gpu::steadyNowNs());
      bios.updatePadBuffers();
      pumpGameRumble(memory, input, rumbleActuators);
    }
  };
  bios.setVBlankPump(vblankTick);
  // Confirm/cancel: "modern" (default) trades Cross and Circle while a game
  // menu owns the pad (src/psyq/vs_confirm.cpp); PS1_CONFIRM=original|modern
  // overrides controls.toml [menus] confirm (scripted runs use original).
  {
    bool modern = g_bindings.confirmSwap;
    if (const char *e = std::getenv("PS1_CONFIRM"); e && !ps1::input::confirmLayoutFromName(e, modern))
      fmt::print(stderr, "[input] PS1_CONFIRM={} ignored: expected modern or original\n", e);
    fmt::print("[input] confirm/cancel: {}\n",
               modern ? "modern (Cross confirms in menus)" : "original (Circle confirms)");
    vs_confirm_set_modern(modern);
    g_confirmModern.store(modern, std::memory_order_relaxed);
    g_bindings.confirmSwap = modern; // the host's menus show the layout in use
    // Map shortcut: hold Triangle (or press the map button) in the field
    // (runtime/input/menu_hold.h, src/psyq/vs_confirm.cpp).
    if (const char *e = std::getenv("PS1_HOLD_MAP"); e && *e)
      g_holdMenuForMap = std::string(e) != "0";
    if (const char *e = std::getenv("PS1_HOLD_MAP_MS"); e && *e)
      g_holdMenuForMapMs = static_cast<uint32_t>(std::clamp(std::atoi(e), 100, 3000));
    fmt::print("[input] hold menu for map: {} ({} ms)\n", g_holdMenuForMap ? "on" : "off",
               g_holdMenuForMapMs);
    g_holdMapLive.store(g_holdMenuForMap, std::memory_order_relaxed);
    g_holdMapMsLive.store(g_holdMenuForMapMs, std::memory_order_relaxed);
    bios.setPadFilter([&memory, swap = ps1::input::ConfirmSwap(),
                       hold = ps1::input::MenuHold(ps1::input::BTN_TRIANGLE, g_holdMenuForMapMs),
                       holdClockUs = uint64_t{0},
                       lastWall = std::optional<std::chrono::steady_clock::time_point>{}](int port, uint16_t buttons) mutable {
      if (port != 0)
        return buttons;
      buttons = static_cast<uint16_t>(
          (buttons & ~g_stateChordMask.load(std::memory_order_relaxed)) |
          g_statePulseMask.load(std::memory_order_relaxed));
      const uint8_t *ram = memory.ramPtr();
      const bool mapDown = g_mapKeyDown.load(std::memory_order_relaxed) ||
                           g_mapPadDown.load(std::memory_order_relaxed) ||
                           g_mapScriptDown.load(std::memory_order_relaxed);
      // The hold clock: game time, 1/60 s per VBlank (this runs once per
      // VBlank), so scripted runs hold the same at any run speed; while the
      // player holds fast forward, wall time, so a tap stays a tap.
      const auto wall = std::chrono::steady_clock::now();
      if (g_fastForwardHeld.load(std::memory_order_relaxed) && lastWall)
        holdClockUs += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(wall - *lastWall).count());
      else
        holdClockUs += 1000000 / 60;
      lastWall = wall;
      const uint64_t now = holdClockUs / 1000;
      // The Settings menu may change these while the game is paused.
      const bool holdOn = g_holdMapLive.load(std::memory_order_relaxed);
      hold.setHoldMs(g_holdMapMsLive.load(std::memory_order_relaxed));
      const bool modern = g_confirmModern.load(std::memory_order_relaxed);
      buttons = hold.apply(buttons, vs_field_menu_allowed(ram), holdOn, mapDown, now,
                           vs_pad_reads());
      if (hold.takeMapRequest()) {
        vs_map_request();
        fmt::print("[map] map requested (menu button held, or the map button)\n");
      }
      if (!modern) {
        g_confirmSwapped.store(false, std::memory_order_relaxed);
        return buttons;
      }
      const bool menu = vs_menu_owns_pad(ram);
      g_confirmSwapped.store(menu, std::memory_order_relaxed);
      return swap.apply(buttons, menu);
    });
  }

  // Armed after the ELF loader's bulk copies, so only the running game trips it.
  installWriteGuard(memory.ramPtr());

  // `PS1_WRITE_LOG=<guest addr>[,<max>]`: log every CPU write to that word
  // (value, size, host stack). On Windows the frames print as offsets from
  // the exe base, like the stall sampler, so tools/symbolize.py names the
  // host function that wrote it.
  if (const char *spec = std::getenv("PS1_WRITE_LOG")) {
    const uint32_t addr = static_cast<uint32_t>(std::strtoul(spec, nullptr, 16));
    const char *comma = std::strchr(spec, ',');
    const long maxLogs = comma ? std::strtol(comma + 1, nullptr, 10) : 64;
#if defined(_WIN32)
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
#else
    const uintptr_t base = 0;
#endif
    // `PS1_WRITE_LOG_FROM=<vblank>`: only writes from that VBlank on count.
    const uint32_t fromVsync = std::getenv("PS1_WRITE_LOG_FROM")
                                   ? std::strtoul(std::getenv("PS1_WRITE_LOG_FROM"), nullptr, 10)
                                   : 0;
    memory.setWriteLog(addr, [maxLogs, base, fromVsync](uint32_t phys, uint32_t val, int size) {
      if (ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed) < fromVsync)
        return;
      static long n = 0;
      if (++n > maxLogs)
        return;
      void *fr[24];
      const int d = backtrace(fr, 24);
      std::string line;
      for (int i = 0; i < d; ++i) {
        const uintptr_t a = reinterpret_cast<uintptr_t>(fr[i]);
        line += (base && a >= base && a - base < 0x40000000u)
                    ? fmt::format(" +{:X}", a - base)
                    : fmt::format(" ?{:X}", a);
      }
      fmt::print(stderr, "[wlog] #{} vsync={} phys=0x{:06X} size={} val=0x{:X}{}\n", n,
                 ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed), phys,
                 size, val, line);
    });
    fmt::print("[wlog] logging writes to 0x{:08X} (first {})\n", addr, maxLogs);
  }

  g_runStart = std::chrono::steady_clock::now();

  // The Settings menu pauses the title from the game thread (vs_title.cpp).
  vs_title_set_pause_handler(&pauseGameForSettings);
  vs_menubar_set_pause_handler(&pauseFromCommandMenu);
  vs_menubar_set_bestiary_handler(&pauseForBestiary);
  g_secondScreen.setBestiary(&g_bestiary);
  vs_menubar_set_open_handler(&capturePreMenuFrame);

  // Launch game thread (Android: with a desktop-sized stack; bionic's is 1 MB)
#if defined(__ANDROID__)
  ps1::platform::BigStackThread gameThread([&]() {
#else
  std::thread gameThread([&]() {
#endif
    // Identify ourselves so Bios::queueCdromEvent can inline-drain when
    // the IRQ callback fires synchronously from MIPS-driven port writes
    // on this thread.
    bios.setGameThreadId(std::this_thread::get_id());
#if defined(_WIN32) && defined(__x86_64__)
    {
      // Stack bounds for the stall sampler's unwind (it must never follow a
      // stack pointer outside them).
      // Windows 8+; looked up so the build doesn't need _WIN32_WINNT >= 0x0602.
      using StackLimitsFn = VOID(WINAPI *)(PULONG_PTR, PULONG_PTR);
      ULONG_PTR lo = 0, hi = 0;
      if (auto fn = reinterpret_cast<StackLimitsFn>(reinterpret_cast<void *>(
              GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentThreadStackLimits"))))
        fn(&lo, &hi);
      g_gameStackLo.store(lo, std::memory_order_release);
      g_gameStackHi.store(hi, std::memory_order_release);
    }
#endif
    // A save state's load (handleStateRequests) throws StateLoadRestart from
    // the VBlank pump: everything the game thread was doing (guest frames of
    // either CPU, HLE calls, interrupt handlers) unwinds to here, the state
    // goes into the devices and the interpreter resumes the outermost guest
    // call where the state was taken (docs/notes/save-states.md).
    bool resumed = false;
    uint32_t resumePc = 0;
    uint8_t resumeVia = 0;
    for (;;) {
      try {
        if (!resumed) {
          ctx.pc = entryPoint;
          ps1_guest_call(memory.ramPtr(), &ctx, entryPoint);
        } else {
          ps1::interp::Interpreter::instance().resume(&ctx, resumePc, resumeVia);
        }
        break;
      } catch (StateLoadRestart &s) {
        // Nothing in here may escape: this handler runs outside the try.
        bool loadOk = false;
        try {
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        // Test scripts and shots keep a clock that never goes back: moved
        // on before the counter goes back (the filmstrip reads it from the
        // main thread).
        if (const char *rc = std::getenv("PS1_REPLAY_CLOCK"); rc && *rc == '1') {
          // Replaying a bug report: its inputs.txt uses the VBlank numbers of
          // the session it came from, so the script clock is the counter.
          g_stateVblankShift.store(0, std::memory_order_relaxed);
        } else {
          g_stateVblankShift.fetch_add(
              ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed) - s.vblank,
              std::memory_order_relaxed);
        }
        g_rollReset = true;
        // The audio callback mixes the SPU on its own thread: hold it while
        // the state goes in (and is checked), so the SPU takes it whole.
        struct AudioHold {
          SDL_AudioDeviceID dev;
          explicit AudioHold(SDL_AudioDeviceID d) : dev(d) {
            if (dev > 0)
              SDL_LockAudioDevice(dev);
          }
          ~AudioHold() {
            if (dev > 0)
              SDL_UnlockAudioDevice(dev);
          }
        } audioHold(audioDevice);
        if (!ps1::savestate::apply(stateMachine, s.body, resumePc, resumeVia, err)) {
          // Same build and every section checked before the throw: a device
          // that disagrees with itself. The machine is half loaded: stop.
          fmt::print(stderr, "[state] {}: {} -- the game can't continue\n", s.path, err);
          ps1::gpu::osd().showState(ps1::gpu::OsdBanner::StateBad, std::max(s.slot, 0), 10000);
          break;
        }
        // PS1_STATE_VERIFY=1: capture again at once; the bytes must be the
        // file's (every device took exactly what it saved).
        if (const char *v = std::getenv("PS1_STATE_VERIFY"); v && *v == '1') {
          const auto again = ps1::savestate::capture(stateMachine, resumePc, resumeVia);
          size_t diffAt = again.size() == s.body.size() ? again.size() : 0;
          for (size_t i = 0; i < again.size() && i < s.body.size(); ++i)
            if (again[i] != s.body[i]) {
              diffAt = i;
              break;
            }
          if (diffAt == again.size() && again.size() == s.body.size())
            fmt::print("[state] verify: re-captured state is identical ({} bytes)\n",
                       again.size());
          else {
            // Name the top-level section (and the offset in it).
            std::string where = "?";
            for (size_t at = 0; at + 8 <= s.body.size();) {
              uint32_t len = 0;
              std::memcpy(&len, s.body.data() + at + 4, 4);
              if (diffAt < at + 8 + len) {
                where = fmt::format("{} +{}",
                                    std::string(reinterpret_cast<const char *>(s.body.data() + at), 4),
                                    diffAt - at - 8);
                break;
              }
              at += 8 + len;
            }
            std::string bytes;
            for (size_t i = diffAt; i < diffAt + 8 && i < again.size() && i < s.body.size(); ++i)
              bytes += fmt::format(" {:02X}/{:02X}", s.body[i], again[i]);
            fmt::print(stderr,
                       "[state] verify: re-captured state differs at byte {} of {} ({}): "
                       "saved/now{}\n",
                       diffAt, again.size(), where, bytes);
          }
        }
        // What the VBlank's work did after the point the state was taken.
        gpu.onVBlank();
        input.latchFrame();
        bios.updatePadBuffers();
        g_stateResyncFrame = true;
        g_stateResyncCd = true;
        resumed = true;
        fmt::print("[state] loaded {}: resuming at 0x{:08X} (vsync {}) in {:.1f} ms\n", s.path,
                   resumePc,
                   ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed),
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                       .count());
        if (s.slot >= 0)
          showStateSlot(ps1::gpu::OsdBanner::StateLoaded, s.slot, 2000);
        loadOk = true;
        } catch (const std::exception &e) {
          fmt::print(stderr, "[state] {}: {} -- the game can't continue\n",
                     s.path, e.what());
        }
        if (!loadOk)
          break;
      } catch (const ps1::CpuException &e) {
        fmt::print("[Game] CPU Exception {} at PC=0x{:08X}\n",
                   static_cast<uint32_t>(e.cause), ctx.pc);
        break;
      } catch (const std::exception &e) {
        fmt::print("[Game] Exception: {}\n", e.what());
        break;
      } catch (...) {
        fmt::print("[Game] Unknown exception\n");
        break;
      }
    }
    gameFinished.store(true, std::memory_order_release);
    gameThreadDone.store(true, std::memory_order_release);
  });

#if PS1_HAVE_POSIX_SIGNALS
  if (const char *everyMs = std::getenv("PS1_STALL_SAMPLE")) {
    struct sigaction sa {};
    sa.sa_handler = stallSampler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    const long periodMs = std::max(200L, std::strtol(everyMs, nullptr, 10));
    pthread_t gt = gameThread.native_handle();
    std::thread([gt, periodMs, &gameFinished]() {
      while (!gameFinished.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(periodMs));
        g_stallCaptured.store(false, std::memory_order_release);
        if (pthread_kill(gt, SIGPROF) != 0)
          return;
        for (int i = 0; i < 200 && !g_stallCaptured.load(std::memory_order_acquire); ++i)
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!g_stallCaptured.load(std::memory_order_acquire))
          continue;
        char **syms = backtrace_symbols(g_stallFrames, g_stallDepth);
        fmt::print(stderr, "[stall] depth={}\n", g_stallDepth);
        for (int i = 0; i < g_stallDepth && i < 14; ++i)
          fmt::print(stderr, "[stall]   #{} {}\n", i, syms ? syms[i] : "?");
        free(syms);
      }
    }).detach();
  }

#elif defined(_WIN32) && defined(__x86_64__)
  // Windows stall sampler: suspend the game thread, unwind its stack from
  // the captured context with the x64 unwind tables, and print each frame as
  // an offset from the exe's base. tools/symbolize.py turns the offsets into
  // host function names.
  if (const char *everyMs = std::getenv("PS1_STALL_SAMPLE")) {
    const long periodMs = std::max(200L, std::strtol(everyMs, nullptr, 10));
    // An owned duplicate: once the game thread exits, SuspendThread fails
    // instead of hitting a closed (possibly reused) handle value.
    HANDLE gt = nullptr;
    DuplicateHandle(GetCurrentProcess(),
                    static_cast<HANDLE>(pthread_gethandle(gameThread.native_handle())),
                    GetCurrentProcess(), &gt, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                                  THREAD_QUERY_INFORMATION,
                    FALSE, 0);
    const DWORD64 base = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
    // Known risk, acceptable for an opt-in diagnostic: RtlLookupFunctionEntry
    // takes an ntdll lock, so suspending the game thread while it holds that
    // lock (loading a DLL) would deadlock the sampler and leave it suspended.
    std::thread([gt, periodMs, base, &gameFinished]() {
      int sample = 0;
      while (gt && !gameFinished.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(periodMs));
        if (gameFinished.load(std::memory_order_acquire))
          break;
        const ULONG_PTR lo = g_gameStackLo.load(std::memory_order_acquire);
        const ULONG_PTR hi = g_gameStackHi.load(std::memory_order_acquire);
        if (!lo || !hi)
          continue;
        if (SuspendThread(gt) == static_cast<DWORD>(-1))
          break;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        DWORD64 frames[24];
        int depth = 0;
        if (GetThreadContext(gt, &c)) {
          for (; depth < 24 && c.Rip; ++depth) {
            // Never read through a stack pointer outside the game stack.
            if (c.Rsp < lo || c.Rsp + 8 > hi || (c.Rsp & 7))
              break;
            frames[depth] = c.Rip;
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!fn) { // leaf: return address is at [rsp]
              c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp);
              c.Rsp += 8;
              continue;
            }
            void *handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData,
                             &establisher, nullptr);
          }
        }
        ResumeThread(gt);
        std::string line;
        for (int i = 0; i < depth; ++i)
          line += (frames[i] >= base && frames[i] - base < 0x40000000ull)
                      ? fmt::format(" +{:X}", frames[i] - base)
                      : fmt::format(" ?{:X}", frames[i]);
        fmt::print(stderr, "[stall] #{}{}\n", ++sample, line);
      }
      if (gt)
        CloseHandle(gt);
    }).detach();
  }
#endif
  bool running = true;
  // Host input drives the game, or only the shadow in lockstep mode, where the
  // client is the only player.
  ps1::input::InputController &padSink = step ? hostShadow : input;
  uint32_t presentedVBlank = 0;
  PacedPresenting paced; // black frame insertion / Classic Framerate
  g_paced = &paced;
  struct PacedReset { // the menus stop using it when it goes
    ~PacedReset() { g_paced = nullptr; }
  } pacedReset;
  // `PS1_PACING_LOG=<file>`: one line per presented frame -- host ms, guest
  // VBlank, display start X.  The X flips when the game shows a new frame, so
  // uneven gaps between flips are stutter the frame-cost numbers can't show.
  std::FILE *pacingLog = nullptr;
  if (const char *p = std::getenv("PS1_PACING_LOG"))
    if ((pacingLog = std::fopen(p, "w")))
      std::setvbuf(pacingLog, nullptr, _IOLBF, 0); // shutdown may _Exit
  // Which device the button prompts follow (sticky; runtime/input/active_device.h).
  // No on-screen prompts yet: changes are logged for now.
  ps1::input::ActiveDeviceTracker promptDevice(g_bindings.prompts,
                                               initialPromptDevice(!gamepads.empty()));
  if (gamepads.empty())
    touchPrompts(promptDevice, 0);
  auto padFamilyOf = [](SDL_JoystickID which) {
    SDL_GameController *c = SDL_GameControllerFromInstanceID(which);
    return ps1::input::padFamilyFromSdlType(c ? SDL_GameControllerGetType(c)
                                              : SDL_CONTROLLER_TYPE_UNKNOWN);
  };
  // The icons the game thread paints (g_promptIcons): the tracker's choice,
  // unless `PS1_PROMPTS` fixes one (keyboard, xbox, playstation, nintendo,
  // generic, or off for the game's own icons).
  const std::string promptsEnv = std::getenv("PS1_PROMPTS") ? std::getenv("PS1_PROMPTS") : "";
  auto publishPrompts = [&] {
    int v = promptDevice.device() == ps1::input::PromptDevice::Gamepad
                ? 1 + static_cast<int>(promptDevice.padFamily())
                : 0;
    // controls.toml [prompts] style: which icons a pad shows.
    const std::string &style = g_bindings.promptStyle;
    if (style == "game")
      v = -1;
    else if (v > 0)
      for (auto f : {ps1::input::PadFamily::Generic, ps1::input::PadFamily::Xbox,
                     ps1::input::PadFamily::PlayStation, ps1::input::PadFamily::Nintendo})
        if (style == ps1::input::iconFamily(f))
          v = 1 + static_cast<int>(f);
    // PS1_PROMPTS (test runs) forces one set for every device.
    if (promptsEnv == "off")
      v = -1;
    else if (promptsEnv == "keyboard")
      v = 0;
    else
      for (auto f : {ps1::input::PadFamily::Generic, ps1::input::PadFamily::Xbox,
                     ps1::input::PadFamily::PlayStation, ps1::input::PadFamily::Nintendo})
        if (promptsEnv == ps1::input::iconFamily(f))
          v = 1 + static_cast<int>(f);
    g_promptIcons.store(v, std::memory_order_relaxed);
  };
  if (!gamepads.empty()) // glyphs for the pad that is already plugged in
    promptDevice.onPadButton(
        ps1::input::padFamilyFromSdlType(SDL_GameControllerGetType(gamepads.front())), 0);
  publishPrompts();
  auto notePromptChange = [&](bool changed) {
    if (!changed)
      return;
    if (promptDevice.device() == ps1::input::PromptDevice::Gamepad)
      fmt::print("[input] prompts: gamepad ({})\n",
                 ps1::input::padFamilyName(promptDevice.padFamily()));
    else
      fmt::print("[input] prompts: keyboard\n");
    publishPrompts();
  };
  // Fast forward is held by Tab or the controller's fast-forward button (R3);
  // either one keeps it on. If that button also has a game binding, it is
  // shared: a tap goes to the game, a hold is fast forward (host_bindings.h
  // TapOrHold). Bound to "none" (VS, whose first person moved to L3), it is
  // fast forward the moment it goes down.
  // The map key/button (controls.toml map) yields to a game binding on the
  // same key or button.
  if (g_bindings.mapKey != SDLK_UNKNOWN && g_bindings.key(g_bindings.mapKey)) {
    fmt::print(stderr, "[input] map key {} is bound to a pad button; map key off\n",
               SDL_GetKeyName(g_bindings.mapKey));
    g_bindings.mapKey = SDLK_UNKNOWN;
  }
  if (g_bindings.mapButton >= 0 &&
      g_bindings.pad(static_cast<uint8_t>(g_bindings.mapButton))) {
    fmt::print(stderr, "[input] map button is bound to a pad button; map button off\n");
    g_bindings.mapButton = -1;
  }
  bool ffByKey = false, ffByPad = false, ffByTouch = false, r3ToGame = false;
  uint32_t touchHeld = 0; // the touch buttons the game holds now
  uint16_t ffTapButton = 0;
  // The tap/hold split needs the fast-forward button to carry a game binding
  // too (only a controls.toml can do that); the Controls screen keeps them
  // apart, so it is worked out again after each host menu.
  auto makeFfHold = [] {
    const bool shared = g_bindings.fastForwardButton >= 0 &&
                        g_bindings.pad(static_cast<uint8_t>(g_bindings.fastForwardButton)) != 0;
    return ps1::input::TapOrHold(shared ? 250 : 0);
  };
  ps1::input::TapOrHold r3 = makeFfHold();
  auto ffNote = [](bool on, const char *how, const char *what) {
    fmt::print(stderr, "[input] fast forward {} ({} {})\n", on ? "on" : "off", how, what);
  };
  // The bug-report chord (controls.toml [controller] bug_report): the SDL
  // buttons down on any pad, one bit each.
  uint32_t padDownMask = 0;
  bool reportChordHeld = false;
  ps1::input::StateChordGate stateGate(g_bindings.stateSaveChord, g_bindings.stateLoadChord,
                                       g_bindings.stateSlotChord);
  auto stateGateFam = ps1::input::PadFamily::Generic;
  uint32_t padDownMaskForGate = 0;
  auto stateGateStep = [&](uint64_t nowMs) {
    const auto o = stateGate.update(padDownMaskForGate, nowMs);
    if (o.save)
      requestStateSave("controller");
    if (o.load)
      requestStateLoad("controller");
    if (o.slot)
      stepStateSlot(1);
    auto toPs1 = [&](uint32_t sdl) {
      uint16_t m = 0;
      for (int b = 0; b < 32; ++b)
        if ((sdl >> b) & 1u)
          m = static_cast<uint16_t>(m | g_bindings.pad(static_cast<uint8_t>(b), stateGateFam));
      return m;
    };
    g_stateChordMask.store(toPs1(o.hidden), std::memory_order_relaxed);
    g_statePulseMask.store(toPs1(o.pulse), std::memory_order_relaxed);
  };
  bool debugChordHeld = false; // the debug menu's pad chord
  while (running) {
    // Hang watchdog: the guest's VBlank counter has not moved for 20 s (and
    // no menu has the game paused) -> save a report once per stall. The
    // game thread is stuck, so it cannot take the usual copy: this one is
    // made here, racily (state and event rings, RAM, no picture, no VRAM).
    {
      using clk = std::chrono::steady_clock;
      static uint32_t lastV = 0;
      static clk::time_point lastMove = clk::now();
      static bool hangReported = false;
      static clk::time_point lastIter = clk::now();
      const uint32_t v = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
      const auto now = clk::now();
      // The process itself was not running (suspended, asleep, debugger
      // stop): the stall clock starts over.
      if (now - lastIter > std::chrono::seconds(1))
        lastMove = now;
      lastIter = now;
      if (v != lastV || g_debugPause.load(std::memory_order_relaxed) != 0 ||
          g_settingsPause.load(std::memory_order_relaxed) != 0 ||
          g_appBackground.load(std::memory_order_relaxed) || step) {
        lastV = v;
        lastMove = now;
        hangReported = false;
      } else if (!hangReported && v > 0 && now - lastMove > std::chrono::seconds(20) &&
                 !gameFinished.load(std::memory_order_acquire) && !g_bugReports.busy()) {
        hangReported = true;
        ps1::debug::BugReportCapture c;
        c.trigger = "hang";
        c.vblank = v;
        c.wallTime = std::time(nullptr);
        char when[32] = {};
        std::tm localNow{};
#if defined(_WIN32)
        localtime_s(&localNow, &c.wallTime);
#else
        localtime_r(&c.wallTime, &localNow);
#endif
        std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &localNow);
        if (auto *states = ps1::debug::stateRing())
          for (std::size_t i = 0; i < states->size(); ++i)
            c.states.push_back(states->at(i));
        if (auto *ins = ps1::debug::inputRing(); ins && ins->size() > 0) {
          c.inputScript = ps1::debug::inputScriptText(*ins);
          c.summary.hasInputs = !c.inputScript.empty();
          c.summary.inputsFrom = ins->at(0).vblank;
          c.summary.inputsTo = ins->at(ins->size() - 1).vblank;
        }
        if (auto *ev = ps1::debug::eventRing()) {
          c.events = ev->text(v);
          c.summary.lastEvents = ev->last(10);
        }
        c.summary.build = ps1::debug::buildGitHash();
        c.summary.built = ps1::debug::buildDate();
        c.summary.time = when;
        c.summary.trigger = c.trigger;
        c.summary.vblank = v;
        if (!c.states.empty()) {
          c.summary.zone = c.states.back().zone;
          c.summary.room = c.states.back().room;
          c.summary.hasPos = c.states.back().hasPos;
          c.summary.posX = c.states.back().posX;
          c.summary.posY = c.states.back().posY;
          c.summary.posZ = c.states.back().posZ;
          c.summary.facing = c.states.back().facing;
          fillRoomTitle(c.summary, &fs, false);
        }
        const auto *ram = static_cast<const uint8_t *>(memory.ramPtr());
        c.blobs.emplace_back("ram.bin", std::vector<uint8_t>(ram, ram + 2 * 1024 * 1024));
        c.info.str("build", ps1::debug::buildGitHash())
            .str("built", ps1::debug::buildDate())
            .str("time", when)
            .str("trigger", c.trigger)
            .num("vblank", v)
            .str("note", "the game thread stopped advancing VBlanks; no picture, VRAM or "
                         "registers (it could not take them)");
        c.texts.emplace_back("setup.txt", runSetupText(argc, argv));
        fmt::print(stderr, "[bugreport] the game has not advanced a VBlank for 20 s (stuck at {}); "
                           "saving a hang report\n", v);
        g_bugReports.submit(std::move(c));
      }
    }
    // 1. Poll SDL2 Events.  Wait at most 1 ms for one, so a key press reaches
    // the pad within a millisecond instead of after the next presented frame.
    serviceRumble(input.rumble(), gamepads);
    paced.latePollWait(renderer);
    SDL_Event event;
    if (!renderer.paced())
      SDL_WaitEventTimeout(nullptr, 1);
    while (SDL_PollEvent(&event)) {
      const uint64_t eventMs = SDL_GetTicks64();
      if (g_secondScreen.handleEvent(event))
        continue; // the second window's own (a tab click, its close button)
      // With the second window open, closing the game's window sends no
      // SDL_QUIT (another window is still open): quit here.
      if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE &&
          g_hostWindow && event.window.windowID == SDL_GetWindowID(g_hostWindow))
        running = false;
      switch (event.type) {
      case SDL_MOUSEMOTION:
        notePromptChange(
            promptDevice.onMouseMotion(event.motion.xrel, event.motion.yrel, eventMs));
        break;
      case SDL_MOUSEBUTTONDOWN:
        notePromptChange(promptDevice.onMouseButton(eventMs));
        break;
      case SDL_QUIT:
        running = false;
        break;
      case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
          fmt::print("[display] window gained focus\n");
        // Moved to a display with another desktop scale: pick the default
        // size again (windowed only; full screen always uses the real
        // resolution).
        if (event.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED && g_hostWindow &&
            ps1::gpu::filterSettings().currentWindowMode() == ps1::gpu::WindowMode::Windowed) {
          double dpi = 1.0;
          const auto ws = windowSizeFor(g_hostWindow, g_windowUserScale, g_windowLeftThird, &dpi);
          if (std::abs(dpi - g_windowDpiScale) > 0.01) {
            g_windowDpiScale = dpi;
            SDL_SetWindowSize(g_hostWindow, ws.w, ws.h);
            fmt::print("[display] desktop scale {:.2f}: window {}x{}\n", dpi, ws.w, ws.h);
          }
        }
        break;
      case SDL_KEYDOWN:
        if (!event.key.repeat)
          dismissDumpNotice();
        if (!event.key.repeat && event.key.keysym.sym != SDLK_AC_BACK)
          notePromptChange(promptDevice.onKeyPress(eventMs));
        if (event.key.keysym.sym == SDLK_ESCAPE) {
          if (!event.key.repeat) // a key held from a host menu doesn't quit
            running = false;
        } else if (event.key.keysym.sym == SDLK_F1 && !event.key.repeat) {
          requestTitleSettings("F1", 6);
        } else if (event.key.keysym.sym == SDLK_F11 ||
                   ((event.key.keysym.sym == SDLK_RETURN ||
                     event.key.keysym.sym == SDLK_KP_ENTER) &&
                    (event.key.keysym.mod & KMOD_ALT))) {
          // Full screen on/off. Alt+Enter never reaches the game as Start.
          // (Controller-only players get this from the Settings > Video menu.)
          if (!event.key.repeat) {
            auto &fs = ps1::gpu::filterSettings();
            const auto next = fs.currentWindowMode() == ps1::gpu::WindowMode::Fullscreen
                                  ? ps1::gpu::WindowMode::Windowed
                                  : ps1::gpu::WindowMode::Fullscreen;
            if (applyWindowMode(g_hostWindow, next))
              fmt::print("[display] {}\n", ps1::gpu::windowModeName(next));
          }
        } else if ((event.key.keysym.sym == SDLK_F5 || event.key.keysym.sym == SDLK_F6 ||
                    event.key.keysym.sym == SDLK_F7) &&
                   !(event.key.keysym.mod & KMOD_CTRL)) {
          // Save states (runtime/save_state.h): F5 save, F7 load, F6 next
          // slot (Shift+F6 previous). The display toggles that were here
          // moved to Ctrl+F5/F6/F7.
          if (!event.key.repeat) {
            if (event.key.keysym.sym == SDLK_F5)
              requestStateSave("F5");
            else if (event.key.keysym.sym == SDLK_F7)
              requestStateLoad("F7");
            else
              stepStateSlot((event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1);
          }
        } else if (event.key.keysym.sym == SDLK_F7 && !event.key.repeat) {
          // Scaling (Ctrl+F7): integer <-> fit.
          auto &fs = ps1::gpu::filterSettings();
          fs.setScaling(ps1::gpu::cycleScaling(fs.currentScaling(),
                                               (event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1));
          fmt::print("[display] scaling: {}\n", ps1::gpu::scalingName(fs.currentScaling()));
        } else if (event.key.keysym.sym == SDLK_F8 || event.key.keysym.sym == SDLK_F10) {
          // Brightness (F8) / gamma (F10) in tenths; Shift lowers; held, it
          // keeps stepping. Shows on the OSD; Ctrl resets to neutral.
          auto &fs = ps1::gpu::filterSettings();
          const bool bright = event.key.keysym.sym == SDLK_F8;
          auto &v = bright ? fs.brightness : fs.gamma;
          const float lo = bright ? ps1::gpu::kBrightnessMin : ps1::gpu::kGammaMin;
          const float hi = bright ? ps1::gpu::kBrightnessMax : ps1::gpu::kGammaMax;
          const float n = (event.key.keysym.mod & KMOD_CTRL)
                              ? (bright ? 0.0f : 1.0f)
                              : ps1::gpu::stepTenthsIn(v.load(std::memory_order_relaxed),
                                                       (event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1,
                                                       lo, hi);
          v.store(n, std::memory_order_relaxed);
          ps1::gpu::osd().showValue(bright ? ps1::gpu::OsdBanner::Brightness
                                           : ps1::gpu::OsdBanner::Gamma,
                                    static_cast<int>(std::lround(n * 10.0f)), 1500);
          fmt::print("[display] {} {:.1f}\n", bright ? "brightness" : "gamma", n);
        } else if (event.key.keysym.sym == SDLK_F3 && !event.key.repeat) {
          // Screen filter: F3 next, Shift+F3 previous.
          auto &fs = ps1::gpu::filterSettings();
          fs.set(ps1::gpu::cycleScreenFilter(fs.current(),
                                             (event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1));
          fmt::print("[display] filter: {}\n", ps1::gpu::screenFilterName(fs.current()));
        } else if (event.key.keysym.sym == SDLK_F4 && !event.key.repeat) {
          // Scanline strength: 25%, 50%, 75%, 100%, then round again
          // (Shift+F4 goes down).
          auto &fs = ps1::gpu::filterSettings();
          const float cur = fs.scanlineStrength.load(std::memory_order_relaxed);
          int step = static_cast<int>(cur * 4.0f + 0.5f) +
                     ((event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1);
          step = step > 4 ? 1 : step < 1 ? 4 : step;
          fs.scanlineStrength.store(step * 0.25f, std::memory_order_relaxed);
          fmt::print("[display] scanline strength {:.2f}\n", step * 0.25f);
        } else if (event.key.keysym.sym == SDLK_F5) {
          // CRT curvature (Ctrl+F5) in tenths, 0 (flat) to 1 (Ctrl+Shift+F5 lowers it);
          // held, it keeps stepping, like a slider.
          auto &fs = ps1::gpu::filterSettings();
          const float c = ps1::gpu::stepTenths(fs.crtCurvature.load(std::memory_order_relaxed),
                                               (event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1);
          fs.crtCurvature.store(c, std::memory_order_relaxed);
          fmt::print("[display] CRT curvature {:.1f}{}\n", c,
                     fs.current() == ps1::gpu::ScreenFilter::Crt ? "" : " (shows with the CRT filter)");
        } else if (event.key.keysym.sym == SDLK_F6 && !event.key.repeat) {
          // Video signal: Ctrl+F6 towards rf, Ctrl+Shift+F6 back towards rgb.
          auto &fs = ps1::gpu::filterSettings();
          fs.setSignal(ps1::gpu::cycleVideoSignal(fs.currentSignal(),
                                                  (event.key.keysym.mod & KMOD_SHIFT) ? -1 : 1));
          fmt::print("[display] signal: {}\n", ps1::gpu::videoSignalName(fs.currentSignal()));
        } else if (g_debug && g_bindings.debugMenuKey != SDLK_UNKNOWN &&
                   event.key.keysym.sym == g_bindings.debugMenuKey) {
          if (!event.key.repeat)
            requestDebugMenu(SDL_GetKeyName(g_bindings.debugMenuKey));
        } else if (g_bindings.bugReportKey != SDLK_UNKNOWN &&
                   event.key.keysym.sym == g_bindings.bugReportKey) {
          if (!event.key.repeat) {
            g_bugReportRequest.store(kReportKey, std::memory_order_relaxed);
            fmt::print("[bugreport] requested ({})\n", SDL_GetKeyName(g_bindings.bugReportKey));
          }
        } else if (g_bindings.mapKey != SDLK_UNKNOWN &&
                   event.key.keysym.sym == g_bindings.mapKey) {
          g_mapKeyDown.store(true, std::memory_order_relaxed);
        } else if (g_bindings.fastForwardKey != SDLK_UNKNOWN &&
                   event.key.keysym.sym == g_bindings.fastForwardKey) {
          if (!event.key.repeat) {
            ffByKey = true;
            g_fastForwardHeld.store(true, std::memory_order_relaxed);
            ffNote(true, "key", SDL_GetKeyName(event.key.keysym.sym));
          }
        } else if (const uint16_t btn = g_bindings.key(event.key.keysym.sym)) {
          // Printed on every press: a button that does nothing in the game is
          // a different problem from a key that never reached the pad.
          if (!event.key.repeat)
            fmt::print(stderr, "[pad] {} -> {}\n", SDL_GetKeyName(event.key.keysym.sym),
                       ps1::input::padButtonName(btn));
          if (btn == ps1::input::BTN_TRIANGLE && !event.key.repeat)
            requestTitleSettings("triangle", 6); // TITLE itself ignores Triangle
          // Only a fresh press: a repeat of a key held over from a host menu
          // (whose press the menu took) must not reach the game.
          if (!event.key.repeat)
            held.set(ps1::input::HeldButtons::Keyboard, btn, true, padSink);
        }
        break;
      case SDL_KEYUP:
        if (g_bindings.mapKey != SDLK_UNKNOWN && event.key.keysym.sym == g_bindings.mapKey)
          g_mapKeyDown.store(false, std::memory_order_relaxed);
        else if (g_bindings.fastForwardKey != SDLK_UNKNOWN &&
            event.key.keysym.sym == g_bindings.fastForwardKey) {
          ffByKey = false;
          g_fastForwardHeld.store(ffByPad || ffByTouch, std::memory_order_relaxed);
          ffNote(false, "key", SDL_GetKeyName(event.key.keysym.sym));
        } else if (const uint16_t btn = g_bindings.key(event.key.keysym.sym))
          held.set(ps1::input::HeldButtons::Keyboard, btn, false, padSink);
        break;
      case SDL_CONTROLLERBUTTONDOWN:
      case SDL_CONTROLLERBUTTONUP:
        if (event.type == SDL_CONTROLLERBUTTONDOWN)
          dismissDumpNotice();
        if (event.type == SDL_CONTROLLERBUTTONDOWN)
          notePromptChange(
              promptDevice.onPadButton(padFamilyOf(event.cbutton.which), eventMs));
        if (event.cbutton.button == g_bindings.mapButton) {
          g_mapPadDown.store(event.type == SDL_CONTROLLERBUTTONDOWN, std::memory_order_relaxed);
        } else if (g_bindings.isFastForwardButton(event.cbutton.button,
                                                  padFamilyOf(event.cbutton.which))) {
          if (event.type == SDL_CONTROLLERBUTTONDOWN) {
            r3.down(eventMs);
          } else {
            r3.up(eventMs);
            if (!r3ToGame) // what a tap sends to the game
              ffTapButton =
                  g_bindings.pad(event.cbutton.button, padFamilyOf(event.cbutton.which));
          }
        } else if (uint16_t btn = g_bindings.pad(event.cbutton.button,
                                                 padFamilyOf(event.cbutton.which))) {
          if (btn == ps1::input::BTN_TRIANGLE && event.type == SDL_CONTROLLERBUTTONDOWN)
            requestTitleSettings("triangle", 6); // TITLE itself ignores Triangle
          if (event.type == SDL_CONTROLLERBUTTONDOWN) // as the keys', on every press
            fmt::print(stderr, "[pad] {} -> {}\n",
                       SDL_GameControllerGetStringForButton(
                           static_cast<SDL_GameControllerButton>(event.cbutton.button)),
                       ps1::input::padButtonName(btn));
          held.set(ps1::input::HeldButtons::PadButtons, btn,
                   event.type == SDL_CONTROLLERBUTTONDOWN, padSink);
        }
        if (event.cbutton.button < 32) {
          const uint32_t bit = 1u << event.cbutton.button;
          padDownMask = event.type == SDL_CONTROLLERBUTTONDOWN ? padDownMask | bit
                                                               : padDownMask & ~bit;
          padDownMaskForGate = padDownMask;
          const bool chord = g_bindings.bugReportChordHeld(padDownMask);
          if (chord && !reportChordHeld) {
            g_bugReportRequest.store(kReportPad, std::memory_order_relaxed);
            fmt::print("[bugreport] requested (controller)\n");
            // A fast-forward button in the chord is not a fast-forward hold.
            const auto &c = g_bindings.bugReportChord;
            if (std::find(c.begin(), c.end(), g_bindings.fastForwardButton) != c.end())
              r3.cancel();
          }
          reportChordHeld = chord;
          const bool debugChord = g_debug && g_bindings.debugMenuChordHeld(padDownMask);
          if (debugChord && !debugChordHeld)
            requestDebugMenu("controller");
          debugChordHeld = debugChord;
          // Save states: each chord acts once when it closes; its buttons
          // (and a lead Select, until it is clear it is no chord) are hidden
          // from the game (runtime/input/state_chord.h).
          stateGateFam = padFamilyOf(event.cbutton.which);
          stateGateStep(SDL_GetTicks64());
        }
        break;
      case SDL_CONTROLLERAXISMOTION:
        notePromptChange(
            promptDevice.onPadAxis(padFamilyOf(event.caxis.which), event.caxis.value, eventMs));
        // One guest byte, read racily from this thread: a stale value only
        // costs one stick event's worth of the old meaning.
        ps1::input::applyControllerAxis(
            event.caxis.axis, event.caxis.value, padSink, held,
            firstPersonFlag && memory.ramPtr()[firstPersonFlag & 0x1FFFFF] != 0);
        break;
      case SDL_CONTROLLERDEVICEADDED: { // `which` is a device index here
        // SDL also reports the pads already open at start-up: skip those.
        const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(event.cdevice.which);
        if (SDL_GameControllerFromInstanceID(id))
          break;
        if (SDL_GameController *pad = SDL_GameControllerOpen(event.cdevice.which)) {
          gamepads.push_back(pad);
          announceController(pad);
        }
        break;
      }
      case SDL_CONTROLLERDEVICEREMOVED: { // `which` is an instance ID here
        auto it = std::find_if(gamepads.begin(), gamepads.end(), [&](SDL_GameController *c) {
          return SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)) == event.cdevice.which;
        });
        if (it == gamepads.end())
          break;
        SDL_GameControllerClose(*it);
        gamepads.erase(it);
        // Whatever the pads held is let go: a button, stick or R3 held as the
        // pad dropped would otherwise stay down.
        r3.cancel();
        g_mapPadDown.store(false, std::memory_order_relaxed);
        padDownMask = 0;
        padDownMaskForGate = 0;
        reportChordHeld = debugChordHeld = false;
        held.releaseSource(ps1::input::HeldButtons::PadButtons, padSink);
        held.releaseSource(ps1::input::HeldButtons::Stick, padSink);
        held.releaseSource(ps1::input::HeldButtons::RightStick, padSink);
        fmt::print("[Input] GameController disconnected ({} left)\n", gamepads.size());
        if (gamepads.empty()) {
          SDL_SetWindowTitle(g_hostWindow, "Itinerant Tale");
          notePromptChange(promptDevice.onAllPadsRemoved(eventMs));
          touchPrompts(promptDevice, eventMs);
        } else {
          announceController(gamepads.back());
        }
        break;
      }
      }
    }
    // Apply the shared R3 button: fast forward while held, a pulse to the
    // game after a tap.
    r3.update(SDL_GetTicks64());
    stateGateStep(SDL_GetTicks64());
    if (r3.holding() != ffByPad) {
      ffByPad = r3.holding();
      g_fastForwardHeld.store(ffByKey || ffByPad || ffByTouch, std::memory_order_relaxed);
      ffNote(ffByPad, "pad",
             g_bindings.fastForwardButton >= 0
                 ? SDL_GameControllerGetStringForButton(
                       static_cast<SDL_GameControllerButton>(g_bindings.fastForwardButton))
                 : "?");
    }
    // The touch buttons (Android): their own source, as a gamepad's buttons;
    // the ">>" button is fast forward while held.
    if (const uint32_t t = hostTouchButtons(); t != touchHeld) {
      for (uint32_t bit = 1; bit <= 0x8000u; bit <<= 1) {
        if (!((t ^ touchHeld) & bit))
          continue;
        if (bit == ps1::input::BTN_TRIANGLE && (t & bit))
          requestTitleSettings("triangle", 6); // TITLE itself ignores Triangle
        held.set(ps1::input::HeldButtons::Touch, static_cast<uint16_t>(bit), (t & bit) != 0,
                 padSink);
      }
#if defined(__ANDROID__)
      if (const bool ff = (t & ps1::platform::kTouchFastForward) != 0; ff != ffByTouch) {
        ffByTouch = ff;
        g_fastForwardHeld.store(ffByKey || ffByPad || ffByTouch, std::memory_order_relaxed);
      }
#endif
      touchHeld = t;
    }
    if (r3.gameButton() != r3ToGame) {
      r3ToGame = r3.gameButton();
      if (ffTapButton)
        held.set(ps1::input::HeldButtons::PadButtons, ffTapButton, r3ToGame, padSink);
    }

    // The hardware tick used to run here, once per presented frame, which tied
    // the CDROM and the root counters to the compositor.  Measured during
    // play: this loop ran between 32 and 54 frames per second while the guest
    // pump held 59, so the root counters -- the clock Crash reads for
    // velocity -- lost up to a third of their rate and the game moved in slow
    // motion, worse the more there was to draw.  It now rides the game
    // thread's own 60 Hz pump; see vblankTick.

    // The dump check's verdict, once it arrives (a cached one at once, a
    // fresh hash some seconds in): a bad dump gets a notice until a key or
    // button is pressed, then it is not shown again for this image.
    if (auto o = discVerifier.takeOutcome();
        o && ps1::cdrom::verdictNeedsNotice(o->verdict) &&
        !ps1::cdrom::noticeDismissed(kDumpNoticeFile, o->key)) {
      g_dumpNoticeKey = o->key;
      ps1::gpu::osd().showNotice(makeDumpNotice(g_dumpNoticeImage, g_dumpNoticeGame));
      fmt::print("[disc] showing the bad-dump notice\n");
    }

    // The title screen's "Settings" hint, while the wheel waits for input.
    {
      static int hintIcons = -2;
      const bool want = vs_title_menu_active() && !vs_title_settings_entry_active() &&
                        g_settingsPause.load(std::memory_order_acquire) == 0;
      const int iconsNow = g_promptIcons.load(std::memory_order_relaxed);
      if (want && (!ps1::gpu::osd().hintShown() || iconsNow != hintIcons)) {
        ps1::gpu::osd().showHint(makeTitleHint(iconsNow));
        hintIcons = iconsNow;
      } else if (!want && ps1::gpu::osd().hintShown()) {
        ps1::gpu::osd().hideHint();
      }
    }

    // The Settings menu, with the game paused on the title screen, or the
    // debug menu, with it paused anywhere. What the pad held when it opened
    // is let go first (its release goes to the menu), so the game sees no
    // button when it carries on.
    const bool settingsWaits = g_settingsPause.load(std::memory_order_acquire) == 1;
    if (running && (settingsWaits || g_debugPause.load(std::memory_order_acquire) == 1)) {
      held.releaseSource(ps1::input::HeldButtons::Keyboard, padSink);
      held.releaseSource(ps1::input::HeldButtons::PadButtons, padSink);
      held.releaseSource(ps1::input::HeldButtons::Stick, padSink);
      held.releaseSource(ps1::input::HeldButtons::RightStick, padSink);
      held.releaseSource(ps1::input::HeldButtons::Touch, padSink);
      g_mapKeyDown.store(false, std::memory_order_relaxed);
      g_mapPadDown.store(false, std::memory_order_relaxed);
      padDownMask = padDownMaskForGate = 0;
      reportChordHeld = debugChordHeld = false;
      r3.cancel();
      ffByKey = ffByPad = ffByTouch = false;
      touchHeld = 0;
      g_fastForwardHeld.store(false, std::memory_order_relaxed);
      ps1::gpu::osd().hideHint();
      g_audioPaused.store(true, std::memory_order_relaxed);
      const bool bestiary = settingsWaits && g_bestiaryPause.load(std::memory_order_acquire);
      if (!(bestiary        ? runBestiaryMenu(renderer, gamepads, memory)
            : settingsWaits ? runSettingsMenu(renderer, gamepads)
                            : runDebugMenu(renderer, gamepads, memory)))
        running = false;
      // Touch is a level, not an edge: a finger still on a button the menu
      // used is not a new press for the game (only its release is seen).
      touchHeld = hostTouchButtons();
      g_audioPaused.store(false, std::memory_order_relaxed);
      (settingsWaits ? g_settingsPause : g_debugPause).store(2, std::memory_order_release);
      r3 = makeFfHold(); // the Controls screen may have moved fast forward
      // The Settings menu may have changed "Button prompts follow".
      promptDevice.setMode(
          static_cast<ps1::input::PromptMode>(g_promptMode.load(std::memory_order_relaxed)));
      publishPrompts();
      continue;
    }

    // 2. Render -- only when the guest has produced a new frame. Paced
    // (black frame insertion, Classic Framerate): once per display refresh,
    // as the cadence says (frame_pacing.h, PacedPresenting).
    g_pollProbe.noteDrain(ps1::gpu::steadyNowNs());
    const bool pacedNow = paced.update(renderer, static_cast<bool>(step));
    if (pacedNow)
      paced.beforeRender(renderer, gpu);
    uint32_t vblankNow =
        ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
    if (!pacedNow && vblankNow == presentedVBlank && !g_shutdown_requested &&
        !gameFinished.load(std::memory_order_acquire))
      continue;
    // Classic Framerate where the display can't be paced (not a multiple of
    // 60 Hz, or VRR): a new picture only every other VBlank, in step with
    // the game's own; the one on screen stays until then.
    if (!pacedNow && paced.holdUnpaced(vblankNow, presentedVBlank, gpu) &&
        !g_shutdown_requested && !gameFinished.load(std::memory_order_acquire)) {
      presentedVBlank = vblankNow;
      continue;
    }
    if (!pacedNow && paced.limitUnpaced()) // frame-rate cap: show the newest frame, on time
      vblankNow = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
    presentedVBlank = vblankNow;
    if (!renderer.processEvents()) {
      running = false;
      continue;
    }
    // PS1_PRESENT_TIMING=1: the presenter's time per frame (compose, upload,
    // draw, swap), averaged over 300 frames (the internal-resolution cost).
    static const bool presentTiming = [] {
      const char *e = std::getenv("PS1_PRESENT_TIMING");
      return e && *e && std::strcmp(e, "0") != 0;
    }();
    const auto presentStart = std::chrono::steady_clock::now();
    {
      ps1::prof::Scope prof_(ps1::prof::Present);
      renderer.renderFrame();
    }
    g_secondScreen.update(memory, SDL_GetTicks64());
    paced.afterRender(renderer, vblankNow);
    if (presentTiming) {
      static double sum = 0, worst = 0;
      static int frames = 0;
      const double ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - presentStart)
                            .count();
      sum += ms;
      worst = std::max(worst, ms);
      if (++frames == 300) {
        fmt::print("[perf] present {}x: {:.2f} ms avg, {:.2f} max (300 frames, vblank {}, "
                   "t {:.0f} ms)\n",
                   gpu.internalRes(), sum / frames, worst, vblankNow,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                             g_runStart)
                       .count());
        sum = worst = 0;
        frames = 0;
      }
    }
    if (pacingLog) {
      const auto ds = gpu.displayStateSnapshot();
      const uint32_t dx = ds.x0, dy = ds.y0;
      std::fprintf(pacingLog, "%.3f %u %u\n",
                   std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - g_runStart)
                       .count(),
                   vblankNow, dx);
    }

    frameCount++;
    ps1::metrics::count("frames");

    // Capture at a chosen frame, not only at shutdown: the game clears VRAM
    // every frame, so a shutdown-only dump always catches it freshly wiped.
    //
    // The threshold counts VBlanks, not iterations of this loop.  This loop is
    // paced by the SDL renderer's vsync and has been measured anywhere from 39
    // to 59 iterations per second depending on compositor load, while the game
    // thread advances on the steady 60 Hz vblankThread.  Anchoring on
    // frameCount therefore captured a different point of the intro on every
    // run -- sometimes the logo screen, sometimes the black gap after it --
    // which is what made the golden frame look non-deterministic.
    if (const char *atFrame = std::getenv("PS1_VRAM_DUMP_FRAME")) {
      const uint32_t vblanks =
          ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
      if (!frameDumpWritten && vblanks >= std::strtoul(atFrame, nullptr, 10)) {
        const char *path = std::getenv("PS1_VRAM_DUMP_PATH");
        frameDumpWritten =
            ps1::gpu::writeVramPpm(gpu, path ? path : "/tmp/vram_frame.ppm");
      }
    }

    // Primitive census over a VBlank window: `PS1_CENSUS=<from>:<to>`.
    if (censusTo != 0) {
      const uint32_t vblanks =
          ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire);
      if (!censusStarted && vblanks >= censusFrom) {
        censusStarted = true;
        gpu.censusReset();
      } else if (censusStarted && !censusWritten && vblanks >= censusTo) {
        censusWritten = true;
        gpu.censusDump("/tmp/census.txt");
        fmt::print(stderr, "[census] written at vsync {}\n", vblanks);
      }
    }

    // Filmstrip: `PS1_SHOT_EVERY=<n>` writes a VRAM dump every n VBlanks into
    // `PS1_SHOT_DIR`, named by VBlank.  One run then answers "did the screen
    // change, and when" without re-running per question -- which is the only
    // way to see whether a scripted button press had any effect.
    if (shotEvery != 0) {
      // Named on the script's clock: a loaded state doesn't overwrite shots.
      const uint32_t vblanks =
          ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_acquire) +
          g_stateVblankShift.load(std::memory_order_relaxed);
      const uint32_t bucket = vblanks / shotEvery;
      if (bucket != lastShotBucket && vblanks >= shotFrom) {
        lastShotBucket = bucket;
        ps1::gpu::writeVramPpm(gpu,
                    fmt::format("{}/shot_{:05}.ppm", shotDir, vblanks).c_str());
        // What the display shows (display area, 15- or 24-bit).
        // The presented frame (the VBlank snapshot), so shots show what the
        // window shows.
        ps1::gpu::writeDisplaySnapshotPpm(gpu,
                    fmt::format("{}/disp_{:05}.ppm", shotDir, vblanks).c_str());
        // PS1_INTERNAL_RES / widescreen: the same snapshot from the shadow or
        // the wide buffer (none for a 4:3 frame in widescreen).
        if (gpu.internalRes() > 1 || gpu.wideWidth() > 320) {
          std::vector<uint8_t> hi;
          uint32_t hw = 0, hh = 0;
          if (gpu.copyHiResSnapshot(hi, hw, hh))
            if (std::FILE *out = std::fopen(
                    fmt::format("{}/hires_{:05}.ppm", shotDir, vblanks).c_str(), "wb")) {
              std::fprintf(out, "P6\n%u %u\n255\n", hw, hh);
              std::fwrite(hi.data(), 1, hi.size(), out);
              std::fclose(out);
            }
        }
        // The window's look: the same snapshot through the screen filters,
        // rendered by the presenter offscreen at PS1_SHOT_FILTER_SIZE (WxH,
        // default 1280x960) into filt_<vblank>_<filter>.ppm. Which filters:
        // PS1_SHOT_FILTERS ("all", a list like "crt,lcd", or CRT curvatures
        // like "crt@0,crt@0.5,crt@1", written as filt_<vblank>_crt-c0.5;
        // "none" is skipped); by default the current one, if not plain
        // "none".
        // PS1_SHOT_SIGNALS ("all" or a list like "rgb,composite") shoots
        // each of those filters (by default the current one, "none"
        // included) through each video signal, as filt_<vblank>_crt+rf.
        static const std::vector<ps1::gpu::FilterShot> shotFilters = [] {
          std::vector<std::string> errors;
          std::vector<ps1::gpu::FilterShot> v;
          if (const char *e = std::getenv("PS1_SHOT_FILTERS"))
            v = ps1::gpu::parseScreenFilterList(e, errors);
          for (const auto &err : errors)
            fmt::print(stderr, "[display] PS1_SHOT_FILTERS: {}\n", err);
          return v;
        }();
        static const std::vector<ps1::gpu::VideoSignal> shotSignals = [] {
          std::vector<std::string> errors;
          std::vector<ps1::gpu::VideoSignal> v;
          if (const char *e = std::getenv("PS1_SHOT_SIGNALS"))
            v = ps1::gpu::parseVideoSignalList(e, errors);
          for (const auto &err : errors)
            fmt::print(stderr, "[display] PS1_SHOT_SIGNALS: {}\n", err);
          return v;
        }();
        static const std::pair<uint32_t, uint32_t> shotFilterSize = [] {
          unsigned w = 1280, h = 960;
          if (const char *e = std::getenv("PS1_SHOT_FILTER_SIZE"))
            if (std::sscanf(e, "%ux%u", &w, &h) != 2 || w == 0 || h == 0 || w > 8192 ||
                h > 8192)
              w = 1280, h = 960;
          return std::pair<uint32_t, uint32_t>{w, h};
        }();
        std::vector<ps1::gpu::FilterShot> want = shotFilters;
        const ps1::gpu::FilterParams now = ps1::gpu::filterSettings().params();
        if (want.empty()) // the current look; dropped below if it is plain "none"
          want.push_back({now.filter, -1.0f,
                          now.signal != ps1::gpu::VideoSignal::Rgb ? static_cast<int>(now.signal)
                                                                   : -1});
        if (!shotSignals.empty()) {
          std::vector<ps1::gpu::FilterShot> crossed;
          for (const auto &f : want)
            for (ps1::gpu::VideoSignal sg : shotSignals) {
              ps1::gpu::FilterShot c = f;
              c.signal = static_cast<int>(sg);
              crossed.push_back(c);
            }
          want = std::move(crossed);
        }
        std::vector<ps1::gpu::FilterParams> params;
        // Plain "none" is the disp_* shot already (and would resize the
        // Vulkan prescale image twice per shot); "none" through a signal
        // other than rgb is drawn by the shader, so it stays.
        std::erase_if(want, [&](const ps1::gpu::FilterShot &s) {
          const auto sg = s.signal >= 0 ? static_cast<ps1::gpu::VideoSignal>(s.signal) : now.signal;
          return s.filter == ps1::gpu::ScreenFilter::None && sg == ps1::gpu::VideoSignal::Rgb;
        });
        for (const auto &s : want)
          params.push_back(s.params(now));
        std::vector<std::vector<uint8_t>> pix;
        const auto [fw, fh] = shotFilterSize;
        if (!params.empty())
          renderer.capture(params, fw, fh, pix); // one snapshot for all of them
        for (size_t i = 0; i < pix.size(); ++i) {
          const std::string name = want[i].name();
          if (pix[i].empty()) {
            fmt::print(stderr, "[display] filter shot '{}' failed\n", name);
            continue;
          }
          const std::string path = fmt::format("{}/filt_{:05}_{}.ppm", shotDir, vblanks, name);
          if (std::FILE *out = std::fopen(path.c_str(), "wb")) {
            std::fprintf(out, "P6\n%u %u\n255\n", fw, fh);
            std::fwrite(pix[i].data(), 1, pix[i].size(), out);
            std::fclose(out);
          }
        }
        // PS1_SHOT_WINDOW=1: what the window shows, at its drawable size
        // (current filter, signal and scaling, black around the picture),
        // rendered offscreen into win_<vblank>.ppm. Shows the layout: the
        // integer rectangle in full screen, the bars, the re-fit on a mode
        // change.
        static const bool shotWindow = [] {
          const char *e = std::getenv("PS1_SHOT_WINDOW");
          return e && *e && std::strcmp(e, "0") != 0;
        }();
        int winW = 0, winH = 0;
        if (shotWindow && g_hostWindow)
          SDL_GetWindowSizeInPixels(g_hostWindow, &winW, &winH);
        if (winW > 0 && winH > 0 && winW <= 8192 && winH <= 8192) {
          std::vector<std::vector<uint8_t>> win;
          if (renderer.capture({now}, static_cast<uint32_t>(winW), static_cast<uint32_t>(winH),
                               win) &&
              !win.empty() && !win[0].empty()) {
            const std::string path = fmt::format("{}/win_{:05}.ppm", shotDir, vblanks);
            if (std::FILE *out = std::fopen(path.c_str(), "wb")) {
              std::fprintf(out, "P6\n%d %d\n255\n", winW, winH);
              std::fwrite(win[0].data(), 1, win[0].size(), out);
              std::fclose(out);
            }
          } else {
            fmt::print(stderr, "[display] window shot failed\n");
          }
        }
      }
    }

    // PS1_WATCH=0x80032114,0x... prints those guest words (diagnostics).
    static const std::vector<uint32_t> watch = [] {
      std::vector<uint32_t> v;
      if (const char *e = std::getenv("PS1_WATCH"))
        for (std::string t; *e; ++e) {
          if (*e != ',')
            t += *e;
          if (*e == ',' || e[1] == 0) {
            if (!t.empty())
              v.push_back(static_cast<uint32_t>(std::stoul(t, nullptr, 16)));
            t.clear();
          }
        }
      return v;
    }();

    // Status every 5 seconds
    if (frameCount % 300 == 0) {
      fmt::print("[Frame {}] I_STAT=0x{:04X} I_MASK=0x{:04X}\n", frameCount,
                 irqCtrl.readIStat(), irqCtrl.readIMask());
      if (bios.nativeIrq())
        fmt::print("[Frame {}] native IRQs taken: {}\n", frameCount,
                   bios.nativeIrqCount());
    }
    // PS1_SPEED_REPORT=1: guest VBlanks per wall second, every 2 s, as a
    // multiple of real time (NTSC 59.94 Hz). Under --speed max.
    {
      static const bool speedReport = std::getenv("PS1_SPEED_REPORT") != nullptr;
      static auto t0 = std::chrono::steady_clock::now();
      static uint32_t v0 = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
      if (speedReport) {
        const auto now = std::chrono::steady_clock::now();
        const double secs = std::chrono::duration<double>(now - t0).count();
        if (secs >= 2.0) {
          // Game frames: display-area flips (counted when PS1_METRICS is set).
          static uint64_t f0 = 0;
          const uint64_t f = ps1::metrics::get("gp1.display_area");
          const uint32_t v = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
          fmt::print("[speed] {:.2f}x real time ({} VBlanks in {:.2f} s, vsync={}), {:.1f} game "
                     "frames/s\n",
                     (v - v0) / secs / 59.94, v - v0, secs, v, (f - f0) / secs);
          t0 = now;
          v0 = v;
          f0 = f;
        }
      }
    }
    // Main RAM only, read raw: an I/O address would have read side
    // effects on another thread. Every 300 frames, or (PS1_WATCH_CHANGES=1)
    // every frame for the words that changed.
    {
      static const bool watchChanges = std::getenv("PS1_WATCH_CHANGES") != nullptr;
      static std::vector<uint32_t> lastWatch(watch.size(), 0xDEADBEEFu);
      for (size_t k = 0; k < watch.size(); ++k) {
        const uint32_t a = watch[k];
        const uint32_t phys = ps1::Memory::toPhysical(a) & 0x1FFFFFu;
        uint32_t v = 0;
        std::memcpy(&v, memory.ramPtr() + (phys & ~3u), 4);
        if (watchChanges ? v != lastWatch[k] : frameCount % 300 == 0)
          fmt::print("[Watch] f{} 0x{:08X} = 0x{:08X}\n", frameCount, a, v);
        lastWatch[k] = v;
      }
    }

    // Check if game thread ended
    if (gameFinished.load(std::memory_order_acquire)) {
      fmt::print("[Main] Game thread finished at frame {}\n", frameCount);
      running = false;
    }

    if (g_shutdown_requested) {
      fmt::print("[Main] Shutdown signal received at frame {}\n", frameCount);
      running = false;
    }

    // Frame pacing comes from the guest VBlank (step 2), not from vsync.
  }

  if (const char *vramDump = std::getenv("PS1_VRAM_DUMP_PATH")) {
    if (!frameDumpWritten)
      ps1::gpu::writeVramPpm(gpu, vramDump);
  }
  gpu.publishMetrics();
  ps1::metrics::dumpJson();
  reportClocks(frameCount);
  dumpWriteGuard();
  // A bug report asked for just before quitting is finished first: the exit
  // below may _Exit, which would cut the writer thread off mid-folder.
  if (g_bugReports.busy()) {
    fmt::print("[bugreport] finishing the report in progress...\n");
    if (!g_bugReports.waitIdle(10000))
      fmt::print(stderr, "[bugreport] still writing after 10 s; it may be incomplete\n");
  }

  // Cleanup

  g_hostQuitting.store(true, std::memory_order_release);
  g_settingsPause.store(2, std::memory_order_release); // a paused title lets go
  g_debugPause.store(2, std::memory_order_release);    // and a paused debug menu

  // Wait for game thread (with timeout)
  if (gameThread.joinable()) {
    gameFinished.store(true, std::memory_order_release); // shutdown signal
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!gameThreadDone.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (gameThreadDone.load(std::memory_order_acquire)) {
      gameThread.join(); // lambda returned -- safe to join
    } else {
      // Game thread is still inside guest code (a
      // tight polling loop that does not check `gameFinished`).  Detaching
      // and letting destructors run is UB -- the thread will be reading
      // `Bios::cdEventQueue_` etc. while we destruct them.  Skip C++
      // destructors entirely and exit immediately; the OS will reclaim
      // memory and SDL/audio handles.
      fmt::print("[Main] Game thread did not finish in 2s -- forcing exit "
                 "(skipping destructors to avoid UAF race)\n");
      reportClocks(frameCount);
      fmt::print("Simulation ended after {} frames.\n", frameCount);
      // Re-publish: the game thread kept issuing GP0 words during the 2s
      // deadline above.  publishMetrics() only hands over what has accrued
      // since the call before the join, so this adds those words without
      // doubling the ones already reported.
      gpu.publishMetrics();
      ps1::metrics::dumpJson();
      ps1::gpu::texrep::controller().flush(2000); // queued texture dumps
      ps1::debug::finishLogCapture("game quit (forced exit)");
      std::_Exit(0);
    }
  }

  // Join vblank ticker (gameFinished is already set above, so it will exit)


  if (audioDevice > 0) {
    SDL_CloseAudioDevice(audioDevice);
  }
  for (SDL_GameController *pad : gamepads)
    SDL_GameControllerClose(pad);
  g_secondScreen.shutdown();
  renderer.destroy();
  SDL_Quit();
  ps1::gpu::texrep::controller().flush(10000); // queued texture dumps

  fmt::print("Simulation ended after {} frames.\n", frameCount);
  return 0;
}
