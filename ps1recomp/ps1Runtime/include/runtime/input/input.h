#pragma once

// ps1Runtime -- Input Controller
// PS1 Controller (Digital Pad, DualShock) and Memory Card via SIO

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "runtime/input/rumble.h"
#include "runtime/state_io.h"

namespace ps1::input {

// PS1 Button Bits (active-low: 0 = pressed)
enum Button : uint16_t {
  BTN_SELECT = (1u << 0),
  BTN_L3 = (1u << 1),
  BTN_R3 = (1u << 2),
  BTN_START = (1u << 3),
  BTN_UP = (1u << 4),
  BTN_RIGHT = (1u << 5),
  BTN_DOWN = (1u << 6),
  BTN_LEFT = (1u << 7),
  BTN_L2 = (1u << 8),
  BTN_R2 = (1u << 9),
  BTN_L1 = (1u << 10),
  BTN_R1 = (1u << 11),
  BTN_TRIANGLE = (1u << 12),
  BTN_CIRCLE = (1u << 13),
  BTN_CROSS = (1u << 14),
  BTN_SQUARE = (1u << 15),
};

// Controller Type
enum class PadType : uint8_t {
  None = 0x00,
  Digital = 0x41,   // Standard digital pad
  Analog = 0x73,    // DualShock in analog mode
  DualShock = 0x79, // DualShock with pressure
};

// Memory Card
class MemoryCard {
public:
  static constexpr uint32_t CARD_SIZE = 128 * 1024; // 128KB
  static constexpr uint32_t BLOCK_SIZE = 8 * 1024;  // 8KB per block
  static constexpr uint32_t NUM_BLOCKS = 15;        // 15 usable blocks
  static constexpr uint32_t SECTOR_SIZE = 128;      // 128 bytes per sector

  static constexpr uint32_t NUM_SECTORS = CARD_SIZE / SECTOR_SIZE; // 1024

  MemoryCard();

  /// Wipe and lay down a valid directory, as a freshly formatted card.
  void reset();

  /// Back the card with `path`.  An existing file is loaded; a missing one is
  /// created from the formatted card.  Later writes are flushed there.
  bool attachFile(const std::string &path);

  /// Swap in the card file `path` as if the same card stayed inserted (the
  /// FLAG byte is kept). A missing file is a formatted card that is only
  /// written to disk once something is saved on it. Pending writes to the
  /// previous file are flushed first. False if `path` exists but is unusable.
  bool remount(const std::string &path);
  const std::string &backingPath() const { return backingPath_; }

  bool loadFromFile(const std::string &path);
  bool saveToFile(const std::string &path) const;

  /// One byte of an SIO exchange: returns what the card drives back.
  uint8_t transfer(uint8_t dataIn);

  /// True while the card still owes the host more bytes of a command.
  bool transferActive() const { return cmd_ != Cmd::None; }

  bool isPresent() const { return present_; }
  void setPresent(bool p) { present_ = p; }

  /// Test seam: the raw 128 KB image.
  const std::array<uint8_t, CARD_SIZE> &image() const { return data_; }
  std::array<uint8_t, CARD_SIZE> &image() { return data_; }

  uint8_t flagByte() const { return flag_; }

  /// FLAG bit3: the directory has not been touched since insertion.
  bool changed() const { return (flag_ & 0x08) != 0; }

  /// Whole-sector access for the BIOS card functions, which talk to the card
  /// a sector at a time.  `sector` must be < NUM_SECTORS.
  void readSector(uint32_t sector, uint8_t *dst) const;
  void writeSector(uint32_t sector, const uint8_t *src); // call flush() after

  /// Write pending changes to the backing file, if any. False if that failed.
  bool flush();

  /// Save-state hooks (called by InputController). Only the FLAG byte is
  /// stored: the image, backing file and presence belong to the player's real
  /// card and are never rolled back. An SIO command in flight is not stored;
  /// loading leaves the card idle, as after the host aborted the transfer.
  void saveProtocol(state::Writer &w) const { w.io(flag_); }
  void loadProtocol(state::Reader &r) {
    r.io(flag_);
    cmd_ = Cmd::None;
    step_ = 0;
    lastIn_ = 0;
    checksum_ = 0;
  }

private:
  // The card answers a fixed script per command, so the state is just "which
  // command" plus "how many bytes into it".  See psx-spx,
  // controllersandmemorycards.md "Memory Card Read/Write Commands".
  enum class Cmd : uint8_t { None, Await, Read, Write, GetId };

  void formatImage();
  static uint8_t frameChecksum(const uint8_t *frame, std::size_t n);

  std::array<uint8_t, CARD_SIZE> data_{};
  bool present_ = true;

  Cmd cmd_ = Cmd::None;
  uint32_t step_ = 0;     // bytes exchanged since the command byte
  uint8_t lastIn_ = 0;    // the "(pre)" reply: echo of the previous byte
  uint16_t sectorAddr_ = 0;
  uint8_t checksum_ = 0;  // running MSB^LSB^data
  uint8_t writeBuf_[SECTOR_SIZE]{};
  // Bit3 means "directory not read since insertion".  Games clear it with a
  // dummy write, and use it to sense a swapped card.
  uint8_t flag_ = 0x08;

  std::string backingPath_;
  bool dirty_ = false;
};

// Input Controller
class InputController {
public:
  InputController();
  void reset();

  // Button state management
  void press(uint16_t btn, int port = 0);
  void release(uint16_t btn, int port = 0);
  uint16_t buttonState(int port = 0) const;

  /// Call once per VBlank, before the pad is sampled: buttons pressed since
  /// the previous call read as pressed until the next one, so a tap shorter
  /// than a frame is not lost.
  void latchFrame();

  // Analog sticks (0x00-0xFF, 0x80 = center)
  void setAnalog(int port, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry);
  /// The sticks packed as lx | ly << 8 | rx << 16 | ry << 24 (0x80808080 =
  /// centred), for the bug report's input record.
  uint32_t analogPacked(int port = 0) const {
    if (port < 0 || port > 1)
      return 0x80808080u;
    const PortState &p = ports_[port];
    return uint32_t(p.analogLX) | uint32_t(p.analogLY) << 8 | uint32_t(p.analogRX) << 16 |
           uint32_t(p.analogRY) << 24;
  }

  // Controller type
  void setPadType(int port, PadType type);
  PadType getPadType(int port) const;

  // SIO register access (0x1F801040-0x1F80104F)
  void writeRegister(uint32_t addr, uint32_t val);
  uint32_t readRegister(uint32_t addr) const;
  void writeRegister16(uint32_t addr, uint16_t val);
  uint16_t readRegister16(uint32_t addr) const;

  /// The motor bytes the game sent with its last pad poll (port 1), for the
  /// host to turn into controller rumble (runtime/input/rumble.h).
  RumbleState &rumble() { return rumble_; }
  const RumbleState &rumble() const { return rumble_; }

  // Memory card access
  MemoryCard &getMemoryCard(int slot) { return memCards_[slot]; }

  // Check for pending IRQ (controller ACK)
  bool hasInterrupt() const { return irqPending_; }
  void clearInterrupt() { irqPending_ = false; }

  /// Save states ("INPT"): SIO registers, the pad transfer state machine and
  /// the memory cards' protocol state (FLAG byte). Not stored: button/stick
  /// state (live host input), pad types, card images. A memory-card transfer
  /// in flight is dropped on load (SIO goes back to idle).
  void saveState(state::Writer &w) const {
    w.begin("INPT");
    w.io(joyData_);
    w.io(joyStat_);
    w.io(joyMode_);
    w.io(joyCtrl_);
    w.io(joyBaud_);
    w.io(sioState_);
    w.io(selectedPort_);
    w.io(irqPending_);
    for (const MemoryCard &c : memCards_)
      c.saveProtocol(w);
    w.end();
  }
  void loadState(state::Reader &r) {
    r.begin("INPT");
    r.io(joyData_);
    r.io(joyStat_);
    r.io(joyMode_);
    r.io(joyCtrl_);
    r.io(joyBaud_);
    r.io(sioState_);
    r.io(selectedPort_);
    r.io(irqPending_);
    for (MemoryCard &c : memCards_)
      c.loadProtocol(r);
    if (!r.ok() || sioState_ > SioState::MemCardTransfer)
      r.fail("INPT: bad SIO state");
    if (sioState_ == SioState::MemCardTransfer)
      sioState_ = SioState::Idle; // the card side was reset above
    selectedPort_ &= 1;
    r.end();
  }

private:
  // Port state
  struct PortState {
    uint16_t buttons = 0xFFFF; // Active low
    uint8_t analogLX = 0x80;
    uint8_t analogLY = 0x80;
    uint8_t analogRX = 0x80;
    uint8_t analogRY = 0x80;
    PadType padType = PadType::Digital;
  };

  PortState ports_[2];
  // press() runs on the host event thread, latchFrame() on the game thread.
  std::atomic<uint16_t> tapped_[2] = {0, 0}; // pressed since the last latch
  uint16_t shown_[2] = {0, 0};               // taps visible this frame

  // SIO state
  uint32_t joyData_ = 0;
  uint32_t joyStat_ = 0;
  uint16_t joyMode_ = 0;
  uint16_t joyCtrl_ = 0;
  uint16_t joyBaud_ = 0;

  // SIO transfer state machine
  enum class SioState : uint8_t {
    Idle,
    SelectDevice,
    TransferId,
    TransferPadLo,
    TransferPadHi,
    TransferAnalogRX,
    TransferAnalogRY,
    TransferAnalogLX,
    TransferAnalogLY,
    MemCardTransfer
  };
  SioState sioState_ = SioState::Idle;
  uint8_t selectedPort_ = 0;
  bool irqPending_ = false;
  RumbleState rumble_;
  uint8_t pendingSmall_ = 0; // the small motor byte of the poll in flight

  // Memory cards (2 slots)
  MemoryCard memCards_[2];

  uint8_t processSioTransfer(uint8_t dataIn);
};

/// Host sources (keyboard, pad buttons, left stick) can hold the same PS1
/// button.  The pad sees their union, so letting go on one source does not
/// release a button another source still holds.
class HeldButtons {
public:
  enum Source { Keyboard, PadButtons, Stick, RightStick, Touch, kSources };
  void set(Source src, uint16_t btn, bool down, InputController &input,
           int port = 0);
  /// Lets go of everything `src` holds (an unplugged pad's buttons and sticks).
  void releaseSource(Source src, InputController &input, int port = 0) {
    set(src, held_[src], false, input, port);
  }
  /// Buttons held by any source (active high).
  uint16_t mask() const {
    uint16_t m = 0;
    for (uint16_t h : held_)
      m = static_cast<uint16_t>(m | h);
    return m;
  }

private:
  uint16_t held_[kSources] = {};
};

} // namespace ps1::input
