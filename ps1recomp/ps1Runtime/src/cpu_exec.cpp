// The guest-call router (runtime/cpu_exec.h): the interpreter is the only
// executor.

#include <runtime/cpu_exec.h>
#include <runtime/interp/interpreter.h>

void (*g_testGuestCallHook)(recomp_context *ctx, uint32_t addr) = nullptr;

void ps1_guest_call(uint8_t * /*rdram*/, recomp_context *ctx, uint32_t addr) {
  if (g_testGuestCallHook) [[unlikely]] {
    g_testGuestCallHook(ctx, addr);
    return;
  }
  ps1::interp::Interpreter::instance().call(ctx, addr);
}

extern "C" void ps1_ram_written(uint32_t phys, uint32_t len) {
  ps1::interp::Interpreter::instance().noteExternalWrite(phys, len);
}
