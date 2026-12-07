// Executor selection and the guest-call router (runtime/cpu_exec.h).

#include <runtime/cpu_exec.h>
#include <runtime/interp/interpreter.h>

#include <cstring>

void recomp_dispatch(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

namespace ps1::cpu {
namespace {
Backend g_backend = Backend::Recomp;
} // namespace

Backend backend() { return g_backend; }
void setBackend(Backend b) { g_backend = b; }

const char *backendName(Backend b) { return b == Backend::Interp ? "interp" : "recomp"; }

bool parseBackend(const char *s, Backend &out) {
  if (!s)
    return false;
  if (std::strcmp(s, "recomp") == 0 || std::strcmp(s, "recompiled") == 0) {
    out = Backend::Recomp;
    return true;
  }
  if (std::strcmp(s, "interp") == 0 || std::strcmp(s, "interpreter") == 0) {
    out = Backend::Interp;
    return true;
  }
  return false;
}

} // namespace ps1::cpu

void ps1_guest_call(uint8_t *rdram, recomp_context *ctx, uint32_t addr) {
  if (ps1::cpu::backend() == ps1::cpu::Backend::Interp)
    ps1::interp::Interpreter::instance().call(ctx, addr);
  else
    recomp_dispatch(rdram, ctx, addr);
}

extern "C" void ps1_ram_written(uint32_t phys, uint32_t len) {
  if (ps1::cpu::backend() == ps1::cpu::Backend::Interp)
    ps1::interp::Interpreter::instance().noteExternalWrite(phys, len);
}
