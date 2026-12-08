#pragma once
/**
 * @file save_state.h
 * @brief Save states: the whole machine in one file, resumed exactly.
 *
 * Quick save/load to numbered slots, separate from the game's memory-card
 * saves (those stay on the cards: a state never rolls a card back).
 * Design and limits: docs/notes/save-states.md.
 *
 * A state is taken on the game thread at the end of a VBlank's work, while
 * the cached interpreter is inside the yield point of a backward branch of
 * the outermost guest call (`Interpreter::atSafePoint`): the guest's whole
 * call stack is then in guest RAM, and the CPU continues at a known PC. The
 * recompiled CPU keeps guest frames on the host stack, so it can't take
 * one; it can load one (the game thread unwinds and the interpreter takes
 * over).
 *
 * File: "ITSTATE\0", u32 format version, the header (`Info`: game, build,
 * CPU, VBlank, time, a 160x120 thumbnail) and the body, deflated (miniz),
 * with its CRC-32. The body is a run of tagged sections (runtime/state_io.h),
 * one per device. A state loads only into the same build (a different build
 * may lay the devices out differently), the same game, and checks every
 * section's length.
 */

#include "runtime/cpu_context.h"
#include "runtime/state_io.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps1 {
class Memory;
class DMA;
class Timers;
class InterruptController;
namespace gpu {
class GPU;
}
namespace spu {
class SPU;
}
namespace cdrom {
class CdromController;
}
namespace input {
class InputController;
}
namespace mdec {
class MDEC;
}
namespace bios {
class Bios;
}
} // namespace ps1

namespace ps1::savestate {

/// Bumped when the body's overall layout changes (sections keep their own
/// lengths; the build check covers a device's fields).
constexpr uint32_t kFormatVersion = 1;
constexpr int kThumbW = 160, kThumbH = 120;
constexpr int kSlots = 10; // 0..9

struct Info {
  std::string game;  // the game's id (disc serial, else the config's name)
  std::string build; // the runtime build (git hash + build date)
  uint8_t cpu = 1;   // 0 recompiled, 1 interpreter (where it was taken)
  uint32_t vblank = 0;
  int64_t time = 0;  // wall time it was saved (time_t)
  std::vector<uint8_t> thumb; // kThumbW x kThumbH RGB888, may be empty
};

/// The devices a state covers. `saveHost`/`loadHost` add the host's own
/// state (game hooks, frame clock) as the last section.
struct Machine {
  recomp_context *ctx = nullptr;
  Memory *mem = nullptr;
  gpu::GPU *gpu = nullptr;
  spu::SPU *spu = nullptr;
  DMA *dma = nullptr;
  cdrom::CdromController *cdrom = nullptr;
  Timers *timers = nullptr;
  InterruptController *irq = nullptr;
  input::InputController *input = nullptr;
  mdec::MDEC *mdec = nullptr;
  bios::Bios *bios = nullptr;
  std::function<void(state::Writer &)> saveHost;
  std::function<void(state::Reader &)> loadHost;
};

/// The body: every device, the CPU registers and where execution resumes.
std::vector<uint8_t> capture(const Machine &m, uint32_t resumePc, uint8_t resumeVia);
/// Puts `body` into the devices. False with `err` if a section doesn't match
/// (the devices may then be half loaded: the caller must not carry on).
bool apply(const Machine &m, const std::vector<uint8_t> &body, uint32_t &resumePc,
           uint8_t &resumeVia, std::string &err);
/// Checks a body's sections without touching any device (lengths and tags).
bool verifyLayout(const std::vector<uint8_t> &body, std::string &err);

/// Why a file can't be loaded here.
enum class Problem { None, Missing, Damaged, OtherBuild, OtherGame };

bool writeFile(const std::string &path, const Info &info, const std::vector<uint8_t> &body,
               std::string &err);
/// The header only (slot lists, thumbnails).
Problem readInfo(const std::string &path, Info &info, std::string &err);
/// Header and body, checked against `game`/`build` (empty: not checked).
Problem readFile(const std::string &path, const std::string &game, const std::string &build,
                 Info &info, std::vector<uint8_t> &body, std::string &err);

/// `<dir>/<game>.s<slot>.state`.
std::string slotPath(const std::string &dir, const std::string &game, int slot);
/// The build id a state records (git hash and build date).
std::string currentBuild();
/// Box-filters an RGB888 picture to kThumbW x kThumbH.
std::vector<uint8_t> makeThumb(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h);

} // namespace ps1::savestate
