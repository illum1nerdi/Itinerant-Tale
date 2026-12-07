#pragma once
/**
 * @file cpu_exec.h
 * @brief Which CPU executor runs guest code, and the one door into it.
 *
 * Two executors share the runtime: the static recompiler's generated C++
 * (`recomp_dispatch`, the default) and the cached interpreter
 * (runtime/interp/interpreter.h), which runs the game's MIPS straight from
 * guest RAM. `PS1_CPU=interp|recomp` or `[runtime] cpu` picks one at start-up;
 * it can't change while the game runs.
 *
 * Every place the runtime calls guest code (the entry point, interrupt and
 * event callbacks, HLE functions that call back into the game) goes through
 * `ps1_guest_call`, so both executors see the same calls.
 * See docs/notes/interpreter.md.
 */

#include <cstdint>
#include <runtime/cpu_context.h>

namespace ps1::cpu {

enum class Backend : uint8_t { Recomp, Interp };

/// The executor in use (set once at start-up, before the game thread).
Backend backend();
void setBackend(Backend b);
const char *backendName(Backend b);
/// "recomp" / "interp" (also "interpreter"); false for anything else.
bool parseBackend(const char *s, Backend &out);

} // namespace ps1::cpu

/// Calls the guest function at `addr` and returns when it returns, with the
/// executor in use. Replaces direct `recomp_dispatch` calls in the runtime.
void ps1_guest_call(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

/// Something other than a CPU store wrote guest RAM [phys, phys+len)
/// (a DMA, a CD sector copy, a save state): code cached from it is stale.
/// Cheap when the interpreter is off. Any thread.
extern "C" void ps1_ram_written(uint32_t phys, uint32_t len);
