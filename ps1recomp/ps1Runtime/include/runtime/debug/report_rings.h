#pragma once

// ps1Runtime -- the always-on rings a bug report carries besides the log
// (docs/notes/bug-reports.md): a compact game-state record per VBlank
// (state.csv) and the runtime events (events.log). Fixed memory, no
// allocation after start-up.
//
// Events are not a second set of call sites: the log pump (log_ring.cpp)
// hands every line it routes to noteLogLine(), which keeps the ones that are
// events (warnings and errors, plus the tags in isEventLine) with the VBlank
// they were printed at. A line printed with a new tag is picked up by adding
// the tag there.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ps1::debug {

/// 5 minutes of VBlanks (60 Hz).
constexpr uint32_t kRingVblanks = 5 * 60 * 60;

/// One VBlank of game state. Addresses (USA): zone 0x800F1880 (zndId, u32),
/// room 0x800F18B4 (mapId), control 0x800F196C, menu 0x800F51C0 (u8),
/// transition 0x800F1A48 (u8), event 0x800F4C34 (u8); Ashley's stats are
/// reached through 0x800F1928 -> +0x3C (hp +0x18, max +0x1A, mp +0x1C).
/// Position: the same actor's +0x44 is its EntityBase; x/y/z are the s16s at
/// +0x1C/+0x1E/+0x20 and the facing the s16 at +0x26 (4096 = a full turn).
struct StateRecord {
  uint32_t vblank = 0;
  uint32_t control = 0;
  uint16_t zone = 0;
  uint16_t hp = 0, hpMax = 0, mp = 0;
  uint8_t room = 0, menu = 0, transition = 0, event = 0;
  bool hasStats = false;
  int16_t posX = 0, posY = 0, posZ = 0, facing = 0;
  bool hasPos = false;
};

/// A fixed ring of StateRecords for one writer (the game thread). push() never
/// allocates. The crash path may read it without a lock.
class StateRing {
public:
  explicit StateRing(std::size_t capacity);
  std::size_t capacity() const { return cap_; }
  std::size_t size() const { return count_; }
  void push(const StateRecord &r);
  /// The i-th record, oldest first.
  const StateRecord &at(std::size_t i) const { return buf_[(head_ + cap_ - count_ + i) % cap_]; }

private:
  std::unique_ptr<StateRecord[]> buf_;
  std::size_t cap_, head_ = 0, count_ = 0;
};

/// One VBlank of pad input: the first pad's word as InputController::buttonState
/// gives it (active low, BTN_* bits; 0xFFFF = nothing held) and its analog
/// sticks packed lx | ly << 8 | rx << 16 | ry << 24 (0x80808080 = centred).
/// The host maps a real stick to the d-pad before the game sees it, so the
/// axes only move when something sets them (an `axes=` script step).
struct InputRecord {
  uint32_t vblank = 0;
  uint32_t axes = kAxesCentred;
  uint16_t pad = 0xFFFF;
  static constexpr uint32_t kAxesCentred = 0x80808080u;
};

/// A fixed ring of InputRecords (the last 5 minutes, ~144 KB) for one writer.
class InputRing {
public:
  explicit InputRing(std::size_t capacity);
  std::size_t capacity() const { return cap_; }
  std::size_t size() const { return count_; }
  void push(uint32_t vblank, uint16_t pad, uint32_t axes = InputRecord::kAxesCentred);
  /// The i-th record, oldest first.
  const InputRecord &at(std::size_t i) const { return buf_[(head_ + cap_ - count_ + i) % cap_]; }
  /// Index of the record for `vblank + 1`, when the ring holds every VBlank
  /// from there to the newest without a gap (a state load); else size().
  /// This is where a replay from a state taken at `vblank` starts.
  std::size_t indexAfter(uint32_t vblank) const;

private:
  std::unique_ptr<InputRecord[]> buf_;
  std::size_t cap_, head_ = 0, count_ = 0;
};

/// The ring as a PS1_INPUT_SCRIPT (runtime/input/input_script.h): one
/// `<vblank>:<button>/<frames>` step per run of VBlanks a button was held,
/// comma separated, on one line without a newline, ordered by when each run
/// ended. A gap in the VBlank numbers (a save state load) ends every run.
/// Wherever the analog sticks changed (and weren't centred at the start) an
/// `<vblank>:axes=<lxlyrxry>` step is written, hex, once per change.
/// `first`: the ring index to start at (a replay from a state taken before it).
/// Calls write(ctx, chars, len); no allocation, usable from the crash handler.
void dumpInputScript(const InputRing &ring, void (*write)(void *, const char *, std::size_t),
                     void *ctx, std::size_t first = 0);
std::string inputScriptText(const InputRing &ring, std::size_t first = 0);

/// state.csv header line (with '\n').
const char *stateCsvHeader();
/// One row (with '\n') into buf; returns the length (0 if buf is too small).
/// No allocation: usable from the crash handler.
std::size_t formatStateRow(char *buf, std::size_t n, const StateRecord &r);
/// The whole ring as CSV.
std::string stateCsv(const StateRing &ring);

/// A fixed ring of text events, each stamped with the VBlank it happened at.
/// A line equal to the previous one only bumps a counter. Thread safe.
class EventRing {
public:
  static constexpr std::size_t kTextMax = 200;
  struct Slot {
    uint32_t vblank = 0;
    uint32_t repeat = 1;
    uint16_t len = 0;
    char text[kTextMax] = {};
  };
  explicit EventRing(std::size_t capacity);
  std::size_t capacity() const { return cap_; }
  std::size_t size() const { return count_; }
  void push(uint32_t vblank, std::string_view text);
  /// "vblank  text" lines (a "(xN)" suffix for repeats) of the events not older
  /// than `windowVblanks` before `nowVblank`, oldest first.
  std::string text(uint32_t nowVblank, uint32_t windowVblanks = kRingVblanks) const;
  /// The last `n` events, one per line, same format.
  std::vector<std::string> last(std::size_t n) const;
  /// Crash path: no lock, no allocation. Calls write(ctx, chars, len) per line.
  void dumpRaw(void (*write)(void *, const char *, std::size_t), void *ctx) const;

private:
  const Slot &at(std::size_t i) const { return buf_[(head_ + cap_ - count_ + i) % cap_]; }
  static std::size_t formatSlot(char *out, std::size_t n, const Slot &s);

  mutable std::mutex mtx_;
  std::unique_ptr<Slot[]> buf_;
  std::size_t cap_, head_ = 0, count_ = 0;
};

/// True when a routed log line is an event (level 0 trace .. 4 error).
bool isEventLine(std::string_view line, int level);

/// The VBlank the game thread is at; stamps events. Any thread.
void setCurrentVblank(uint32_t v);
uint32_t currentVblank();

/// The process-wide rings (null before initReportRings()). initReportRings()
/// is called by startLogCapture.
void initReportRings();
StateRing *stateRing();
InputRing *inputRing();
EventRing *eventRing();
/// Called by the log pump for each line (after its level is known).
void noteLogLine(std::string_view line, int level);

/// Crash path: writes the state ring as CSV through `write`. No allocation.
void dumpInputsRaw(void (*write)(void *, const char *, std::size_t), void *ctx);
void dumpStateRaw(void (*write)(void *, const char *, std::size_t), void *ctx);

} // namespace ps1::debug
