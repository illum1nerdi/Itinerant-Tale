#pragma once
/**
 * @file cpu_exec.h
 * @brief The one door into guest code.
 *
 * The cached interpreter (runtime/interp/interpreter.h) is the only CPU
 * executor: it runs the game's MIPS straight from guest RAM. Every place the
 * runtime calls guest code (the entry point, interrupt and event callbacks,
 * HLE functions that call back into the game) goes through `ps1_guest_call`.
 * See docs/notes/interpreter.md.
 */

#include <cstdint>
#include <runtime/cpu_context.h>

/// Calls the guest function at `addr` and returns when it returns.
void ps1_guest_call(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

/// Unit tests only: when set, stands in for the guest function (the callee is
/// observed instead of interpreted). Null in the game.
extern void (*g_testGuestCallHook)(recomp_context *ctx, uint32_t addr);

/// Something other than a CPU store wrote guest RAM [phys, phys+len)
/// (a DMA, a CD sector copy, a save state): code cached from it is stale.
/// Any thread.
extern "C" void ps1_ram_written(uint32_t phys, uint32_t len);
