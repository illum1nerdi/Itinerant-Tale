#include "runtime/cdrom/cdrom_controller.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include "runtime/debug/log_level.h"

// Set PS1_BIOS_DEBUG=1 to enable verbose CDROM controller logging.
static const bool s_cdVerbose = (std::getenv("PS1_BIOS_DEBUG") != nullptr);
#define CDROM_LOG(...) do { if (s_cdVerbose) fmt::print(__VA_ARGS__); } while(0)
// PS1_CD_TRACE=1: one line per command (params, LBA), capped, so a hang on a
// read that never completes shows its last commands without the rest of the
// PS1_BIOS_DEBUG output. Each line carries the wall time since start-up
// (t=ms), so the length of a load can be read off the log.
// The value is the line cap: 1 (or any value under 2) keeps the default 4000;
// a long scripted run (a fight, then the scenes after it) can ask for more.
static const bool s_cdTrace = (std::getenv("PS1_CD_TRACE") != nullptr);
static const long s_cdTraceCap = [] {
  const char *e = std::getenv("PS1_CD_TRACE");
  const long n = e ? std::strtol(e, nullptr, 10) : 0;
  return n >= 2 ? n : 4000L;
}();
static const auto s_cdTraceStart = std::chrono::steady_clock::now();

namespace ps1::cdrom {

// Helpers

uint32_t CdromController::msfToLba(uint8_t m, uint8_t s, uint8_t f) {
  return (m * 60 + s) * 75 + f;
}

void CdromController::lbaToMsf(uint32_t lba, uint8_t &m, uint8_t &s,
                               uint8_t &f) {
  m = lba / (60 * 75);
  s = (lba / 75) % 60;
  f = lba % 75;
}

uint8_t CdromController::toBcd(uint8_t val) {
  return ((val / 10) << 4) | (val % 10);
}

uint8_t CdromController::fromBcd(uint8_t bcd) {
  return ((bcd >> 4) * 10) + (bcd & 0x0F);
}

// Error bytes of an INT5 (psx-spx "Status code").
static constexpr uint8_t kErrBadParam = 0x10;
static constexpr uint8_t kErrParamCount = 0x20;
static constexpr uint8_t kErrInvalidCommand = 0x40;
static constexpr uint8_t kErrNotReady = 0x80;

static bool isBcd(uint8_t v) { return (v & 0x0F) <= 9 && (v >> 4) <= 9; }

// Constructor / Reset

CdromController::CdromController() { reset(); }

void CdromController::reset() {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  state_ = CdromState::Idle;
  indexReg_ = 0;
  paramFifo_.clear();
  responseFifo_.clear();
  interruptFlag_ = 0;
  interruptEnable_ = 0x1F;
  setLocMinutes_ = 0;
  setLocSeconds_ = 2;
  setLocSector_ = 0;
  currentLba_ = 0;
  lastReadLba_ = UINT32_MAX;
  seekTarget_ = 0;
  mode_ = 0;
  sectorBuffer_.fill(0);
  sectorSize_ = 2048;
  sectorReady_ = false;
  fifoLoaded_ = false;
  holdCycles_ = 0;
  cyclesUntilResponse_ = 0;
  cyclesPerSector_ = realCyclesPerSector_ = 33868800 / 75; // ~451584 cycles per sector at 1x
  readCycleCounter_ = 0;
  xaFilterFile_ = 0;
  xaFilterChannel_ = 0;
  xaDecoder_.reset();
  xaResampler_.reset();
  muted_ = adpcmMuted_ = false;
  for (int i = 0; i < 4; ++i)
    atvPending_[i] = atv_[i] = (i % 2 == 0) ? 0x80 : 0x00;
  motorOn_ = false;
  shellOpen_ = false;
  pendingCommand_ = 0;
  commandPending_ = false;
}

void CdromController::attachVirtualFs(VirtualFs *vfs) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  vfs_ = vfs;
}

// Status Byte

void CdromController::fireSecondaryNow() {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  if (!hasSecondaryResponse_)
    return;
  hasSecondaryResponse_ = false;
  secondaryResponseDelay_ = 0;
  responseFifo_.clear();
  for (auto b : secondaryData_)
    responseFifo_.push_back(b);
  interruptFlag_ = static_cast<uint8_t>(secondaryInterrupt_);
  if (interruptCallback_ && secondaryInterrupt_ != INT_NONE)
    interruptCallback_(static_cast<uint8_t>(secondaryInterrupt_));
}

uint8_t CdromController::buildStatusByte() const {
  uint8_t stat = 0;
  if (motorOn_)
    stat |= (1 << 1);
  if (state_ == CdromState::ReadingData)
    stat |= (1 << 5);
  if (state_ == CdromState::Seeking)
    stat |= (1 << 6);
  if (state_ == CdromState::Playing)
    stat |= (1 << 7);
  if (shellOpen_)
    stat |= (1 << 4);
  return stat;
}

// Register I/O

void CdromController::writeRegister(uint32_t addr, uint8_t val) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  uint32_t port = addr & 3;

  CDROM_LOG("[CDROM-IO] Write port{}.idx{} = 0x{:02X}\n", port, indexReg_, val);

  if (port == 0) {
    indexReg_ = val & 3;
    return;
  }

  switch (indexReg_) {
  case 0:
    switch (port) {
    case 1: // Command register
      // Execute commands immediately (HLE-style) so the game thread can
      // see the response without waiting for tick().  This avoids a race
      // where the game's tight polling loop times out before the main
      // thread's per-frame tick() ever processes the command.
      pendingCommand_ = val;
      commandPending_ = false; // no deferred processing needed
      executeCommand(val);
      break;
    case 2: // Parameter FIFO
      if (paramFifo_.size() < 16)
        paramFifo_.push_back(val);
      break;
    case 3: // Request register
      // bit7 BFRD: load the announced sector into the data FIFO (no effect
      // while the FIFO still holds data); clear: reset the FIFO.
      if (val & 0x80) {
        if (!fifoLoaded_) {
          loadDataFifo();
          deliverHint_.store(true, std::memory_order_relaxed);
        }
        else if (sectorReady_)
          CDROM_LOG("[CDROM] BFRD ignored: FIFO still holds {} bytes of lba {}\n",
                    fifoSize_ - fifoPos_, fifoLba_);
      } else {
        fifoLoaded_ = false;
      }
      break;
    }
    break;
  case 1:
    switch (port) {
    case 2: // Interrupt enable (HINTMSK)
      interruptEnable_ = val & 0x1F;
      break;
    case 3: // Interrupt flag (ack by writing bits) -- Index 1
      interruptFlag_ &= ~(val & 0x1F);
      // When the game clears interrupt bits, it has finished processing
      // the interrupt (including reading the response and calling any
      // callbacks).  Clear the delivery gate so the CDROM can deliver
      // the next sector, then immediately deliver any queued secondary
      // response (e.g., INT2 Complete after Stop/Pause/Init INT3 ack).
      if (val & 0x1F) {
        waitingForAck_ = false;
        fireSecondaryNow();
        deliverHint_.store(true, std::memory_order_relaxed);
      }
      if (val & 0x40)
        paramFifo_.clear();
      break;
    }
    break;
  // Banks 2 and 3: the audio volume matrix (psx-spx "CDROM Controller
  // I/O Ports"): ATV0 L->L, ATV1 L->R, ATV2 R->R, ATV3 R->L, applied by
  // ADPCTL bit 5. libcd's CdMix writes them; CdInit writes ADPCTL = 0x20.
  // (Bank 2 port 1 is the sound-map coding info, bank 1 port 1 its data:
  // sound-map playback isn't modeled.)
  case 2:
    switch (port) {
    case 2:
      atvPending_[0] = val;
      break;
    case 3:
      atvPending_[1] = val;
      break;
    }
    break;
  case 3:
    switch (port) {
    case 1:
      atvPending_[2] = val;
      break;
    case 2:
      atvPending_[3] = val;
      break;
    case 3: // ADPCTL: bit 0 mute XA-ADPCM, bit 5 apply the volumes
      adpcmMuted_ = (val & 0x01) != 0;
      if (val & 0x20)
        std::memcpy(atv_, atvPending_, sizeof atv_);
      break;
    }
    break;
  }
}

uint8_t CdromController::readRegister(uint32_t addr) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  uint32_t port = addr & 3;

  if (port == 0) {
    // Status register
    uint8_t stat = indexReg_ & 3;
    if (paramFifo_.empty())
      stat |= (1 << 3); // Param fifo empty
    if (paramFifo_.size() < 16)
      stat |= (1 << 4); // Param fifo not full
    if (!responseFifo_.empty())
      stat |= (1 << 5); // Response fifo not empty
    if (fifoLoaded_ || sectorReady_)
      stat |= (1 << 6); // Data fifo has data
    // bit 7: command/parameter busy
    if (commandPending_)
      stat |= (1 << 7);
    return stat;
  }

  uint8_t result = 0;
  switch (port) {
  case 1: // Response FIFO
    if (!responseFifo_.empty()) {
      result = responseFifo_.front();
      responseFifo_.pop_front();
    }
    return result;
  case 2: // Data FIFO, one byte per read (shares the position with DMA)
    // libcd's streamer reads the 12-byte MSF+subheader of a 2340-byte sector
    // here, then DMAs the STR header that follows. Returning 0 without
    // consuming shifted every stream header by 12 bytes.
    if (fifoLoaded_ && fifoPos_ < fifoSize_) {
      result = fifoBuffer_[fifoOff_ + fifoPos_++];
      if (fifoPos_ >= fifoSize_)
        fifoLoaded_ = false;
    }
    return result;
  case 3:
    if (indexReg_ == 0 || indexReg_ == 2) {
      result = interruptEnable_ | 0xE0;
    } else {
      result = interruptFlag_ | 0xE0;
      CDROM_LOG("[CDROM-IF] Read IF=0x{:02X} (interruptFlag_={}) idx={}\n",
                 result, interruptFlag_, indexReg_);
    }
    return result;
  }
  return 0;
}

// Interrupt

void CdromController::ackInterrupt(uint8_t val) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  interruptFlag_ &= ~(val & 0x1F);
  // NOTE: no longer clears waitingForAck_ here.
  // Use clearWaitingForAck() explicitly after the data callback has run.
}

void CdromController::clearWaitingForAck() {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  waitingForAck_ = false;
}

// Tick

// Raw sector layout (2352 bytes): 12 sync + 4 header + 8 subheader + data.
// A 2048-byte read wants the user data at +24; a 2340-byte read keeps the
// subheader and starts at +12.
uint32_t CdromController::takeSectorPayload(uint8_t *dst, uint32_t maxBytes) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  if (dst == nullptr || maxBytes == 0)
    return 0;
  // A DMA without a BFRD request first still gets the announced sector.
  if (!fifoLoaded_)
    loadDataFifo();
  if (!fifoLoaded_)
    return 0;
  const uint32_t n = std::min(maxBytes, fifoSize_ - fifoPos_);
  if (s_cdVerbose && fifoPos_ == 0)
    fmt::print("[CDROM] FIFO read lba={} hdr={:02X}:{:02X}:{:02X} mode={:02X} bytes={}\n",
               fifoLba_, fifoBuffer_[12], fifoBuffer_[13], fifoBuffer_[14],
               fifoBuffer_[15], n);
  std::memcpy(dst, fifoBuffer_.data() + fifoOff_ + fifoPos_, n);
  fifoPos_ += n;
  if (fifoPos_ >= fifoSize_)
    fifoLoaded_ = false;
  return n;
}

void CdromController::loadDataFifo() {
  if (!sectorReady_)
    return;
  fifoBuffer_ = sectorBuffer_;
  fifoSize_ = sectorSize_;
  fifoOff_ = (sectorSize_ == 2048) ? 24u : 12u;
  fifoPos_ = 0;
  fifoLoaded_ = true;
  fifoLba_ = currentLba_ - 1;
  sectorReady_ = false;
  locPSinceAnnounce_ = false;
  ++sectorsTaken_;
}

void CdromController::deliverIfDue() {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  deliverHint_.store(false, std::memory_order_relaxed);
  // Only with no interrupt pending: an ack that fired a queued secondary
  // response (INT2) must not have it overwritten by INT1.
  if (state_ == CdromState::ReadingData && !waitingForAck_ && !sectorReady_ &&
      interruptFlag_ == 0 && readCycleCounter_ >= static_cast<int32_t>(cyclesPerSector_)) {
    inDeliver_ = true;
    tick(0);
    inDeliver_ = false;
  }
}

void CdromController::tick(uint32_t cycles) {
  tick(cycles, static_cast<uint32_t>(cycles / speed_));
}

void CdromController::tick(uint32_t cycles, uint32_t wallCycles) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  ++tickCalls_;
  // Is the game still taking sectors? (passSectors only moves on once it
  // has stopped.)
  if (sectorsTaken_ != takenSeen_) {
    takenSeen_ = sectorsTaken_;
    cyclesSinceTake_ = 0;
    overrunSinceTake_ = false;
  } else if (state_ == CdromState::ReadingData) {
    cyclesSinceTake_ += cycles;
  }
  // Process pending command after delay
  if (commandPending_ && cyclesUntilResponse_ > 0) {
    if (cycles >= cyclesUntilResponse_) {
      cyclesUntilResponse_ = 0;
      commandPending_ = false;
      executeCommand(pendingCommand_);
    } else {
      cyclesUntilResponse_ -= cycles;
    }
  } else if (hasSecondaryResponse_ && secondaryResponseDelay_ > 0) {
    if (cycles >= secondaryResponseDelay_) {
      secondaryResponseDelay_ = 0;
      hasSecondaryResponse_ = false;

      responseFifo_.clear();
      for (auto b : secondaryData_)
        responseFifo_.push_back(b);
      interruptFlag_ = static_cast<uint8_t>(secondaryInterrupt_);
      if (interruptCallback_ && secondaryInterrupt_ != INT_NONE) {
        interruptCallback_(static_cast<uint8_t>(secondaryInterrupt_));
      }
    } else {
      secondaryResponseDelay_ -= cycles;
    }
  }

  // The disc keeps spinning while the game services a sector: the read clock
  // runs during the ACK wait and the hold too, so the next sector is ready as
  // soon as the game is. Counting only the time after the ACK added the
  // game's response time to every sector and held 2x reads to ~80 sectors/s,
  // starving STR movies.
  bool banked = false;
  if (state_ == CdromState::ReadingData && (waitingForAck_ || sectorReady_)) {
    // Time spent waiting on the game is banked too, up to kBankSectors: the
    // game only takes interrupts at yield points, so its response time is a
    // host artefact, not a real overrun. Banking one sector here lost ~380 ms
    // of drive time a second during the intro movie. A sector the game never
    // takes is still dropped by the hold below.
    const int64_t bankCap = int64_t(cyclesPerSector_) * kBankSectors;
    // Still seeking (the command's own INT3 may be awaiting its ack): finish
    // the seek, but not into a deliverable state in the same tick.
    const int64_t want = readCycleCounter_ < 0
                             ? std::min<int64_t>(int64_t(readCycleCounter_) + cycles, 0)
                             : int64_t(readCycleCounter_) + cycles;
    if (want > bankCap) {
      if (gameStoppedTaking())
        passSectors(want - bankCap);
      else
        stalledCycles_ += uint64_t(want - bankCap);
    }
    readCycleCounter_ =
        static_cast<int32_t>(std::max<int64_t>(readCycleCounter_, std::min(want, bankCap)));
    banked = true;
    playXaAhead();
  }

  // Process ongoing reads -- deliver one sector at a time, wait for ACK
  if (state_ == CdromState::ReadingData && !waitingForAck_) {
    // Hold the next sector while the announced one hasn't reached the data
    // FIFO yet. A game that never takes it (e.g. a skipped sector) is let
    // through after a few sector times, like a hardware buffer overrun; the
    // stale sector is then dropped so the hold can't re-arm on it. This holds
    // in XA-ADPCM mode too: only the audio sectors go to the SPU there (and
    // are never announced, below); data sectors, such as STR video, still
    // go through the FIFO. Exempting XA reads skipped video sectors.
    // The timeout counts host (wall) time, not drive time: the drive runs on
    // guest time, and when the game thread runs late the VBlank schedule
    // catches up with full-frame slices microseconds apart, which would
    // expire the hold before the game had run at all. A very slow game
    // thread can still overrun.
    if (sectorReady_) {
      // At most one sector time per tick: a single long slice (up to six
      // frames) must not expire the hold before the game had a chance to run.
      holdCycles_ += std::min(wallCycles, realCyclesPerSector_);
      if (holdCycles_ < realCyclesPerSector_ * 4 && !locPSinceAnnounce_)
        return;
      locPSinceAnnounce_ = false;
      CDROM_LOG("[CDROM] overrun: lba {} never read, dropped\n", currentLba_ - 1);
      sectorReady_ = false;
      ++overrunDrops_;
      overrunSinceTake_ = true;
      if (overrunHook_)
        overrunHook_(currentLba_ - 1);
    }
    holdCycles_ = 0;
    if (!banked) {
      if (readCycleCounter_ < 0) {
        // Seek after ReadN/ReadS (readCycleCounter_ starts at -3 sectors).
        // The first sector never comes in the tick that finishes the seek:
        // with slices of up to six frames it could otherwise arrive before
        // libds installs its sector handler (the restart hang described at
        // the ReadN command).
        readCycleCounter_ = static_cast<int32_t>(
            std::min<int64_t>(int64_t(readCycleCounter_) + cycles, 0));
        return;
      }
      readCycleCounter_ += static_cast<int32_t>(cycles);
    }
    // Gated delivery (native-IRQ games): the VBlank pump runs before pending
    // interrupts are serviced, so a sector announced here could still beat
    // the previous one's DMA completion IRQ. Bank it and let the yield-point
    // hook announce it (deliverIfDue).
    if (gatedDelivery_ && !inDeliver_ &&
        readCycleCounter_ >= static_cast<int32_t>(cyclesPerSector_)) {
      const int32_t bankCap = static_cast<int32_t>(cyclesPerSector_) * kBankSectors;
      if (readCycleCounter_ > bankCap) {
        if (gameStoppedTaking())
          passSectors(readCycleCounter_ - bankCap);
        else
          cappedCycles_ += uint64_t(readCycleCounter_ - bankCap);
        readCycleCounter_ = bankCap;
      }
      playXaAhead();
      deliverHint_.store(true, std::memory_order_relaxed);
      return;
    }
    while (readCycleCounter_ >= static_cast<int32_t>(cyclesPerSector_)) {
      readCycleCounter_ -= static_cast<int32_t>(cyclesPerSector_);
      // One sector per tick; the rest is banked up to kBankSectors (see
      // deliverIfDue) and dropped beyond that, which also keeps a long read
      // from overflowing the int32.
      const int32_t bankCap = static_cast<int32_t>(cyclesPerSector_) * kBankSectors;
      if (readCycleCounter_ > bankCap) {
        if (gameStoppedTaking())
          passSectors(readCycleCounter_ - bankCap);
        else
          cappedCycles_ += uint64_t(readCycleCounter_ - bankCap);
      }
      readCycleCounter_ = std::min(readCycleCounter_, bankCap);

      // Read next sector
      if (vfs_) {
        auto sector = vfs_->readSector(currentLba_);
        ++sectorsRead_;
        lastReadLba_ = currentLba_; // the sector under the head (GetlocP)
        // XA-ADPCM mode (bit 6): a Mode 2 real-time audio sector (submode
        // RT 0x40 + audio 0x04) that passes the filter goes to the XA
        // decoder, never to the data FIFO, and raises no INT1. With the
        // filter on (bit 3), real-time audio sectors are never data either
        // (psx-spx "Data/ADPCM Sector Filtering/Delivery").
        const bool rtAudio = sector && sector->raw[15] == 2 && (sector->raw[18] & 0x44) == 0x44;
        if (rtAudio && isAdpcmSector(sector->raw)) {
          CDROM_LOG("[CDROM] XA audio lba={} (to SPU)\n", currentLba_);
          if (currentLba_ >= xaAheadLba_) // not already played by playXaAhead
            playXaSector(sector->raw);
          currentLba_++;
          continue; // raises no interrupt: go on to the next banked sector
        } else if (rtAudio && (mode_ & 0x08)) {
          currentLba_++;
          continue; // filtered out
        } else if (sector) {
          std::memcpy(sectorBuffer_.data(), sector->raw,
                      std::min<size_t>(SECTOR_SIZE_RAW, 2352));
          sectorReady_ = true;
          locPSinceAnnounce_ = false;
          ++sectorsDelivered_;

          // Determine data size based on mode
          sectorSize_ = (mode_ & (1 << 5)) ? 2340 : 2048;

          // Deliver INT1 and wait for acknowledgement before next sector
          CDROM_LOG("[CDROM] INT1 lba={}\n", currentLba_);
          waitingForAck_ = true;
          pushResponse(INT_DATA_READY, {buildStatusByte()});
        }
      }
      currentLba_++;
      break; // one announced sector per tick
    }
  }
}

// XA-ADPCM

// With XA-ADPCM on, once the game has stopped taking sectors
// (gameStoppedTaking), drive time beyond the bank isn't dropped: the disc
// keeps turning, so the head moves on past the sectors the game has no
// room for.
// On hardware the decoder takes XA sectors whatever the host is doing, and a
// data sector that finds an interrupt still pending is lost (psx-spx
// "Data/ADPCM Sector Filtering/Delivery"). Vagrant Story's title screen
// needs it: after the intro video's last frame, TITLE.STR's XA channel
// carries the title music on while the game no longer takes the video
// sectors, and holding the drive for them played ~2 XA sectors a second.
// The banked sectors stay in front of the head, still deliverable.
//
// A host hitch alone (the game thread late, as during a movie) doesn't
// count as stopping: the bank overflows, but the game takes every sector
// once it runs again, so the time is dropped as before and no data sector
// is lost. The game has stopped when the overrun hold has dropped a sector
// it never took, or when it has taken none for two banks of drive time
// (more than the longest slice the host catches up, six frames).
bool CdromController::gameStoppedTaking() const {
  if (!(mode_ & 0x40))
    return false;
  return overrunSinceTake_ ||
         cyclesSinceTake_ >= uint64_t(cyclesPerSector_) * kBankSectors * 2;
}

void CdromController::passSectors(int64_t cycles) {
  passCycles_ += cycles;
  while (passCycles_ >= int64_t(cyclesPerSector_)) {
    passCycles_ -= cyclesPerSector_;
    if (!vfs_)
      continue;
    auto sector = vfs_->readSector(currentLba_);
    ++sectorsRead_;
    lastReadLba_ = currentLba_;
    if (sector && isAdpcmSector(sector->raw)) {
      if (currentLba_ >= xaAheadLba_)
        playXaSector(sector->raw);
    } else {
      ++passedSectors_;
    }
    ++currentLba_;
  }
}

// The banked sectors are ones the disc has already turned past: their audio
// plays now, at the disc's time, rather than when the game gets round to the
// data sectors in front of them. Waiting for the bank to fill held the title
// music back ~100 ms once, when the intro video ended and the game stopped
// taking sectors (an audible gap). The XA sectors are skipped when the
// delivery reaches them (xaAheadLba_).
void CdromController::playXaAhead() {
  if (!(mode_ & 0x40) || !vfs_ || readCycleCounter_ < int32_t(cyclesPerSector_))
    return;
  const uint32_t end = currentLba_ + uint32_t(readCycleCounter_) / cyclesPerSector_;
  for (uint32_t lba = std::max(currentLba_, xaAheadLba_); lba < end; ++lba) {
    auto sector = vfs_->readSector(lba);
    if (sector && isAdpcmSector(sector->raw))
      playXaSector(sector->raw);
    xaAheadLba_ = lba + 1;
  }
}

bool CdromController::isAdpcmSector(const uint8_t *raw) const {
  if (!(mode_ & 0x40) || raw[15] != 2 || (raw[18] & 0x44) != 0x44)
    return false;
  if ((mode_ & 0x08) && (raw[16] != xaFilterFile_ || raw[17] != xaFilterChannel_))
    return false;
  return true;
}

void CdromController::playXaSector(const uint8_t *raw) {
  ++xaSectorsPlayed_;
  const uint8_t ci = raw[19];
  static thread_local int16_t left[xa::kMaxSamplesPerChannel],
      right[xa::kMaxSamplesPerChannel];
  const uint32_t n =
      xa::decodeSector(raw + xa::kSectorDataOffset, ci, xaDecoder_, left, right);
  const bool stereo = xa::isStereo(ci);
  const int repeat = xa::isHalfRate(ci) ? 2 : 1; // 18.9 kHz: each sample twice
  xaOut_.clear();
  for (uint32_t i = 0; i < n; ++i)
    for (int k = 0; k < repeat; ++k)
      xaResampler_.push(left[i], stereo ? right[i] : left[i], xaOut_);
  // The volume matrix (0x80 = 1.0) and mute; muted audio still plays out as
  // silence, so the stream keeps its timing.
  const bool mute = muted_ || adpcmMuted_;
  for (size_t i = 0; i + 1 < xaOut_.size(); i += 2) {
    const int32_t l = xaOut_[i], r = xaOut_[i + 1];
    int32_t ol = 0, or_ = 0;
    if (!mute) {
      ol = (l * atv_[0] + r * atv_[3]) >> 7;
      or_ = (r * atv_[2] + l * atv_[1]) >> 7;
    }
    xaOut_[i] = static_cast<int16_t>(std::clamp(ol, -32768, 32767));
    xaOut_[i + 1] = static_cast<int16_t>(std::clamp(or_, -32768, 32767));
  }
  if (xaCallback_ && !xaOut_.empty())
    xaCallback_(xaOut_.data(), static_cast<uint32_t>(xaOut_.size()));
}

// Push Response

void CdromController::pushResponse(CdromInt intType,
                                   std::initializer_list<uint8_t> data) {
  responseFifo_.clear();
  for (auto b : data)
    responseFifo_.push_back(b);
  interruptFlag_ = static_cast<uint8_t>(intType);
  // Fire callback immediately so BIOS events are triggered before the game
  // thread can read/acknowledge the hardware interrupt flag.
  if (interruptCallback_ && intType != INT_NONE) {
    interruptCallback_(static_cast<uint8_t>(intType));
  }
}

void CdromController::pushError(uint8_t code) {
  // psx-spx "Status code": stat bit 0 comes with the first response's errors.
  pushResponse(INT_ERROR, {static_cast<uint8_t>(buildStatusByte() | 0x01), code});
}

// Command Dispatch

void CdromController::executeCommand(uint8_t cmd) {
  CDROM_LOG("[CDROM] Command 0x{:02X}\n", cmd);
  if (s_cdTrace) {
    static long traced = 0;
    if (++traced <= s_cdTraceCap) {
      std::string ps;
      for (uint8_t v : paramFifo_)
        ps += fmt::format(" {:02X}", v);
      // `head` is where the drive is before this command; SetLoc also prints
      // its BCD target as an LBA.
      std::string target;
      if (cmd == 0x02 && paramFifo_.size() >= 3) {
        auto bcd = [](uint8_t v) { return (v >> 4) * 10 + (v & 15); };
        target = fmt::format(" target={}", (bcd(paramFifo_[0]) * 60 + bcd(paramFifo_[1])) * 75 +
                                               bcd(paramFifo_[2]) - 150);
      }
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - s_cdTraceStart)
                          .count();
      PS1_LOG(ps1::log::Debug, "cd-trace", "[CD-TRACE] #{} t={} cmd 0x{:02X} params[{}] head={}{}",
              traced, ms, cmd, ps, currentLba_, target);
    }
  }

  switch (cmd) {
  case 0x00:
    cmdSync();
    break;
  case 0x01:
    cmdGetStat();
    break;
  case 0x02:
    cmdSetLoc();
    break;
  case 0x03:
    cmdPlay();
    break;
  case 0x06:
    cmdReadN();
    break;
  case 0x08:
    cmdStop();
    break;
  case 0x09:
    cmdPause();
    break;
  case 0x0A:
    cmdInit();
    break;
  case 0x0B:
    cmdMute();
    break;
  case 0x0C:
    cmdDemute();
    break;
  case 0x0D:
    cmdSetFilter();
    break;
  case 0x0E:
    cmdSetMode();
    break;
  case 0x0F:
    cmdGetParam();
    break;
  case 0x10:
    cmdGetLocL();
    break;
  case 0x11:
    cmdGetLocP();
    break;
  case 0x13:
    cmdGetTN();
    break;
  case 0x14:
    cmdGetTD();
    break;
  case 0x15:
    cmdSeekL();
    break;
  case 0x16:
    cmdSeekP();
    break;
  case 0x19:
    cmdTest();
    break;
  case 0x1A:
    cmdGetID();
    break;
  case 0x1B:
    cmdReadS();
    break;
  default:
    CDROM_LOG("[CDROM] Unknown command: 0x{:02X}\n", cmd);
    pushError(kErrInvalidCommand);
    break;
  }
  paramFifo_.clear();
}

// Command Implementations

void CdromController::cmdSync() {
  // CdlSync (0x00): abort any pending async command and return status.
  // On real PS1 this resets the command processor.  Games (e.g. Crash
  // Bandicoot) use it during CdInit to verify the controller is responsive.
  // Response: INT3 with status byte.
  commandPending_ = false;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdGetStat() {
  motorOn_ = true;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
  // Fast loading: the host polling the drive's status during the seek ends
  // it (see cmdReadN). The first sector still waits for this INT3's ack
  // (gated delivery never announces over a pending interrupt) and for one
  // delivery period.
  if (gatedDelivery_ && state_ == CdromState::ReadingData && readCycleCounter_ < 0 &&
      cyclesPerSector_ != realCyclesPerSector_)
    readCycleCounter_ = 0;
}

void CdromController::cmdSetLoc() {
  if (paramFifo_.size() < 3) {
    pushError(kErrParamCount);
    return;
  }
  // psx-spx: packed BCD with ass < 60h and asect < 75h, else INT5(stat,10h).
  if (!isBcd(paramFifo_[0]) || !isBcd(paramFifo_[1]) || !isBcd(paramFifo_[2]) ||
      paramFifo_[1] >= 0x60 || paramFifo_[2] >= 0x75) {
    pushError(kErrBadParam);
    return;
  }
  setLocMinutes_ = fromBcd(paramFifo_[0]);
  setLocSeconds_ = fromBcd(paramFifo_[1]);
  setLocSector_ = fromBcd(paramFifo_[2]);
  seekTarget_ = msfToLba(setLocMinutes_, setLocSeconds_, setLocSector_);
  if (seekTarget_ >= 150)
    seekTarget_ -= 150; // Subtract 2-second pregap
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdPlay() {
  state_ = CdromState::Playing;
  takeSeekTarget();
  lastReadLba_ = UINT32_MAX;
  motorOn_ = true;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

// Moves the head to Setloc's target, if one is still unprocessed.
void CdromController::takeSeekTarget() {
  if (seekTarget_ != kNoSeekTarget)
    currentLba_ = seekTarget_;
  seekTarget_ = kNoSeekTarget;
}

void CdromController::cmdReadN() { startRead(false); }

void CdromController::startRead(bool streaming) {
  motorOn_ = true;
  // NOTE: do NOT clear waitingForAck_ here.  The callback-based approach
  // handles INT1 sequentially: triggerCdromEvent queues the callback,
  // drainPendingCallbacks runs it (DMA copies the sector), THEN clears the
  // gate.  If a new ReadN is issued from inside the callback (queue
  // processing), it happens BEFORE the gate is cleared, which is correct --
  // drainPendingCallbacks clears it afterwards, enabling the first sector
  // of the new read.
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});

  // psx-spx "Setloc, Read, Pause": without an unprocessed Setloc, a read in
  // progress just goes on, and a paused one resumes at the sector received
  // last (that sector comes once more).
  if (seekTarget_ == kNoSeekTarget) {
    if (state_ == CdromState::ReadingData) {
      streaming_ = streaming; // ReadS after ReadN or back: the period may change
      applySectorPeriod();
      return;
    }
    if (lastReadLba_ != UINT32_MAX)
      currentLba_ = lastReadLba_;
  }
  takeSeekTarget();

  // Transition to reading data state, tick() will handle INT1
  state_ = CdromState::ReadingData;
  ++readsStarted_;
  streaming_ = streaming; // before applySectorPeriod: streams keep real time
  lastReadLba_ = UINT32_MAX;
  // A new read discards the drive's buffered sector. The data FIFO is only
  // reset by the request register, so a handler can still DMA the rest of
  // the current sector after queueing the next read.
  sectorReady_ = false;
  holdCycles_ = 0;
  // A new read starts the passing / play-ahead bookkeeping afresh.
  passCycles_ = 0;
  xaAheadLba_ = 0;
  takenSeen_ = sectorsTaken_;
  cyclesSinceTake_ = 0;
  overrunSinceTake_ = false;
  // The decoder and resampler keep their history (as the hardware's do):
  // resetting it here clicked when a game loops a stream with ReadS.
  CDROM_LOG("[CDROM] ReadN from lba={}\n", currentLba_);
  // One line per read command, for the bug report's events: the sector and
  // the disc file that holds it (a streaming ReadS of a movie is one line too).
  fmt::print("[CDREAD] lba={} file={}{}\n", currentLba_,
             vfs_ ? vfs_->fileNameForLba(currentLba_) : std::string(),
             streaming ? " (stream)" : "");
  // Speed: bit7 of mode = double speed
  realCyclesPerSector_ = (mode_ & 0x80) ? (33868800 / 150) : (33868800 / 75);
  applySectorPeriod();
  // Seek delay before the first sector: 3 sector times (~20 ms at 2x), still
  // shorter than a real drive's seek. The drive is ticked once per frame
  // (~2.5 sectors at 2x), so the first INT1 lands two frames after ReadN.
  // When that was a single tick, a sector arriving in the very next tick was
  // dropped, libds's handler then saw sector N+1 where it expected N, and it
  // restarted the read forever (Vagrant Story boot).
  //
  // Where libds arms its handler (rood-reverse's matching decomp of VS's
  // libcd/libds): ReadN completes on its INT3 (libcd CD_getintr, CD_comAttr
  // has no second response for it), DS_sync_dispatch -> DS_sync_user ->
  // DS_queue_sync_cb then call the DsPacket's callback, which is VS's
  // diskReadCommandCallback -> DsStartReadySystem: the handler is armed
  // inside the handler that acknowledges ReadN. The GetStat that
  // DS_vsync_handler sends on the next VBlank (systemStatus 0x11, waiting
  // for the "reading" bit) comes later still.
  //
  // Fast loading ends the seek at that GetStat (cmdGetStat), with gated
  // delivery only, so the first sector comes one delivery period after its
  // acknowledge, at a yield point outside the interrupt handler: after the
  // arming, with a frame to spare. A host that never polls still gets the
  // first sector 4 real sector times after ReadN (3 of seek, then one
  // delivery period, which fast loading shortens).
  readCycleCounter_ =
      -static_cast<int32_t>(4 * realCyclesPerSector_ - cyclesPerSector_);
}

void CdromController::applySectorPeriod() {
  const bool fast = fastLoad_ && !streaming_ && !(mode_ & 0x40);
  cyclesPerSector_ = !fast ? realCyclesPerSector_
                     : (mode_ & 0x80) ? kFastSectorCycles
                                      : 2 * kFastSectorCycles;
}

void CdromController::cmdReadS() { startRead(true); }

void CdromController::cmdStop() {
  state_ = CdromState::Idle;
  // psx-spx: the first response has the read bit clear already, but the
  // motor bit only drops in the second.
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
  motorOn_ = false;

  // Secondary response: INT2 (Complete) after the spindle stops.
  // On real hardware this takes a few hundred ms, but we fire it quickly
  // (well within one frame) so the game's Stop-wait loop can proceed.
  hasSecondaryResponse_ = true;
  secondaryResponseDelay_ = 5000;
  secondaryInterrupt_ = INT_COMPLETE;
  secondaryData_ = {buildStatusByte()};
}

void CdromController::cmdPause() {
  // psx-spx: the first response is "still with bit5 set if a Read command was
  // active"; the second has it clear.
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
  state_ = CdromState::Paused;

  // Secondary response: INT2 (Complete) after the drive stops reading.
  hasSecondaryResponse_ = true;
  secondaryResponseDelay_ = 10000; // Short delay for pause completion
  secondaryInterrupt_ = INT_COMPLETE;
  secondaryData_ = {buildStatusByte()};
}

void CdromController::cmdInit() {
  state_ = CdromState::Idle;
  xaDecoder_.reset();
  xaResampler_.reset();
  mode_ = 0x20; // psx-spx Init: "Sets mode=20h"
  motorOn_ = true;

  // Cancel any pending secondary response from a previous command (e.g.,
  // CdlPause INT2 that hasn't fired yet).  CdlInit is a full hardware reset;
  // delivering a stale secondary after it would confuse the CdInit polling loop
  // by re-triggering INT2 via the cdSyncByte watchpoint.
  hasSecondaryResponse_ = false;
  secondaryResponseDelay_ = 0;

  // Deliver INT3 (Acknowledge) immediately.
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});

  // Deliver INT2 (Complete) immediately after INT3.
  //
  // The game's CdInit retry loop checks the CDROM interrupt flag register
  // (interruptFlag_) after sending CdlInit to verify INT2 (Complete=2)
  // was received.  Firing INT3 then INT2 in sequence ensures interruptFlag_=2
  // when the game reads it, allowing the success condition to pass.
  //
  // On real hardware INT2 arrives ~300-400ms after INT3, but our HLE fires
  // it synchronously.  hasSecondaryResponse_ is intentionally NOT set here --
  // using the deferred secondary (via watchpoint) caused INT2 to fire
  // BEFORE CdlInit was sent, leaving interruptFlag_=3 (INT3) when the game
  // checked, which caused the 5-retry "CdInit: Init failed" loop.
  responseFifo_.clear();
  responseFifo_.push_back(buildStatusByte());
  interruptFlag_ = static_cast<uint8_t>(INT_COMPLETE);
  if (interruptCallback_)
    interruptCallback_(static_cast<uint8_t>(INT_COMPLETE));
  // hasSecondaryResponse_ = false (default) -- no deferred INT2 needed.
}

void CdromController::cmdMute() {
  muted_ = true;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdDemute() {
  muted_ = false;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdSetFilter() {
  if (paramFifo_.size() >= 2) {
    xaFilterFile_ = paramFifo_[0];
    xaFilterChannel_ = paramFifo_[1];
  }
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdSetMode() {
  if (!paramFifo_.empty()) {
    mode_ = paramFifo_[0];
  }
  // A mode change during a read applies from the next sector (XA on: back
  // to real time).
  if (state_ == CdromState::ReadingData) {
    realCyclesPerSector_ = (mode_ & 0x80) ? (33868800 / 150) : (33868800 / 75);
    applySectorPeriod();
  }
  CDROM_LOG("[CDROM] SetMode: mode_=0x{:02X}\n", mode_);
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
}

void CdromController::cmdGetParam() {
  pushResponse(INT_ACKNOWLEDGE,
               {buildStatusByte(), mode_, 0x00, xaFilterFile_, xaFilterChannel_});
}

void CdromController::cmdGetLocL() {
  // The header and subheader of the sector read last. None since power-on, or
  // while a new read still seeks: error 80h (psx-spx; ps1-tests cdrom/getloc).
  std::optional<Sector> sector;
  if (vfs_ && lastReadLba_ != UINT32_MAX)
    sector = vfs_->readSector(lastReadLba_);
  if (!sector) {
    pushError(kErrNotReady);
    return;
  }
  const uint8_t *h = sector->raw + 12;
  pushResponse(INT_ACKNOWLEDGE, {h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]});
}

void CdromController::cmdGetLocP() {
  // Q is the sector under the head: the one read last.
  uint32_t lba = lastReadLba_ != UINT32_MAX ? lastReadLba_ : currentLba_;
  if (!libcryptSectors_.empty()) {
    // LibCrypt: a modified sector's Q has a bad CRC, which the drive drops, so
    // it keeps reporting the last good position (psx-spx "CDROM Protection -
    // LibCrypt").
    while (lba > 0 && libcryptSectors_.count(lba))
      --lba;
    // The check reads with ReadS and asks GetlocP at each sector's INT1, but
    // never fetches the data. A real drive turns on regardless; here the
    // overrun hold would keep the unfetched sector for 4 sector times of host
    // time (~53 ms at 1x, so ~8 s per check, and far longer in guest time at
    // a faster game speed). A position read while the announced sector waits
    // ends its hold at the next tick, through the normal overrun path; a game
    // that fetches the sector before acknowledging INT1 still gets it.
    if (state_ == CdromState::ReadingData && sectorReady_)
      locPSinceAnnounce_ = true;
  }
  uint8_t m, s, f;
  lbaToMsf(lba + 150, m, s, f);
  if (s_cdTrace && !libcryptSectors_.empty())
    fmt::print("[CDTRACE] GetlocP lba={} (head {}, last read {})\n", lba, currentLba_,
               int64_t(lastReadLba_ == UINT32_MAX ? -1 : int64_t(lastReadLba_)));
  // First the position within track 1, which starts at 00:02:00.
  uint8_t rm, rs, rf;
  lbaToMsf(lba, rm, rs, rf);
  pushResponse(INT_ACKNOWLEDGE, {0x01, 0x01, toBcd(rm), toBcd(rs), toBcd(rf),
                                 toBcd(m), toBcd(s), toBcd(f)});
}

void CdromController::cmdGetTN() {
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte(), 0x01, 0x01}); // 1 track
}

void CdromController::cmdGetTD() {
  // psx-spx: track 0 is the end of the last track, 1..NN a track's start,
  // rounded down to the second; anything else is error 10h. One track here
  // (GetTN).
  const uint8_t track = paramFifo_.empty() ? 0 : paramFifo_[0];
  if (track > 1) {
    pushError(kErrBadParam);
    return;
  }
  uint32_t lba = 0;
  if (track == 0) {
    lba = 74 * 60 * 75 - 150; // size unknown (yet): 74 minutes
    if (vfs_) {
      const auto lock = vfs_->lockImage();
      if (const DiscImage *image = vfs_->image(); image && image->resolved())
        if (const uint32_t total = image->getTotalSectors())
          lba = total;
    }
  }
  uint8_t m, s, f;
  lbaToMsf(lba + 150, m, s, f);
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte(), toBcd(m), toBcd(s)});
}

void CdromController::cmdSeekL() {
  takeSeekTarget();
  lastReadLba_ = currentLba_; // the drive reads headers there from now on
  state_ = CdromState::Seeking;
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});

  // Second response after seek completes
  hasSecondaryResponse_ = true;
  secondaryResponseDelay_ = 50000;    // Seek mechanical delay
  secondaryInterrupt_ = INT_COMPLETE; // INT2
  state_ = CdromState::Idle; // State becomes idle immediately after seeking
  secondaryData_ = {buildStatusByte()};
}

void CdromController::cmdSeekP() { cmdSeekL(); }

void CdromController::cmdTest() {
  if (!paramFifo_.empty() && paramFifo_[0] == 0x20) {
    // Get CDROM BIOS date/version
    pushResponse(INT_ACKNOWLEDGE, {0x98, 0x06, 0x10, 0xC3});
  } else {
    pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});
  }
}

void CdromController::cmdGetID() {
  motorOn_ = true;
  // First response: acknowledge
  pushResponse(INT_ACKNOWLEDGE, {buildStatusByte()});

  // Second response (INT5) after a delay: return licensed game ID
  // SCEI = Sony Computer Entertainment Inc
  // 02,00 = disc type (licensed data disc)
  // 20,00,53,43,45,49 = "  SCEI"
  hasSecondaryResponse_ = true;
  secondaryResponseDelay_ = 20000;    // Arbitrary mechanical delay
  // A licensed disc completes with INT2 (INT5 is for no disc / unlicensed,
  // psx-spx "GetID"); the PAL discs' LibCrypt check waits for that INT2.
  secondaryInterrupt_ = INT_COMPLETE; // INT2
  secondaryData_ = {0x02, 0x00, 0x20, 0x00, 0x53, 0x43, 0x45, uint8_t(regionLetter_)};
}

// Save states

template <class Ar> void CdromController::stateIo(Ar &a) {
  a.io(state_);
  a.io(indexReg_);
  a.io(paramFifo_);
  a.io(responseFifo_);
  a.io(interruptFlag_);
  a.io(interruptEnable_);
  a.io(setLocMinutes_);
  a.io(setLocSeconds_);
  a.io(setLocSector_);
  a.io(currentLba_);
  a.io(seekTarget_);
  a.io(mode_);
  a.io(sectorBuffer_);
  a.io(sectorSize_);
  a.io(sectorReady_);
  a.io(streaming_);
  a.io(sectorsTaken_);
  a.io(deliverHint_);
  a.io(fifoBuffer_);
  a.io(fifoSize_);
  a.io(fifoOff_);
  a.io(fifoPos_);
  a.io(fifoLoaded_);
  a.io(fifoLba_);
  a.io(holdCycles_);
  a.io(cyclesUntilResponse_);
  a.io(realCyclesPerSector_);
  a.io(readCycleCounter_);
  a.io(waitingForAck_);
  a.io(xaFilterFile_);
  a.io(xaFilterChannel_);
  a.io(xaDecoder_);
  xaResampler_.stateIo(a);
  a.io(muted_);
  a.io(adpcmMuted_);
  a.io(atvPending_);
  a.io(atv_);
  a.io(takenSeen_);
  a.io(cyclesSinceTake_);
  a.io(overrunSinceTake_);
  a.io(xaAheadLba_);
  a.io(passCycles_);
  a.io(motorOn_);
  a.io(shellOpen_);
  a.io(pendingCommand_);
  a.io(commandPending_);
  a.io(hasSecondaryResponse_);
  a.io(secondaryResponseDelay_);
  a.io(secondaryInterrupt_);
  a.io(secondaryData_);
}

void CdromController::saveState(state::Writer &w) const {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  w.begin("CDRM");
  const_cast<CdromController *>(this)->stateIo(w);
  w.end();
}

void CdromController::loadState(state::Reader &r) {
  std::lock_guard<std::recursive_mutex> lk(mtx_);
  r.begin("CDRM");
  if (!r.ok())
    return;
  stateIo(r);
  r.end();
  if (!r.ok())
    return;
  if (static_cast<uint8_t>(state_) > static_cast<uint8_t>(CdromState::SpinUp))
    state_ = CdromState::Idle;
  indexReg_ &= 3;
  sectorSize_ = std::min<uint32_t>(sectorSize_, static_cast<uint32_t>(sectorBuffer_.size()));
  fifoSize_ = std::min<uint32_t>(fifoSize_, static_cast<uint32_t>(fifoBuffer_.size()));
  fifoPos_ = std::min(fifoPos_, fifoSize_);
  fifoOff_ = std::min<uint32_t>(fifoOff_, static_cast<uint32_t>(fifoBuffer_.size()));
  if (realCyclesPerSector_ == 0)
    realCyclesPerSector_ = 33868800 / 75;
  inDeliver_ = false;
  // lastReadLba_ isn't in the state. The head still at Setloc's position:
  // a finished seek there, or a read that hasn't had a sector yet. Anywhere
  // else it is past the sector read last.
  uint32_t setLoc = msfToLba(setLocMinutes_, setLocSeconds_, setLocSector_);
  if (setLoc >= 150)
    setLoc -= 150;
  if (currentLba_ == 0)
    lastReadLba_ = UINT32_MAX;
  else if (currentLba_ != setLoc)
    lastReadLba_ = currentLba_ - 1;
  else
    lastReadLba_ = state_ == CdromState::Idle ? currentLba_ : UINT32_MAX;
  applySectorPeriod(); // the host's fast-load setting decides the delivery period
}

} // namespace ps1::cdrom
