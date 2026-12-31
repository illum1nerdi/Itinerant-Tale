#pragma once
#include <set>
/**
 * @file cdrom_controller.h
 * @brief PS1 CD-ROM drive: command FIFO, response FIFO, sector buffer, state machine.
 *
 * `ps1::cdrom::CdromController` implements the side of the CD-ROM that the
 * game's libcd code talks to via I/O registers at `0x1F801800`-`0x1F801803`.
 * Disc data is sourced from `ps1::cdrom::VirtualFs` (CUE/BIN or ISO 9660).
 *
 * Threading: `writeRegister`/`readRegister` and `tick` (from the VBlank
 * pump, `main_host.cpp`) all run on the game thread.  IRQs are funnelled
 * through `interruptCallback` and queued for delivery by
 * `Bios::queueCdromEvent` (Phase 3.3).
 *
 * Every public entry point takes `mtx_`, so a host that ticks the drive
 * from another thread cannot interleave inside the state machine.  The lock is recursive because the interrupt
 * callback re-enters the controller when it fires on the game thread
 * (`Bios::queueCdromEvent` drains inline there, and the drain reads the
 * sector).  Consume a sector with `takeSectorPayload`, never by holding the
 * pointer `getSectorBuffer` returns: `tick` memcpy's the next sector over
 * that buffer, and a word-at-a-time reader used to splice two sectors
 * together.  Measured in Crash: one NSF page in ~25 runs came out corrupt,
 * the LZ decompressor then never reached its terminating count, and it wrote
 * bytes until it had wrapped 2 MB of guest RAM.
 */

#include <array>
#include <cstdint>
#include <deque>
#include <atomic>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <vector>

#include "runtime/cdrom/virtual_fs.h"
#include "runtime/cdrom/xa_adpcm.h"
#include "runtime/state_io.h"

namespace ps1::cdrom {

// CD-ROM State Machine
enum class CdromState : uint8_t {
  Idle,
  ReadingData,
  Seeking,
  Playing,
  Paused,
  SpinUp
};

// Interrupt types
enum CdromInt : uint8_t {
  INT_NONE = 0,
  INT_DATA_READY = 1,
  INT_COMPLETE = 2,
  INT_ACKNOWLEDGE = 3,
  INT_DATA_END = 4,
  INT_ERROR = 5
};

/**
 * @brief PS1 CD-ROM drive state machine + register interface.
 *
 * Owns the command/parameter/response FIFOs, the active sector buffer, and
 * the read/seek/play state machine.  Attach a `VirtualFs` before issuing
 * any read commands; without one, reads return "no disc".
 */
class CdromController {
public:
  CdromController();
  ~CdromController() = default;

  void reset();

  // Attach the virtual filesystem for reading sectors
  void attachVirtualFs(VirtualFs *vfs);
  VirtualFs *virtualFs() const { return vfs_; }

  // I/O register access (0x1F801800-0x1F801803)
  void writeRegister(uint32_t addr, uint8_t val);
  uint8_t readRegister(uint32_t addr);

  // Tick: advance state machine by N system clock cycles (drive time). The
  // overrun hold on a sector the game hasn't taken advances by `wallCycles`,
  // the host's real time for the slice (cycles at 33.8688 MHz, unscaled by
  // fast forward); the one-argument form takes cycles / speed.
  void tick(uint32_t cycles);
  void tick(uint32_t cycles, uint32_t wallCycles);
  // Emulation speed (fast forward): drive time runs `speed` times faster than
  // the wall clock, but the game thread's response time doesn't, so the
  // overrun hold below is measured in unscaled time.
  void setSpeed(double speed) { speed_ = speed > 0 ? speed : 1.0; }
  // Fast loading: plain data reads (ReadN with XA-ADPCM off) deliver a
  // sector every kFastSectorCycles at 2x (twice that at 1x) instead of the
  // drive's real period, still one at a time: the next sector waits until
  // the game has taken the last one. Streaming (ReadS: movies) and XA reads
  // keep real timing, and so does the hold on a sector the game hasn't
  // taken. The seek before the first sector ends early when the host polls
  // the status during it (cmdReadN).
  // Set at start-up (not locked: not for toggling while running).
  void setFastLoad(bool on) { fastLoad_ = on; }
  // LibCrypt (runtime/cdrom/libcrypt.h): the sectors whose subchannel Q is
  // "modified" on a pressed disc. GetlocP skips back over them. Empty: off.
  void setLibCryptSectors(std::set<uint32_t> s) { libcryptSectors_ = std::move(s); }
  size_t libCryptSectorCount() const { return libcryptSectors_.size(); }
  // GetID's licence string "SCE<letter>" (the disc's region).
  void setRegionLetter(char c) { regionLetter_ = c; }
  // ~2800 sectors/s at 2x (~1400 at 1x), banked up to kBankSectors.
  static constexpr uint32_t kFastSectorCycles = 12000;
  // A banked sector is due: the host may wake an idle game thread so its
  // next yield point announces it (deliverIfDue). With gated delivery the
  // drive raises no interrupt on its own, so nothing else ends the wait.
  bool deliveryDue() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return state_ == CdromState::ReadingData && !waitingForAck_ && !sectorReady_ &&
           interruptFlag_ == 0 && readCycleCounter_ >= static_cast<int32_t>(cyclesPerSector_);
  }
  // A fast data read is past its seek: its sectors come far closer together
  // than the host's sleep granularity (15.6 ms on Windows by default).
  bool fastReading() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return state_ == CdromState::ReadingData && cyclesPerSector_ != realCyclesPerSector_ &&
           readCycleCounter_ >= 0;
  }
  // Statistics: sectors read off the disc / delivered to the data FIFO.
  uint32_t sectorsRead() const { return sectorsRead_; }
  uint32_t sectorsDelivered() const { return sectorsDelivered_; }
  uint32_t readsStarted() const { return readsStarted_; } // ReadN/ReadS commands
  // Sectors the game has taken into the data FIFO (BFRD or a DMA).
  uint32_t sectorsTaken() const { return sectorsTaken_; }
  uint8_t modeByte() const { return mode_; }
  // XA-ADPCM sectors sent to the decoder.
  uint32_t xaSectorsPlayed() const { return xaSectorsPlayed_; }
  // XA streams: data sectors the head moved past while the game wasn't
  // taking any (passSectors), lost as on hardware.
  uint64_t passedSectors() const { return passedSectors_; }
  // Drive time banked while the host ticks coarsely, in sectors: tick() runs
  // from the VBlank pump, as rarely as ~60 times a second during a movie,
  // and delivers one sector a call; discarding the rest held 2x STR reads to
  // ~55 sectors/s (37% speed). Banked sectors go out soon after the game has
  // acknowledged and taken the previous one, so the average rate stays the
  // disc's.
  static constexpr int32_t kBankSectors = 16; // > six frames at 2x (15)
  // Called from the game thread's yield points (Bios::setCdDeliver) once the
  // game has acked/taken a sector (deliveryHint) and no interrupt is pending.
  // Never at the ack itself: libcd's stream handler ignores an INT1 while the
  // previous frame's last-sector DMA3 completion hasn't been serviced, and on
  // hardware INT1s are >= 6.7 ms apart, so that IRQ always runs first.
  // Delivering at the ack dropped a third of the intro movie's frames.
  bool deliveryHint() const { return deliverHint_.load(std::memory_order_relaxed); }
  const std::atomic<bool> *deliveryHintFlag() const { return &deliverHint_; }
  // On: tick() only banks, and every INT1 goes out through deliverIfDue from
  // the yield-point hook (set when that hook is wired, native-IRQ games).
  void setGatedDelivery(bool on) { gatedDelivery_ = on; }
  // Diagnostics: called with the LBA of each sector dropped by the overrun hold.
  void setOverrunHook(std::function<void(uint32_t)> f) { overrunHook_ = std::move(f); }
  void deliverIfDue();
  // Drive time thrown away because a sector was already banked while the
  // game hadn't acknowledged/taken the previous one (cycles).
  uint64_t stalledCycles() const { return stalledCycles_; }
  uint64_t overrunDrops() const { return overrunDrops_; } // announced, never read
  uint64_t cappedCycles() const { return cappedCycles_; } // lost to the kBankSectors cap
  uint32_t tickCalls() const { return tickCalls_; }

  // Interrupt check
  bool hasInterrupt() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return interruptFlag_ != 0;
  }
  uint8_t interruptFlag() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return interruptFlag_;
  }
  void ackInterrupt(uint8_t val);
  // Clear the INT1 "waiting for ack" gate so tick() can deliver the next sector.
  // Call this AFTER the game's data callback has DMA-copied the current sector.
  void clearWaitingForAck();

  // Copy the ready sector's user-data payload out and clear the ready flag,
  // both under the lock, so the render thread cannot drop the next sector on
  // top of a half-read one.  This is the only safe way to consume a sector.
  // Returns the number of bytes written to `dst`, or 0 if none was ready.
  uint32_t takeSectorPayload(uint8_t *dst, uint32_t maxBytes);

  // Raw access, kept for tests and diagnostics.  Not safe to read across a
  // `tick` from another thread -- use `takeSectorPayload` in the DMA and HLE
  // paths instead.
  const uint8_t *getSectorBuffer() const { return sectorBuffer_.data(); }
  uint32_t getSectorSize() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return sectorSize_;
  }
  uint8_t getMode() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return mode_;
  }
  bool hasSectorReady() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return sectorReady_ || fifoLoaded_;
  }
  void clearSectorReady() {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    sectorReady_ = false;
    fifoLoaded_ = false;
  }
  uint32_t getCyclesPerSector() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return cyclesPerSector_;
  }
  /// The drive's own period at 1x/2x, whatever fast loading delivers at.
  uint32_t getRealCyclesPerSector() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return realCyclesPerSector_;
  }

  // XA-ADPCM output to the SPU's CD input: 44.1 kHz stereo frames
  // (interleaved L, R; `count` = int16 values), after the drive's
  // resampler, its volume matrix and mute. Called on the thread that ticks
  // the drive, under the controller's lock.
  using XaCallback = std::function<void(const int16_t *, uint32_t)>;
  void setXaCallback(XaCallback cb) { xaCallback_ = std::move(cb); }

  // Interrupt callback -- fired immediately when pushResponse sets the interrupt flag
  // Used to trigger BIOS events before the game thread can acknowledge the HW interrupt
  using InterruptCallback = std::function<void(uint8_t intType)>;
  void setInterruptCallback(InterruptCallback cb) { interruptCallback_ = std::move(cb); }

  // State
  CdromState getState() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return state_;
  }

  // HLE helper: stop an active read (equivalent to CdlPause from the game's perspective)
  void stopReading() {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    state_ = CdromState::Idle;
  }

  // Returns true if a secondary response (e.g. INT2 after CdlInit INT3) is queued.
  bool hasSecondaryResponse() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return hasSecondaryResponse_;
  }

  // Deliver any queued secondary response immediately (e.g. INT2 after CdlInit).
  // Exposed publicly so the BIOS watchpoint can fire it from the game thread.
  void fireSecondaryNow();

  // Discard any pending primary+secondary interrupt without delivering it.
  // Used when the BIOS HLE has already delivered the interrupt synchronously
  // so the controller's own async response doesn't cause a duplicate event.
  void cancelPendingInterrupt() {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    interruptFlag_ = 0;
    hasSecondaryResponse_ = false;
    secondaryResponseDelay_ = 0;
    commandPending_ = false;
    pendingCommand_ = 0;
    responseFifo_.clear();
  }

  /// Save-state section "CDRM": the drive's state machine, FIFOs, interrupts,
  /// pending command/responses, sector buffers, file position and the XA
  /// decoder. The disc, callbacks, speed/fast-load settings and statistics
  /// are not saved. Loading raises no interrupt callback.
  void saveState(state::Writer &w) const;
  void loadState(state::Reader &r);

private:
  template <class Ar> void stateIo(Ar &a);

  // Serialises the render thread's `tick` against the game thread's register
  // and sector access.  Recursive: the interrupt callback re-enters through
  // `Bios::queueCdromEvent` when it fires on the game thread.
  mutable std::recursive_mutex mtx_;

  // State
  CdromState state_ = CdromState::Idle;
  uint8_t indexReg_ = 0; // Current index (0x1F801800 bits 0-1)

  // FIFOs
  std::deque<uint8_t> paramFifo_;    // Parameter FIFO (16 byte max)
  std::deque<uint8_t> responseFifo_; // Response FIFO (16 byte max)

  // Interrupt
  uint8_t interruptFlag_ = 0;
  uint8_t interruptEnable_ = 0x1F;

  // Location
  uint8_t setLocMinutes_ = 0;
  uint8_t setLocSeconds_ = 0;
  uint8_t setLocSector_ = 0;
  uint32_t currentLba_ = 0;
  uint32_t seekTarget_ = 0; // Setloc's, until a seek, read or play uses it
  static constexpr uint32_t kNoSeekTarget = UINT32_MAX;
  void takeSeekTarget();
  uint32_t lastReadLba_ = UINT32_MAX; // last sector read or seeked to
  std::set<uint32_t> libcryptSectors_; // sectors whose Q the drive drops
  char regionLetter_ = 'I'; // GetID's "SCEx": I Japan, A America, E Europe

  // Mode
  uint8_t mode_ = 0; // bit7=speed, bit6=XA-ADPCM, bit5=sector size,
                     // bit4=ignore, bit3=XA filter (psx-spx Setmode)

  // Sector data
  // The drive's sector buffer holds the sector announced by the last INT1.
  // `sectorReady_` stays set until that sector is loaded into the data FIFO
  // (request register BFRD, or the first DMA), and the drive holds the next
  // sector back meanwhile, as hardware buffers it. Without the hold, the
  // coarse per-frame tick could land sector N+1 between the game's INT1
  // acknowledge and its DMA, and libds's header check then retried forever.
  std::array<uint8_t, 2352> sectorBuffer_;
  uint32_t sectorSize_ = 2048;
  bool sectorReady_ = false;
  bool locPSinceAnnounce_ = false; // LibCrypt: GetlocP while a sector waited (cmdGetLocP)
  bool streaming_ = false; // last read was ReadS (movie/audio stream)
  double speed_ = 1.0;     // see setSpeed
  uint32_t sectorsRead_ = 0, sectorsDelivered_ = 0, readsStarted_ = 0, sectorsTaken_ = 0;
  uint64_t stalledCycles_ = 0, cappedCycles_ = 0;
  std::atomic<bool> deliverHint_{false};
  bool gatedDelivery_ = false;
  uint64_t overrunDrops_ = 0;
  std::function<void(uint32_t)> overrunHook_;
  bool inDeliver_ = false;
  uint32_t tickCalls_ = 0;
  // The data FIFO: read sequentially, position kept across DMAs (libds takes
  // the 12-byte header first, the game the 2048 data bytes after it).
  std::array<uint8_t, 2352> fifoBuffer_;
  uint32_t fifoSize_ = 0;  // bytes the FIFO holds (2048 or 2340)
  uint32_t fifoOff_ = 24;  // raw-sector offset the FIFO starts at
  uint32_t fifoPos_ = 0;   // bytes already read from the FIFO
  bool fifoLoaded_ = false;
  uint32_t fifoLba_ = 0;   // for logging
  uint32_t holdCycles_ = 0; // cycles the next sector has been held back
  void loadDataFifo();      // move the announced sector into the FIFO

  // Timing
  uint32_t cyclesUntilResponse_ = 0;
  uint32_t cyclesPerSector_ = 0; // delivery period: real, or fast (setFastLoad)
  uint32_t realCyclesPerSector_ = 0; // the drive's period at 1x/2x
  bool fastLoad_ = false;
  void applySectorPeriod();
  int32_t readCycleCounter_ = 0; // signed: negative = startup seek delay
  bool waitingForAck_ = false;   // true after INT1 until game acknowledges

  // XA filter (Setfilter; applies with Setmode bit 3)
  uint8_t xaFilterFile_ = 0;
  uint8_t xaFilterChannel_ = 0;

  // XA-ADPCM decoder (psx-spx "Data/ADPCM Sector Filtering/Delivery").
  xa::DecoderState xaDecoder_;
  xa::Resampler xaResampler_;
  std::vector<int16_t> xaOut_;   // scratch: one sector's 44.1 kHz frames
  bool muted_ = false;           // Mute/Demute commands
  bool adpcmMuted_ = false;      // ADPCTL bit 0
  // Audio volume matrix: ATV0 L->L, ATV1 L->R, ATV2 R->R, ATV3 R->L. Writes
  // go to the pending set; ADPCTL bit 5 applies them.
  uint8_t atvPending_[4] = {0x80, 0x00, 0x80, 0x00};
  uint8_t atv_[4] = {0x80, 0x00, 0x80, 0x00};
  uint32_t xaSectorsPlayed_ = 0;
  // The sector would go to the XA decoder: Mode 2, real-time audio, XA on,
  // and the file/channel filter (Setmode bit 3) passes.
  bool isAdpcmSector(const uint8_t *raw) const;
  void playXaSector(const uint8_t *raw);
  void passSectors(int64_t cycles);
  bool gameStoppedTaking() const;
  uint32_t takenSeen_ = 0;          // sectorsTaken_ at the last check
  uint64_t cyclesSinceTake_ = 0;    // drive time since the game took one
  bool overrunSinceTake_ = false;   // the hold dropped one since then
  void playXaAhead();
  uint32_t xaAheadLba_ = 0;     // XA sectors below this already played ahead
  int64_t passCycles_ = 0;      // drive time not yet a whole passed sector
  uint64_t passedSectors_ = 0;  // data sectors the head passed (passSectors)

  // Motor
  bool motorOn_ = false;
  bool shellOpen_ = false;

  // External
  VirtualFs *vfs_ = nullptr;
  XaCallback xaCallback_;
  InterruptCallback interruptCallback_;

  // Status byte
  uint8_t buildStatusByte() const;

  // (fireSecondaryNow is now public -- see above)

  // Command processing
  uint8_t pendingCommand_ = 0;
  bool commandPending_ = false;

  // Secondary Response (INT5)
  bool hasSecondaryResponse_ = false;
  uint32_t secondaryResponseDelay_ = 0;
  CdromInt secondaryInterrupt_ = INT_NONE;
  std::vector<uint8_t> secondaryData_;

  void executeCommand(uint8_t cmd);
  void cmdSync();
  void cmdGetStat();
  void cmdSetLoc();
  void cmdReadN();
  void cmdReadS();
  void startRead(bool streaming);
  void cmdStop();
  void cmdPause();
  void cmdInit();
  void cmdMute();
  void cmdDemute();
  void cmdSetFilter();
  void cmdSetMode();
  void cmdGetParam();
  void cmdGetLocL();
  void cmdGetLocP();
  void cmdGetTN();
  void cmdGetTD();
  void cmdGetID();
  void cmdSeekL();
  void cmdSeekP();
  void cmdPlay();
  void cmdTest();

  void pushError(uint8_t code); // INT5(stat+1, code)
  void pushResponse(CdromInt intType, std::initializer_list<uint8_t> data);

  // MSF <-> LBA conversions (public for testing)
public:
  static uint32_t msfToLba(uint8_t m, uint8_t s, uint8_t f);
  static void lbaToMsf(uint32_t lba, uint8_t &m, uint8_t &s, uint8_t &f);
  static uint8_t toBcd(uint8_t val);
  static uint8_t fromBcd(uint8_t bcd);
};

} // namespace ps1::cdrom
