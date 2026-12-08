#include "runtime/psyq/psyq_registry.h"

#include <algorithm>
#include "runtime/bios/bios.h"
#include "runtime/psyq/psyq_font.h"
#include "runtime/psyq/psyq_hle.h"
#include "runtime/psyq/psyq_libapi.h"
#include "runtime/psyq/psyq_libcd.h"
#include "runtime/psyq/psyq_libc.h"
#include "runtime/psyq/psyq_libetc.h"
#include "runtime/psyq/psyq_libgpu.h"
#include "runtime/psyq/psyq_libgte.h"
#include "runtime/psyq/psyq_pad.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/metrics.h"
#include "runtime/release.h"

#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace {

std::unordered_map<std::string, PsyqHleFn> &registry() {
  static std::unordered_map<std::string, PsyqHleFn> instance;
  return instance;
}

bool g_defaults_initialized = false;

} // namespace

void psyq_register(const char *name, PsyqHleFn fn) {
  registry()[name] = fn;
}

namespace {
std::unordered_map<std::string, PsyqHleFn> &hookRegistry() {
  static std::unordered_map<std::string, PsyqHleFn> instance;
  return instance;
}
std::unordered_set<std::string> &argHooks() {
  static std::unordered_set<std::string> instance;
  return instance;
}
} // namespace

void psyq_register_entry_hook(const char *name, PsyqHleFn fn) {
  hookRegistry()[name] = fn;
}

namespace {
// Arguments an entry hook replaces (a0..a3), applied after the restore.
thread_local uint32_t g_args[4];
thread_local uint32_t g_argMask = 0;
// Other registers an entry hook replaces on purpose (psyq_entry_hook_set_reg).
thread_local uint32_t g_regs[32];
thread_local uint32_t g_regMask = 0;
} // namespace
void psyq_register_arg_hook(const char *name, PsyqHleFn fn) {
  hookRegistry()[name] = fn;
  argHooks().insert(name);
}

void psyq_entry_hook(const char *name, recomp_context *ctx) {
  // Hooks are written against the base release's addresses; on another
  // release only the ones its table ported may run (runtime/release.h).
  if (!ps1::release::hookAllowed(name)) {
    static std::unordered_set<std::string> refused;
    if (refused.insert(name).second)
      fmt::print(stderr, "[release] entry hook '{}' is off on {}: not ported\n", name,
                 ps1::release::current().serial);
    return;
  }
  auto &reg = hookRegistry();
  auto it = reg.find(name);
  if (it == reg.end()) {
    static std::unordered_set<std::string> warned;
    if (warned.insert(name).second)
      fmt::print(stderr, "[PSYQ] WARN: entry hook '{}' not registered\n", name);
    return;
  }
  // The hook only observes: keep the translated function's arguments intact,
  // except the ones it replaces on purpose (psyq_entry_hook_set_arg).
  uint32_t saved[32];
  for (int i = 0; i < 32; ++i)
    saved[i] = ctx->r[i];
  // A hook may call hooked guest functions: keep the outer hook's choices.
  const uint32_t outerMask = g_argMask;
  uint32_t outerArgs[4];
  std::copy(g_args, g_args + 4, outerArgs);
  g_argMask = 0;
  const uint32_t outerRegMask = g_regMask;
  uint32_t outerRegs[32];
  std::copy(g_regs, g_regs + 32, outerRegs);
  g_regMask = 0;
  it->second(ctx);
  const bool args = argHooks().count(it->first) != 0;
  for (int i = 1; i < 32; ++i)
    if (!args || i < 4 || i > 7)
      ctx->r[i] = saved[i];
  for (int i = 0; i < 4; ++i)
    if (g_argMask & (1u << i))
      ctx->r[4 + i] = g_args[i];
  for (int i = 1; i < 32; ++i)
    if (g_regMask & (1u << i))
      ctx->r[i] = g_regs[i];
  g_regMask = outerRegMask;
  std::copy(outerRegs, outerRegs + 32, g_regs);
  g_argMask = outerMask;
  std::copy(outerArgs, outerArgs + 4, g_args);
}

void psyq_entry_hook_set_reg(int index, uint32_t value) {
  if (index < 1 || index > 31)
    return;
  g_regs[index] = value;
  g_regMask |= 1u << index;
}

void psyq_entry_hook_set_arg(int index, uint32_t value) {
  if (index < 0 || index > 3)
    return;
  g_args[index] = value;
  g_argMask |= 1u << index;
}

namespace {
std::unordered_map<std::string, bool> &flagTable() {
  static std::unordered_map<std::string, bool> t = [] {
    std::unordered_map<std::string, bool> m;
    if (const char *e = std::getenv("PS1_FLAGS")) {
      std::string all(e);
      size_t pos = 0;
      while (pos <= all.size()) {
        size_t comma = all.find(',', pos);
        if (comma == std::string::npos)
          comma = all.size();
        if (comma > pos)
          m[all.substr(pos, comma - pos)] = true;
        pos = comma + 1;
      }
    }
    return m;
  }();
  return t;
}
} // namespace

// Called from translated code (the game thread); set once at startup.
bool recomp_flag(const char *name) {
  const auto &t = flagTable();
  if (t.empty())
    return false;
  auto it = t.find(name);
  return it != t.end() && it->second;
}

void recomp_set_flag(const char *name, bool on) { flagTable()[name] = on; }

// Permissive mode: when env var PS1_HLE_PERMISSIVE=1 is set, missing HLE
// implementations log once-per-name and return a NOP instead of aborting.
// Useful for incremental group-by-group integration (e.g. measuring 1.A
// progress without the full 1.B/1.C/1.D coverage in place yet).
namespace {
bool isPermissive() {
  static const bool v = []() {
    const char *e = std::getenv("PS1_HLE_PERMISSIVE");
    return e && std::strcmp(e, "0") != 0 && e[0] != '\0';
  }();
  return v;
}
} // namespace

void psyq_dispatch(const char *name, recomp_context *ctx) {
  // Optional per-call trace gated by `PS1_HLE_TRACE=1`.  Single getenv
  // (cached) so the fast path is just a load+branch.
  // `PS1_HLE_TRACE=1` traces every call; `PS1_HLE_TRACE=<substring>` traces
  // only the names containing it (e.g. `libcd`).  Tracing everything emits
  // thousands of lines a second, which is enough to change the timing of the
  // run being diagnosed -- the filter keeps a targeted trace cheap.
  static const char *s_filter = []() -> const char * {
    const char *e = std::getenv("PS1_HLE_TRACE");
    if (!e || e[0] == '\0' || std::strcmp(e, "0") == 0)
      return nullptr;
    return (std::strcmp(e, "1") == 0) ? "" : e;
  }();
  if (s_filter && (s_filter[0] == '\0' || std::strstr(name, s_filter))) {
    fmt::print(stderr, "[PSYQ] {} (a0={:08X} a1={:08X} a2={:08X} RA={:08X})\n",
               name, ctx->r[4], ctx->r[5], ctx->r[6], ctx->r[31]);
  }

  auto &reg = registry();
  auto it = reg.find(name);
  if (it == reg.end()) {
    if (isPermissive()) {
      static std::unordered_set<std::string> warned;
      if (warned.insert(name).second)
        fmt::print(stderr,
                   "[PSYQ] WARN: function '{}' missing HLE -- NOP "
                   "(PS1_HLE_PERMISSIVE) RA=0x{:08X}\n",
                   name, ctx->r[31]);
      return;
    }
    fmt::print(stderr,
               "[PSYQ] FATAL: function '{}' marked HLE but no "
               "implementation registered (RA=0x{:08X})\n",
               name, ctx->r[31]);
    std::abort();
  }
  if (ps1::metrics::enabled()) {
    std::string key = "hle.";
    key += name;
    ps1::metrics::count(key);
  }
  it->second(ctx);
}

// Generic no-op stub for HLE entries that have no side-effect on early boot
// (e.g. root-counter start/stop, streamed-CD interrupt handlers).  Returns 0
// in v0 so callers that check status see "success".  Use sparingly -- if a
// game actually depends on the function's behaviour, a real implementation
// is needed instead.
static void hle_noop_stub(recomp_context *ctx) {
  ctx->r[ps1::V0] = 0;
}

// Root-counter setup (SetRCnt / StartRCnt / StopRCnt). The real functions
// return 1 for a valid counter; games such as Vagrant Story retry until they
// do. Native-interrupt games get the success value; others keep the old 0.
static void hle_rcnt_stub(recomp_context *ctx) {
  ctx->r[ps1::V0] = (ctx->bios && ctx->bios->nativeIrq()) ? 1 : 0;
}

// Counter index for a spec 0xF2000000+n (n = 0..2), or -1.
static int rcntIndex(uint32_t spec) {
  return (spec >= 0xF2000000u && spec <= 0xF2000002u) ? static_cast<int>(spec & 3) : -1;
}

// SetRCnt(spec, target, mode): record the target and mode. main_host's VBlank
// pump delivers the counter's BIOS event from them (see PsyqState::RootCounter).
static void hle_SetRCnt(recomp_context *ctx) {
  const int n = rcntIndex(ctx->r[ps1::A0]);
  if (n >= 0) {
    auto &c = ps1::psyq::psyq_state().rootCounters[n];
    c.target = static_cast<uint16_t>(ctx->r[ps1::A1]);
    c.mode = static_cast<uint16_t>(ctx->r[ps1::A2]);
  }
  hle_rcnt_stub(ctx);
}
static void hle_StartRCnt(recomp_context *ctx) {
  const int n = rcntIndex(ctx->r[ps1::A0]);
  if (n >= 0)
    ps1::psyq::psyq_state().rootCounters[n].running = true;
  hle_rcnt_stub(ctx);
}
static void hle_StopRCnt(recomp_context *ctx) {
  const int n = rcntIndex(ctx->r[ps1::A0]);
  if (n >= 0)
    ps1::psyq::psyq_state().rootCounters[n].running = false;
  hle_rcnt_stub(ctx);
}

void psyq_registry_init_defaults() {
  if (g_defaults_initialized)
    return;
  g_defaults_initialized = true;

  psyq_register("libetc_VSync",       &ps1::psyq::hle_VSync);
  psyq_register("libgpu_DrawSync",    &ps1::psyq::hle_DrawSync);
  psyq_register("libgpu_ResetGraph",  &ps1::psyq::hle_ResetGraph);
  psyq_register("libgpu_ClearOTag",   &ps1::psyq::hle_ClearOTag);
  psyq_register("libgpu_ClearOTagR",  &ps1::psyq::hle_ClearOTagR);
  psyq_register("libgpu_DrawOTag",    &ps1::psyq::hle_DrawOTag);
  psyq_register("libgpu_DrawPrim",    &ps1::psyq::hle_DrawPrim);
  psyq_register("libgpu_SetDefDispEnv", &ps1::psyq::hle_SetDefDispEnv);
  psyq_register("libgpu_PutDispEnv",  &ps1::psyq::hle_PutDispEnv);
  psyq_register("libgpu_SetDefDrawEnv", &ps1::psyq::hle_SetDefDrawEnv);
  psyq_register("libgpu_PutDrawEnv",  &ps1::psyq::hle_PutDrawEnv);

  // Minimal no-op stubs for early-boot HLEs Crash Bandicoot references
  // These have no side-effect during init.  Promote to real impl if a game
  // is observed waiting on their state (e.g. RCnt IRQs, OT linkage via
  // TermPrim).
  psyq_register("libapi_StopRCnt",       &hle_StopRCnt);
  psyq_register("libapi_StartRCnt",      &hle_StartRCnt);
  // SetRCnt(spec, target, mode) programs a root counter's compare value.
  // Under native_irq, main_host delivers the counter's BIOS event at that rate
  // (PsyqState::rootCounters); otherwise no handler fires. For a game whose frame delta is driven by a root-counter
  // handler, `[timing] rcnt_ticks_per_vblank` in the game TOML carries the
  // resulting rate, and `applyRootCounterTicks` advances the word every VBlank.
  // (Crash: target 0x1000 on counter 2 at sysclk/8 => ~17 ticks per VBlank.)
  psyq_register("libapi_SetRCnt",        &hle_SetRCnt);
  psyq_register("libcd_StCdInterrupt2",  &hle_noop_stub);
  psyq_register("libgpu__reset",         &hle_noop_stub);
  psyq_register("libgpu_TermPrim",       &hle_noop_stub);
  // VSyncCallbacks (plural) is the same shape as VSyncCallback in PsyQ --
  // game-thread-side it just registers a function pointer.  Aliasing to the
  // existing libgpu_VSyncCallback handler covers Crash's usage.
  // (Wired in psyq_libgpu.cpp::psyq_register_libgpu_extras.)
}

void psyq_register_rayman_boot() {
  ps1::psyq::psyq_register_libapi();
  ps1::psyq::psyq_register_libcd();
  ps1::psyq::psyq_register_libgte();
  ps1::psyq::psyq_register_libgpu_extras();
  ps1::psyq::psyq_register_libgpu_font();
  ps1::psyq::psyq_register_libetc_pad();
  ps1::psyq::psyq_register_libetc_intr();
  ps1::psyq::psyq_register_libc();
}
