#include "runtime/spu/spu.h"
#include "runtime/profile.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include "runtime/metrics.h"
#include <fmt/format.h>
#include <string>
#include <vector>

namespace ps1::spu {

// ADPCM Filter Coefficients
constexpr int32_t SPU::ADPCM_FILTER_POS[5];
constexpr int32_t SPU::ADPCM_FILTER_NEG[5];

// Constructor / Destructor

SPU::SPU() { reset(); }

SPU::~SPU() = default;

void SPU::reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto &v : voices_) {
    v = Voice{};
  }
  std::memset(soundRam_, 0, sizeof(soundRam_));
  spuCtrl_ = 0;
  spuStat_ = 0;
  mainVolL_ = 0;
  mainVolR_ = 0;
  irqAddr_ = 0;
  irqPending_ = false;
  pending_.clear();
  deferredKeyOffMask_ = 0;
  keyOnPendingMask_ = 0;
  std::fill(std::begin(keyOffDueClock_), std::end(keyOffDueClock_), uint64_t{0});
  std::fill(std::begin(queuedCount_), std::end(queuedCount_), uint16_t{0});
  std::fill(std::begin(queuedLatest_), std::end(queuedLatest_), uint16_t{0});
  lastMixTimeNs_ = 0;
  sampleClock_ = 0;
  std::fill(std::begin(lastKeyOnClock_), std::end(lastKeyOnClock_), uint64_t{0});
  std::fill(std::begin(voiceRegShadow_), std::end(voiceRegShadow_), uint16_t{0});
  std::fill(std::begin(globalRegShadow_), std::end(globalRegShadow_), uint16_t{0});
  noiseOn_ = 0;
  pitchModOn_ = 0;
  reverbOn_ = 0;
  endxFlags_ = 0;
  transferAddr_ = 0;
  transferCtrl_ = 0;
  reverb_ = ReverbConfig{};
  reverbBufferAddr_ = 0;
  reverbOddTick_ = false;
  reverbRingPos_ = 0;
  std::fill(std::begin(reverbInL_), std::end(reverbInL_), int16_t{0});
  std::fill(std::begin(reverbInR_), std::end(reverbInR_), int16_t{0});
  std::fill(std::begin(reverbOutHistL_), std::end(reverbOutHistL_), int16_t{0});
  std::fill(std::begin(reverbOutHistR_), std::end(reverbOutHistR_), int16_t{0});
  noiseLevel_ = 0;
  noiseTimer_ = 0;
  noiseStep_ = 0;
  xaBuffer_.clear();
  cdDaBuffer_.clear();
  xaReadPos_ = 0;
  cdDaReadPos_ = 0;
  cdVolL_ = cdVolR_ = 0;
  xaPlaying_ = false;
  xaFramesSincePush_ = 0;
  xaFramesPlayed_ = xaUnderruns_ = xaFramesDropped_ = 0;
}

// Register I/O

// Per-voice census.  Sound effects and music use disjoint voice ranges in
// Crash, so "which voices ever get programmed, and which ever get keyed on" is
// the one measurement that separates a music driver that plays nothing from a
// music driver that never runs.  Names are built once, off the hot path.
namespace {
const std::string &voiceStartMetric(uint32_t voice) {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> v;
    for (uint32_t i = 0; i < NUM_VOICES; i++)
      v.push_back(fmt::format("spu.voice_start.{:02}", i));
    return v;
  }();
  return names[voice];
}

const std::string &voiceKeyOnMetric(uint32_t voice) {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> v;
    for (uint32_t i = 0; i < NUM_VOICES; i++)
      v.push_back(fmt::format("spu.key_on.{:02}", i));
    return v;
  }();
  return names[voice];
}
} // namespace

// PS1_SPU_STATS, per stats period (see generateSamples).
static uint32_t s_keyOnsForStats = 0;
static uint32_t s_maxPending = 0;     // most queued writes at one mix
static uint32_t s_keyOffAtBirth = 0;  // KOFF within 64 samples of the voice's KON

namespace {
std::atomic<int64_t> s_writeTimeNs{0}; // see setWriteTime
int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
// Writes the mixer replays in order (see SPU::PendingWrite).
bool queuedRegister(uint32_t offset) {
  return offset < 0x180 || (offset >= 0x188 && offset <= 0x19A);
}
// SPUSTAT after SPUCNT is written: the mode bits, the DMA request of the
// transfer mode, and the IRQ9 flag unless SPUCNT bit 6 acknowledges it.
uint16_t statusFor(uint16_t ctrl, uint16_t stat) {
  const uint16_t request = !(ctrl & 0x20) ? 0 : (ctrl & 0x10) ? 0x280 : 0x180;
  return static_cast<uint16_t>((ctrl & 0x3F) | request | (stat & ctrl & 0x40));
}
constexpr size_t kMaxPending = 16384; // no mixer running: stop queueing
// Index into queuedCount_/queuedLatest_ for a voice's 0x0C or 0x0E, or -1.
int liveRegSlot(uint32_t offset) {
  if (offset >= 0x180)
    return -1;
  const uint32_t reg = offset % 0x10;
  return reg == 0x0C ? static_cast<int>(offset / 0x10) * 2
         : reg == 0x0E ? static_cast<int>(offset / 0x10) * 2 + 1
                       : -1;
}
} // namespace

// The default minimum note is one tick of VS's 240 Hz sound driver: the
// shortest note it plays, so a key-off closer than that to its key-on comes
// from ticks that reached the mixer bunched together (a catch-up after a
// stall, fast forward, or lockstep's once-a-frame mix).
void SPU::setMinNoteSamples(uint32_t samples) {
  std::lock_guard<std::mutex> lock(mutex_);
  minNoteSamples_ = samples;
}

void SPU::setRealtimeScheduling(bool on) {
  std::lock_guard<std::mutex> lock(mutex_);
  realtime_ = on;
}

void setWriteTime(int64_t ns) {
  // PS1_SPU_TICK_STAMP=0 stamps writes when they are made instead (for A/B
  // runs with tools/sfx_compare.py).
  static const bool on = [] {
    const char *e = std::getenv("PS1_SPU_TICK_STAMP");
    return !(e && e[0] == '0');
  }();
  if (on)
    s_writeTimeNs.store(ns, std::memory_order_relaxed);
}

void SPU::writeRegister(uint32_t addr, uint16_t val) {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint32_t offset = addr - 0x1F801C00;
  if (trace_)
    trace_('W', offset, val, 0);
  if (offset >= 0x180 && offset < 0x400)
    globalRegShadow_[(offset - 0x180) / 2] = val;
  if (!queuedRegister(offset)) {
    applyRegister(offset, val);
    return;
  }
  if (offset < 0x180) {
    voiceRegShadow_[offset / 2] = val;
    // Per-voice census: which voices ever get programmed (counted at write
    // time, before the write is replayed).
    if (offset % 0x10 == 0x06 && ps1::metrics::enabled())
      ps1::metrics::count(voiceStartMetric(offset / 0x10));
  }
  // A key-on clears the voice's ENDX bit for anyone reading it right away,
  // and keeps it clear until the key-on is replayed.
  if (offset == 0x188 || offset == 0x18A) {
    const uint32_t bits = offset == 0x188 ? val : static_cast<uint32_t>(val) << 16;
    endxFlags_ &= ~bits;
    keyOnPendingMask_ |= bits;
  }
  if (const int slot = liveRegSlot(offset); slot >= 0) {
    ++queuedCount_[slot];
    queuedLatest_[slot] = val;
  }
  // A tick's writes carry the time it was due (never a time still ahead).
  const int64_t now = steadyNowNs();
  const int64_t stamp = s_writeTimeNs.load(std::memory_order_relaxed);
  pending_.push_back(PendingWrite{stamp ? std::min(stamp, now) : now,
                                  static_cast<uint16_t>(offset), val});
  if (pending_.size() > kMaxPending)
    applyPending(pending_.size());
}

void SPU::applyPending(size_t count) {
  for (size_t i = 0; i < count; ++i)
    replayWrite(pending_[i]);
  pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(count));
}

void SPU::replayWrite(const PendingWrite &w) {
  if (const int slot = liveRegSlot(w.offset); slot >= 0 && queuedCount_[slot] > 0)
    --queuedCount_[slot];
  if (trace_ && w.offset >= 0x188 && w.offset <= 0x18E && w.value)
    trace_('K', w.offset, w.value, sampleClock_);
  applyRegister(w.offset, w.value);
}

void SPU::applyRegister(uint32_t offset, uint16_t val) {
  // Per-voice registers: 0x00-0x17F (24 voices x 0x10 each)
  if (offset < 0x180) {
    uint32_t voiceIdx = offset / 0x10;
    uint32_t reg = offset % 0x10;
    Voice &v = voices_[voiceIdx];

    switch (reg) {
    case 0x00:
      v.volumeLeft = static_cast<int16_t>(val);
      if (!(val & 0x8000))
        v.sweepLeft = static_cast<int16_t>(val << 1); // a sweep starts from here
      break;
    case 0x02:
      v.volumeRight = static_cast<int16_t>(val);
      if (!(val & 0x8000))
        v.sweepRight = static_cast<int16_t>(val << 1);
      break;
    case 0x04:
      v.pitch = val;
      break;
    case 0x06:
      v.startAddr = val;
      break;
    case 0x08:
      v.adsrLo = val;
      break;
    case 0x0A:
      v.adsrHi = val;
      break;
    case 0x0C: // the envelope level itself
      v.currentVolume = val;
      v.adsrVolume = std::clamp<int32_t>(static_cast<int16_t>(val), 0, 0x7FFF);
      break;
    case 0x0E:
      v.repeatAddr = val;
      if (v.adsrPhase != AdsrPhase::Off && !v.firstBlock)
        v.ignoreLoopAddress = true;
      break;
    }
    return;
  }

  // Global registers: 0x180+
  switch (offset) {
  case 0x180:
    mainVolL_ = static_cast<int16_t>(val);
    if (!(val & 0x8000))
      mainSweepL_ = static_cast<int16_t>(val << 1);
    break;
  case 0x182:
    mainVolR_ = static_cast<int16_t>(val);
    if (!(val & 0x8000))
      mainSweepR_ = static_cast<int16_t>(val << 1);
    break;
  case 0x184:
    reverb_.volumeLeft = static_cast<int16_t>(val);
    break;
  case 0x186:
    reverb_.volumeRight = static_cast<int16_t>(val);
    break;

  // Key On / Key Off (Lo/Hi) -- trigger registers: a 1 bit keys the voice,
  // a 0 bit does nothing (SpuSetKey writes both halves on every note, so a
  // `0x18A = 0` must not touch the high voices). Writes reach here in order,
  // from the queue, at the sample they were scheduled for.
  case 0x188:
  case 0x18A: {
    const uint32_t bits = offset == 0x188 ? val : static_cast<uint32_t>(val) << 16;
    keyOnPendingMask_ &= ~bits;
    deferredKeyOffMask_ &= ~bits; // a new note supersedes a held-back release
    for (uint32_t i = 0; i < NUM_VOICES; i++)
      if ((bits >> i) & 1) {
        keyOnVoice(i);
        lastKeyOnClock_[i] = sampleClock_ + 1;
        ++s_keyOnsForStats;
        if (ps1::metrics::enabled())
          ps1::metrics::count(voiceKeyOnMetric(i));
      }
    break;
  }
  case 0x18C:
  case 0x18E: {
    const uint32_t bits = offset == 0x18C ? val : static_cast<uint32_t>(val) << 16;
    for (uint32_t i = 0; i < NUM_VOICES; i++)
      if ((bits >> i) & 1) {
        const uint64_t age = lastKeyOnClock_[i] ? sampleClock_ + 1 - lastKeyOnClock_[i] : ~0ull;
        if (age < minNoteSamples_) {
          ++s_keyOffAtBirth;
          deferredKeyOffMask_ |= 1u << i;
          keyOffDueClock_[i] = lastKeyOnClock_[i] + minNoteSamples_;
        } else {
          keyOffVoice(i);
        }
      }
    break;
  }

  // Pitch Mod Enable
  case 0x190:
    pitchModOn_ = (pitchModOn_ & 0xFFFF0000) | val;
    break;
  case 0x192:
    pitchModOn_ =
        (pitchModOn_ & 0x0000FFFF) | (static_cast<uint32_t>(val) << 16);
    break;

  // Noise Mode Enable
  case 0x194:
    noiseOn_ = (noiseOn_ & 0xFFFF0000) | val;
    break;
  case 0x196:
    noiseOn_ = (noiseOn_ & 0x0000FFFF) | (static_cast<uint32_t>(val) << 16);
    break;

  // Reverb On (read by the mixer each sample)
  case 0x198:
    reverbOn_ = (reverbOn_ & 0xFFFF0000) | val;
    break;
  case 0x19A:
    reverbOn_ = (reverbOn_ & 0x0000FFFF) | (static_cast<uint32_t>(val) << 16);
    break;

  // ENDX -- read-only: the hardware overwrites what is written here
  case 0x19C:
  case 0x19E:
    break;

  // Reverb work area start
  case 0x1A2:
    reverb_.workAreaStart = val;
    reverbBufferAddr_ = static_cast<uint32_t>(val) * 8; // "also sets the current buffer address"
    break;

  // IRQ address
  case 0x1A4:
    irqAddr_ = val;
    break;

  // Transfer address
  case 0x1A6:
    transferAddr_ = static_cast<uint32_t>(val) * 8;
    break;

  // Transfer data (FIFO)
  case 0x1A8:
    writeTransferData(val);
    break;

  // SPU Control
  case 0x1AA:
    spuCtrl_ = val;
    // Immediately update SPUSTAT to mirror control bits 0-5.
    // On real hardware this happens within a few CPU cycles.
    // Without this, PsyQ SpuInit busy-waits on SPUSTAT forever
    // because generateSamples() (audio callback) hasn't fired yet.
    spuStat_ = statusFor(val, spuStat_);
    // Noise frequency step from bits 8-13
    noiseStep_ = (val >> 8) & 0x3F;
    break;

  // Transfer Control
  case 0x1AC:
    transferCtrl_ = val;
    break;

  // SPU Status -- read only, ignore writes
  case 0x1AE:
    break;

  // CD audio input volume L/R (CD-DA and XA-ADPCM)
  case 0x1B0:
    cdVolL_ = static_cast<int16_t>(val);
    break;
  case 0x1B2:
    cdVolR_ = static_cast<int16_t>(val);
    break;

  // External Audio Volume
  case 0x1B4:
    break;
  case 0x1B6:
    break;

  // Current main volume (read-only)
  case 0x1B8:
    break;
  case 0x1BA:
    break;

  default:
    // Reverb registers (0x1C0-0x1FF)
    if (offset >= 0x1C0 && offset < 0x200) {
      uint32_t reverbIdx = (offset - 0x1C0) / 2;
      if (reverbIdx < 32) {
        reverb_.regs[reverbIdx] = val;
      }
    }
    break;
  }
}

uint16_t SPU::readRegister(uint32_t addr) const {
  const uint16_t value = readRegisterLocked(addr);
  if (trace_) {
    const uint32_t offset = addr - 0x1F801C00;
    if ((offset < 0x180 && (offset % 0x10 == 0x0C || offset % 0x10 == 0x0E)) ||
        offset == 0x19C || offset == 0x19E || offset == 0x1AE)
      trace_('R', offset, value, 0);
  }
  return value;
}

uint16_t SPU::readRegisterLocked(uint32_t addr) const {
  std::lock_guard<std::mutex> lock(mutex_);
  uint32_t offset = addr - 0x1F801C00;

  // Per-voice registers
  if (offset < 0x180) {
    uint32_t voiceIdx = offset / 0x10;
    uint32_t reg = offset % 0x10;
    const Voice &v = voices_[voiceIdx];

    switch (reg) {
    case 0x00: // as written, even while the write is still queued
    case 0x02:
    case 0x04:
    case 0x06:
    case 0x08:
    case 0x0A:
      return voiceRegShadow_[offset / 2];
    case 0x0C: // live, unless the game's own write is still queued
    case 0x0E:
      if (const int slot = liveRegSlot(offset); queuedCount_[slot] > 0)
        return queuedLatest_[slot];
      return reg == 0x0C ? projectedEnvelope(voiceIdx) : v.repeatAddr;
    }
    return 0;
  }

  switch (offset) {
  case 0x19C: // a voice with a key-on still queued hasn't ended
    return (endxFlags_ & ~keyOnPendingMask_) & 0xFFFF;
  case 0x19E:
    return ((endxFlags_ & ~keyOnPendingMask_) >> 16) & 0xFFFF;
  case 0x1AE:
    return spuStat_;
  case 0x1B8: // the main volume a sweep has reached
    return static_cast<uint16_t>(mainSweepL_);
  case 0x1BA:
    return static_cast<uint16_t>(mainSweepR_);
  }
  if (offset >= 0x200 && offset < 0x200 + NUM_VOICES * 4) {
    const Voice &v = voices_[(offset - 0x200) / 4];
    return static_cast<uint16_t>((offset & 2) ? v.sweepRight : v.sweepLeft);
  }
  // Everything else reads back as written (psx-spx), also while the write is
  // still queued. That includes the transfer address, which doesn't move
  // with the data: Crash's driver writes it and polls until it reads back.
  if (offset < 0x400)
    return globalRegShadow_[(offset - 0x180) / 2];
  return 0;
}

// The registers' last written values aren't in the save state; the state's
// own fields give them back.
void SPU::rebuildRegShadow() {
  std::fill(std::begin(globalRegShadow_), std::end(globalRegShadow_), uint16_t{0});
  auto set = [this](uint32_t offset, uint32_t val) {
    globalRegShadow_[(offset - 0x180) / 2] = static_cast<uint16_t>(val);
  };
  set(0x180, mainVolL_);
  set(0x182, mainVolR_);
  set(0x184, reverb_.volumeLeft);
  set(0x186, reverb_.volumeRight);
  set(0x190, pitchModOn_);
  set(0x192, pitchModOn_ >> 16);
  set(0x194, noiseOn_);
  set(0x196, noiseOn_ >> 16);
  set(0x198, reverbOn_);
  set(0x19A, reverbOn_ >> 16);
  set(0x1A2, reverb_.workAreaStart);
  set(0x1A4, irqAddr_);
  set(0x1A6, transferAddr_ / 8); // where it has got to: the start isn't saved
  set(0x1AA, spuCtrl_);
  set(0x1AC, transferCtrl_);
  set(0x1B0, cdVolL_);
  set(0x1B2, cdVolR_);
  for (uint32_t i = 0; i < 32; i++)
    set(0x1C0 + i * 2, reverb_.regs[i]);
  for (const PendingWrite &w : pending_)
    if (w.offset >= 0x180 && w.offset < 0x400)
      set(w.offset, w.value);
}

// Sound RAM Access

void SPU::writeSoundRam(uint32_t addr, uint16_t val) {
  if (addr + 1 < SOUND_RAM_SIZE) {
    soundRam_[addr] = val & 0xFF;
    soundRam_[addr + 1] = (val >> 8) & 0xFF;
  }
}

uint16_t SPU::readSoundRam(uint32_t addr) const {
  if (addr + 1 < SOUND_RAM_SIZE) {
    return soundRam_[addr] | (soundRam_[addr + 1] << 8);
  }
  return 0;
}

void SPU::loadSoundRam(const uint8_t *data) {
  std::memcpy(soundRam_, data, SOUND_RAM_SIZE);
}

void SPU::setTransferAddr(uint16_t val) {
  transferAddr_ = static_cast<uint32_t>(val) * 8;
}

void SPU::writeTransferData(uint16_t val) {
  if (transferAddr_ + 1 < SOUND_RAM_SIZE) {
    soundRam_[transferAddr_] = val & 0xFF;
    soundRam_[transferAddr_ + 1] = (val >> 8) & 0xFF;
    transferAddr_ += 2;
    if (transferAddr_ >= SOUND_RAM_SIZE) {
      transferAddr_ = 0;
    }
  }
}

uint16_t SPU::readTransferData() {
  const uint16_t val = readSoundRam(transferAddr_);
  transferAddr_ = (transferAddr_ + 2) % SOUND_RAM_SIZE;
  return val;
}

// XA / CD-DA

void SPU::pushXaSamples(const int16_t *samples, uint32_t count) {
  std::lock_guard<std::mutex> lock(mutex_);
  count &= ~1u; // whole frames
  xaBuffer_.insert(xaBuffer_.end(), samples, samples + count);
  xaFramesSincePush_ = 0;
  const size_t queued = (xaBuffer_.size() - xaReadPos_) / 2;
  if (queued > kXaTrimFrames) {
    const size_t drop = (queued - kXaTargetFrames) * 2;
    xaReadPos_ += static_cast<uint32_t>(drop);
    xaFramesDropped_ += drop / 2;
  }
  if (xaReadPos_ >= xaBuffer_.size() / 2) { // keep the vector from growing
    xaBuffer_.erase(xaBuffer_.begin(), xaBuffer_.begin() + xaReadPos_);
    xaReadPos_ = 0;
  }
}

void SPU::flushCdAudio() {
  std::lock_guard<std::mutex> lock(mutex_);
  xaFramesDropped_ += (xaBuffer_.size() - xaReadPos_) / 2;
  xaBuffer_.clear();
  xaReadPos_ = 0;
  xaPlaying_ = false;
  cdDaBuffer_.clear();
  cdDaReadPos_ = 0;
}

SPU::CdAudioStats SPU::cdAudioStats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return {xaFramesPlayed_, xaUnderruns_, xaFramesDropped_,
          static_cast<uint32_t>((xaBuffer_.size() - xaReadPos_) / 2)};
}

void SPU::pushCdDaSamples(const int16_t *samples, uint32_t count) {
  std::lock_guard<std::mutex> lock(mutex_);
  cdDaBuffer_.insert(cdDaBuffer_.end(), samples, samples + count);
}

// Key On / Off

void SPU::keyOnVoice(uint32_t idx) {
  Voice &v = voices_[idx];
  v.currentAddr = static_cast<uint32_t>(v.startAddr & ~1u) * 8; // blocks are 16-byte aligned
  v.pitchCounter = 0;
  v.prevSample1 = 0;
  v.prevSample2 = 0;
  v.decodedIndex = ADPCM_SAMPLES_PER_BLOCK; // force decode on first access
  v.hasBlock = false;
  v.blockFlags = 0;
  v.firstBlock = true;
  v.ignoreLoopAddress = false;
  std::fill(std::begin(v.decodedSamples), std::end(v.decodedSamples), int16_t{0});
  std::fill(std::begin(v.previousTail), std::end(v.previousTail), int16_t{0});
  v.adsrPhase = AdsrPhase::Attack;
  v.adsrVolume = 0;
  v.adsrCounter = 0;
  v.keyOn = false;
  v.endFlag = false;
  v.noiseMode = (noiseOn_ >> idx) & 1;
  v.pitchMod = (idx > 0) && ((pitchModOn_ >> idx) & 1);

  endxFlags_ &= ~(1 << idx);
}

void SPU::keyOffVoice(uint32_t idx) {
  Voice &v = voices_[idx];
  // Already releasing or silent: a key-off changes nothing (psx-spx; a
  // release restarted here would reset its rate counter).
  if (v.adsrPhase == AdsrPhase::Off || v.adsrPhase == AdsrPhase::Release)
    return;
  v.adsrPhase = AdsrPhase::Release;
  v.adsrCounter = 0;
  v.keyOff = false;
}

// ADPCM Decoding
//
// Block layout and the decode formula are documented in psx-spx
// (PS1Recomp-workspace/psx-spx.github.io/docs/):
//   soundprocessingunitspu.md:116-125  16-byte block: shift/filter, flags,
//                                       14 bytes of 2-nibbles-per-byte data
//   soundprocessingunitspu.md:119      "Shift/Filter (reportedly same as for
//                                       CD-XA)"
//   cdromformat.md:827-838             decode_28_nibbles(): shift = 12 -
//                                       header_shift, t = signed4bit(nibble),
//                                       s = (t<<shift) + (old*f0+older*f1+32)
//                                       /64, clamped to -8000h..+7FFFh
//   cdromformat.md:843-844,846-847     pos/neg coefficient tables; SPU-ADPCM
//                                       uses all 5 filters (0..4), XA only 4
//
// Cross-checked against the semantic reference runtime
// (CrashBandicoot-Launcher/RecompOne.Runtime/Hardware/Spu.cs:483-538,
// DecodeBlock/DecodeSample).

namespace {

// Decode the 14 compressed data bytes of one SPU-ADPCM block into 28 PCM
// samples, updating the running prediction state (prevSample1/2 = the two
// most recently decoded samples, "old"/"older" in the psx-spx pseudocode).
void decodeAdpcmBlockData(const uint8_t *dataBytes14, uint8_t shiftRaw,
                          int32_t f0, int32_t f1, int16_t &prevSample1,
                          int16_t &prevSample2,
                          int16_t out[ADPCM_SAMPLES_PER_BLOCK]) {
  // cdromformat.md:780,788 -- reserved shift values 13..15 act as shift=9.
  uint8_t clampedShiftRaw = (shiftRaw > 12) ? 9 : shiftRaw;
  int32_t shift = 12 - clampedShiftRaw;

  for (int i = 0; i < 14; i++) {
    uint8_t dataByte = dataBytes14[i];
    for (int nibble = 0; nibble < 2; nibble++) {
      // Sign-extend the 4-bit nibble (cdromformat.md:834, signed4bit()):
      // values 8..15 represent -8..-1. Casting a 0..15 value straight to
      // int8_t and *then* shifting does not sign-extend, because the shift
      // operand is promoted to `int` first -- the shift must place the
      // nibble's top bit at bit 7 of an 8-bit value before the cast.
      uint8_t raw = (dataByte >> (nibble * 4)) & 0x0F;
      int32_t t = (raw < 8) ? static_cast<int32_t>(raw)
                            : static_cast<int32_t>(raw) - 16;

      int32_t sample = (t << shift);
      sample += (prevSample1 * f0 + prevSample2 * f1 + 32) / 64;
      sample = std::clamp(sample, -32768, 32767);

      prevSample2 = prevSample1;
      prevSample1 = static_cast<int16_t>(sample);
      out[i * 2 + nibble] = static_cast<int16_t>(sample);
    }
  }
}

} // namespace

void SPU::advanceAdpcmBlock(Voice &v) {
  // The block just played ends here: step past it, or, if it carries Loop
  // End, set ENDX and jump to the repeat address (Code 1, End+Mute, also
  // silences the voice; Code 3, End+Repeat, keeps it going). psx-spx
  // soundprocessingunitspu.md:128-141; SwanStation applies the flags when the
  // block's last sample is passed, so the whole final block is heard.
  if (v.hasBlock) {
    v.hasBlock = false;
    v.firstBlock = false;
    v.currentAddr = (v.currentAddr + ADPCM_BLOCK_SIZE) % SOUND_RAM_SIZE;
    if (v.blockFlags & 0x01) {
      v.endFlag = true;
      v.loopFlag = true;
      endxFlags_ |= (1u << (&v - voices_));
      v.currentAddr = static_cast<uint32_t>(v.repeatAddr & ~1u) * 8 % SOUND_RAM_SIZE;
      if (!(v.blockFlags & 0x02)) {
        v.adsrPhase = AdsrPhase::Off;
        v.adsrVolume = 0;
        v.currentVolume = 0;
      }
    }
  }

  // Read the next block.
  const uint8_t header = soundRam_[v.currentAddr];
  const uint8_t flags = soundRam_[(v.currentAddr + 1) % SOUND_RAM_SIZE];
  const uint8_t shift = header & 0x0F;
  uint8_t filter = (header >> 4) & 0x07;
  if (filter > 4)
    filter = 4;
  uint8_t dataBytes[14];
  for (int i = 0; i < 14; i++)
    dataBytes[i] = soundRam_[(v.currentAddr + 2 + i) % SOUND_RAM_SIZE];

  v.previousTail[0] = v.decodedSamples[ADPCM_SAMPLES_PER_BLOCK - 3];
  v.previousTail[1] = v.decodedSamples[ADPCM_SAMPLES_PER_BLOCK - 2];
  v.previousTail[2] = v.decodedSamples[ADPCM_SAMPLES_PER_BLOCK - 1];
  decodeAdpcmBlockData(dataBytes, shift, ADPCM_FILTER_POS[filter], ADPCM_FILTER_NEG[filter],
                       v.prevSample1, v.prevSample2, v.decodedSamples);
  v.decodedIndex = 0;
  v.hasBlock = true;
  v.blockFlags = flags;

  // IRQ9 when the block read touches the IRQ address (the block's first or
  // second 8-byte half).
  const uint32_t irqByteAddr = static_cast<uint32_t>(irqAddr_) * 8;
  if ((spuCtrl_ & (1 << 6)) &&
      (v.currentAddr == irqByteAddr || (v.currentAddr + 8) % SOUND_RAM_SIZE == irqByteAddr)) {
    irqPending_ = true;
    spuStat_ |= 0x40; // IRQ9 flag, until SPUCNT bit 6 is cleared
  }

  // Loop Start: the repeat address follows, unless the game set it while
  // the voice was playing.
  if ((flags & 0x04) && !v.ignoreLoopAddress)
    v.repeatAddr = static_cast<uint16_t>(v.currentAddr / 8);
}

int16_t SPU::decodeAdpcmSample(Voice &v) {
  if (v.decodedIndex >= ADPCM_SAMPLES_PER_BLOCK) {
    advanceAdpcmBlock(v);
  }
  return v.decodedSamples[v.decodedIndex];
}

std::array<int16_t, ADPCM_SAMPLES_PER_BLOCK>
SPU::decodeAdpcmBlockForTest(const uint8_t block[ADPCM_BLOCK_SIZE],
                             int16_t prevSample1, int16_t prevSample2) const {
  uint8_t header = block[0];
  uint8_t shift = header & 0x0F;
  uint8_t filter = (header >> 4) & 0x07;
  if (filter > 4)
    filter = 4;

  std::array<int16_t, ADPCM_SAMPLES_PER_BLOCK> out{};
  decodeAdpcmBlockData(block + 2, shift, ADPCM_FILTER_POS[filter],
                       ADPCM_FILTER_NEG[filter], prevSample1, prevSample2,
                       out.data());
  return out;
}

SPU::VoiceDebugState SPU::debugVoiceState(uint32_t voiceIdx) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Voice &v = voices_[voiceIdx];
  // The next block to be read, as before blocks took effect at their end.
  const uint32_t next = !v.hasBlock ? v.currentAddr
                        : (v.blockFlags & 0x01)
                            ? static_cast<uint32_t>(v.repeatAddr) * 8 % SOUND_RAM_SIZE
                            : (v.currentAddr + ADPCM_BLOCK_SIZE) % SOUND_RAM_SIZE;
  return VoiceDebugState{next, v.repeatAddr, v.loopFlag, v.endFlag, v.adsrPhase};
}

// ENVX projection
//
// Vagrant Story's sound driver frees a voice when its ENVX reads 0 and hands
// new notes the free voices first, else steals the quietest
// (Sound_UpdateVoiceEnvelopeStates 0x80015080, Sound_FindFreeVoice
// 0x80014D08). The mixer runs a buffer plus kReplayDelayNs behind the game,
// so its own level is tens of milliseconds old: voices that had finished
// still read busy, and the driver stole sounding voices about twice as often
// as on DuckStation (tools/sfx_compare.py). The projection copies the voice,
// replays the queued writes at their stamps and walks the envelope and the
// sample's block flags (End+Mute ends a note) to the present; no samples are
// decoded and pitch modulation is ignored.

namespace {
// The block flags of a projected voice, as advanceAdpcmBlock handles them.
void walkBlock(Voice &v, const uint8_t *ram) {
  if (v.hasBlock) {
    v.hasBlock = false;
    v.firstBlock = false;
    v.currentAddr = (v.currentAddr + ADPCM_BLOCK_SIZE) % SOUND_RAM_SIZE;
    if (v.blockFlags & 0x01) {
      v.currentAddr = static_cast<uint32_t>(v.repeatAddr & ~1u) * 8 % SOUND_RAM_SIZE;
      if (!(v.blockFlags & 0x02)) {
        v.adsrPhase = AdsrPhase::Off;
        v.adsrVolume = 0;
      }
    }
  }
  v.blockFlags = ram[(v.currentAddr + 1) % SOUND_RAM_SIZE];
  v.hasBlock = true;
  v.decodedIndex = 0;
  if ((v.blockFlags & 0x04) && !v.ignoreLoopAddress)
    v.repeatAddr = static_cast<uint16_t>(v.currentAddr / 8);
}
} // namespace

uint16_t SPU::projectedEnvelope(uint32_t idx) const {
  const Voice &live = voices_[idx];
  if (!realtime_ || lastMixTimeNs_ == 0)
    return live.currentVolume;
  const int64_t base = lastMixTimeNs_; // the time the mixer's state stands at
  const int64_t ahead = steadyNowNs() - base;
  // The mixer has stopped (a lost audio device): nothing to project to.
  if (ahead > 200'000'000)
    return live.currentVolume;
  const uint32_t bit = 1u << idx;
  // A silent voice stays silent unless a key-on for it is queued.
  if (live.adsrPhase == AdsrPhase::Off && !(keyOnPendingMask_ & bit))
    return 0;
  // Normally the replay delay plus a buffer or two (~1500-3000 samples).
  const int64_t total = std::clamp<int64_t>(ahead * SAMPLE_RATE / 1'000'000'000, 0, 4096);
  Voice v = live;
  // A key-off this soon after the key-on waits, as applyRegister holds it.
  int64_t keyOnAt = lastKeyOnClock_[idx] ? static_cast<int64_t>(lastKeyOnClock_[idx]) -
                                               static_cast<int64_t>(sampleClock_) - 1
                                         : -(int64_t{1} << 40);
  int64_t keyOffAt = (deferredKeyOffMask_ & bit)
                         ? static_cast<int64_t>(keyOffDueClock_[idx]) -
                               static_cast<int64_t>(sampleClock_)
                         : -1;
  int64_t s = 0;
  auto release = [&v] {
    if (v.adsrPhase != AdsrPhase::Off && v.adsrPhase != AdsrPhase::Release) {
      v.adsrPhase = AdsrPhase::Release;
      v.adsrCounter = 0;
    }
  };
  auto apply = [&](const PendingWrite &w) {
    if (w.offset < 0x180) {
      if (w.offset / 0x10 != idx)
        return;
      switch (w.offset % 0x10) {
      case 0x04: v.pitch = w.value; break;
      case 0x06: v.startAddr = w.value; break;
      case 0x08: v.adsrLo = w.value; break;
      case 0x0A: v.adsrHi = w.value; break;
      case 0x0C: v.adsrVolume = std::clamp<int32_t>(static_cast<int16_t>(w.value), 0, 0x7FFF); break;
      case 0x0E:
        v.repeatAddr = w.value;
        if (v.adsrPhase != AdsrPhase::Off && !v.firstBlock)
          v.ignoreLoopAddress = true;
        break;
      }
      return;
    }
    const uint32_t bits = (w.offset == 0x188 || w.offset == 0x18C)
                              ? w.value
                              : static_cast<uint32_t>(w.value) << 16;
    if (!(bits & bit))
      return;
    if (w.offset == 0x188 || w.offset == 0x18A) {
      keyOnAt = s;
      keyOffAt = -1;
      v.currentAddr = static_cast<uint32_t>(v.startAddr & ~1u) * 8;
      v.pitchCounter = 0;
      v.decodedIndex = ADPCM_SAMPLES_PER_BLOCK;
      v.hasBlock = false;
      v.firstBlock = true;
      v.ignoreLoopAddress = false;
      v.adsrPhase = AdsrPhase::Attack;
      v.adsrVolume = 0;
      v.adsrCounter = 0;
    } else if (w.offset == 0x18C || w.offset == 0x18E) {
      if (s - keyOnAt < static_cast<int64_t>(minNoteSamples_))
        keyOffAt = keyOnAt + static_cast<int64_t>(minNoteSamples_);
      else
        release();
    }
  };
  size_t w = 0;
  auto writeAt = [&](const PendingWrite &pw) {
    return std::max<int64_t>(0, (pw.timeNs - base) * SAMPLE_RATE / 1'000'000'000);
  };
  for (; s < total; ++s) {
    while (w < pending_.size() && writeAt(pending_[w]) <= s)
      apply(pending_[w++]);
    if (keyOffAt >= 0 && s >= keyOffAt) {
      keyOffAt = -1;
      release();
    }
    if (v.adsrPhase == AdsrPhase::Off)
      continue;
    v.pitchCounter += std::min<uint32_t>(v.pitch, 0x4000);
    while (v.pitchCounter >= 0x1000) {
      v.pitchCounter -= 0x1000;
      if (++v.decodedIndex >= ADPCM_SAMPLES_PER_BLOCK)
        walkBlock(v, soundRam_);
    }
    if (v.decodedIndex >= ADPCM_SAMPLES_PER_BLOCK)
      walkBlock(v, soundRam_);
    if (v.adsrPhase != AdsrPhase::Off)
      tickAdsr(v);
  }
  while (w < pending_.size()) // made since `total` was taken
    apply(pending_[w++]);
  return v.adsrPhase == AdsrPhase::Off ? 0 : static_cast<uint16_t>(v.adsrVolume);
}

// ADSR

void SPU::envelopeTick(int32_t &level, uint32_t &counter, int shift, int step,
                       bool exponential, bool decrease, bool negative) {
  // psx-spx "SPU Envelope Operation": step +7..+4 (or -8..-5 decreasing),
  // scaled up for fast shifts; slow shifts instead advance a counter that
  // applies the step once it overflows 8000h. Exponential increase slows to
  // a quarter above 6000h; exponential decrease scales the step by the level.
  // A sweep with the negative phase steps the other way. In exponential
  // decrease psx-spx says both that the phase has no effect and (its
  // pseudocode) that a positive level snaps to 0; this follows the first.
  const bool fade = exponential && decrease;
  if (fade)
    negative = false;
  int32_t delta = 7 - step;
  if (decrease != negative)
    delta = ~delta; // +7,+6,+5,+4 -> -8,-7,-6,-5
  delta *= 1 << std::max(0, 11 - shift);
  uint32_t inc = 0x8000u >> std::max(0, shift - 11);
  if (exponential && !decrease && level > 0x6000) {
    if (shift < 10) {
      delta >>= 2;
    } else if (shift >= 11) {
      inc >>= 2;
    } else {
      delta >>= 1;
      inc >>= 1;
    }
  } else if (fade) {
    delta = level < 0 ? -((delta * -level) >> 15) : (delta * level) >> 15;
  }
  if ((step | (shift << 2)) != 0x7F)
    inc = std::max<uint32_t>(inc, 1);
  counter += inc;
  if (counter < 0x8000)
    return;
  counter = 0;
  const bool below = negative || (fade && level < 0); // falls to 0 from below
  level += delta;
  if (!decrease)
    level = std::clamp(level, -0x8000, 0x7FFF);
  else
    level = below ? std::clamp(level, -0x8000, 0) : std::max(level, 0);
}

int32_t SPU::volumeTick(uint16_t reg, int32_t &level, uint32_t &counter) {
  if (!(reg & 0x8000))
    return static_cast<int16_t>(reg << 1); // fixed: bits 0-14 = volume/2
  const bool exponential = reg & 0x4000, decrease = reg & 0x2000, negative = reg & 0x1000;
  envelopeTick(level, counter, (reg >> 2) & 0x1F, reg & 3, exponential, decrease, negative);
  return level;
}

namespace {

// The SPU's interpolation table: 512 hardware constants, as listed in psx-spx
// ("SPU Pitch Counter", https://psx-spx.consoledev.net/soundprocessingunitspu/).
// Each set of four taps sums to 7F7Fh..7F81h.
constexpr int16_t kGauss[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1,
    0, 0, 0, 0, 0, 0, 0, 1,
    1, 1, 1, 2, 2, 2, 3, 3,
    3, 4, 4, 5, 5, 6, 7, 7,
    8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24,
    25, 27, 28, 30, 32, 33, 35, 37,
    39, 41, 44, 46, 48, 51, 53, 56,
    58, 61, 64, 67, 70, 73, 77, 80,
    84, 87, 91, 95, 99, 103, 107, 111,
    116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199,
    205, 212, 219, 227, 234, 242, 250, 257,
    266, 274, 283, 291, 300, 309, 319, 328,
    338, 348, 358, 369, 379, 390, 401, 412,
    424, 436, 448, 460, 473, 485, 498, 512,
    525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761,
    779, 797, 816, 835, 854, 874, 894, 914,
    935, 956, 977, 999, 1020, 1043, 1066, 1089,
    1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
    1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508,
    1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031,
    2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
    2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668,
    2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
    3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427,
    3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315,
    4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
    4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332,
    5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
    5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475,
    6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735,
    7817, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
    8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097,
    9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
    9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542,
    10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045,
    12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577,
    13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104,
    15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592,
    16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001,
    18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295,
    19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439,
    20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399,
    21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148,
    22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662,
    22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927,
    22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

} // namespace

int32_t SPU::gaussianInterpolate(uint8_t i, int16_t oldest, int16_t older, int16_t old,
                                 int16_t newest) {
  int32_t out = (kGauss[0x0FF - i] * oldest) >> 15;
  out += (kGauss[0x1FF - i] * older) >> 15;
  out += (kGauss[0x100 + i] * old) >> 15;
  out += (kGauss[0x000 + i] * newest) >> 15;
  return out;
}

void SPU::tickAdsr(Voice &v) {
  // Register fields (psx-spx 1F801C08h/0Ah):
  //   adsrLo: 15 attack exponential, 14-10 attack shift, 9-8 attack step,
  //           7-4 decay shift, 3-0 sustain level ((N+1)*800h)
  //   adsrHi: 15 sustain exponential, 14 sustain decrease, 12-8 sustain
  //           shift, 7-6 sustain step, 5 release exponential, 4-0 release shift
  // Decay is always exponential and decreasing with step -8; release
  // decreases with step -8.
  switch (v.adsrPhase) {
  case AdsrPhase::Attack:
    envelopeTick(v.adsrVolume, v.adsrCounter, (v.adsrLo >> 10) & 0x1F, (v.adsrLo >> 8) & 3,
                 (v.adsrLo >> 15) & 1, false);
    if (v.adsrVolume >= 0x7FFF) {
      v.adsrPhase = AdsrPhase::Decay;
      v.adsrCounter = 0;
    }
    break;
  case AdsrPhase::Decay: {
    // Decay ends once level/800h is at or below the sustain level (so level
    // 15 never decays); the level is not snapped to the boundary.
    const int32_t sustainLevel = v.adsrLo & 0x0F;
    if ((v.adsrVolume >> 11) > sustainLevel)
      envelopeTick(v.adsrVolume, v.adsrCounter, (v.adsrLo >> 4) & 0x0F, 0, true, true);
    if ((v.adsrVolume >> 11) <= sustainLevel) {
      v.adsrPhase = AdsrPhase::Sustain;
      v.adsrCounter = 0;
    }
    break;
  }
  case AdsrPhase::Sustain:
    envelopeTick(v.adsrVolume, v.adsrCounter, (v.adsrHi >> 8) & 0x1F, (v.adsrHi >> 6) & 3,
                 (v.adsrHi >> 15) & 1, (v.adsrHi >> 14) & 1);
    break;
  case AdsrPhase::Release:
    if ((v.adsrHi & 0x1F) == 0x1F) // the slowest rate never steps (psx-spx)
      break;
    envelopeTick(v.adsrVolume, v.adsrCounter, v.adsrHi & 0x1F, 0, (v.adsrHi >> 5) & 1, true);
    if (v.adsrVolume <= 0)
      v.adsrPhase = AdsrPhase::Off;
    break;
  case AdsrPhase::Off:
    v.adsrVolume = 0;
    break;
  }
  v.currentVolume = static_cast<uint16_t>(v.adsrVolume);
}

// Reverb
//
// psx-spx "SPU Reverb Formula": a stereo reverberator over a ring buffer in
// sound RAM (ESA*8 .. 7FFFFh), run at 22050 Hz. Register addresses are in
// 8-byte units relative to the current buffer address; volumes are signed
// 16-bit, products are divided by 8000h, and values written to RAM saturate.
// Input and output are resampled with the documented 39-tap FIR.

namespace {

constexpr int16_t kReverbFir[39] = {
    -0x0001, 0, 0x0002, 0, -0x000A, 0, 0x0023, 0, -0x0067, 0, 0x010A, 0, -0x0268, 0,
    0x0534, 0, -0x0B90, 0, 0x2806, 0x4000, 0x2806, 0, -0x0B90, 0, 0x0534, 0, -0x0268,
    0, 0x010A, 0, -0x0067, 0, 0x0023, 0, -0x000A, 0, 0x0002, 0, -0x0001,
};

// The reverb register file (1F801DC0h + 2*index).
enum ReverbReg {
  dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL,
  vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2,
  dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4,
  dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN,
};

int32_t sat16(int32_t v) { return std::clamp(v, -32768, 32767); }
int32_t mul(int32_t a, int32_t vol) { return (a * vol) >> 15; }

int32_t firAt(const int16_t ring[64], uint32_t newest) {
  int32_t acc = 0;
  for (int k = 0; k < 39; ++k)
    acc += kReverbFir[k] * ring[(newest - k) & 63];
  return acc >> 15;
}

} // namespace

int16_t SPU::reverbRead(uint32_t rel, int32_t extraBytes) const {
  const uint32_t base = static_cast<uint32_t>(reverb_.workAreaStart) * 8;
  const uint32_t size = SOUND_RAM_SIZE - base;
  if (size == 0)
    return 0;
  const int64_t off = static_cast<int64_t>(reverbBufferAddr_) - base + rel + extraBytes;
  const uint32_t addr = base + static_cast<uint32_t>(((off % size) + size) % size);
  return static_cast<int16_t>(soundRam_[addr & ~1u] | (soundRam_[(addr & ~1u) + 1] << 8));
}

void SPU::reverbWrite(uint32_t rel, int32_t value) {
  if (!(spuCtrl_ & 0x80)) // SPUCNT bit 7: reverb master enable (buffer writes)
    return;
  const uint32_t base = static_cast<uint32_t>(reverb_.workAreaStart) * 8;
  const uint32_t size = SOUND_RAM_SIZE - base;
  if (size == 0)
    return;
  const int64_t off = static_cast<int64_t>(reverbBufferAddr_) - base + rel;
  const uint32_t addr = (base + static_cast<uint32_t>(((off % size) + size) % size)) & ~1u;
  const int16_t v = static_cast<int16_t>(sat16(value));
  soundRam_[addr] = static_cast<uint8_t>(v & 0xFF);
  soundRam_[addr + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

void SPU::reverbTick(int32_t inL, int32_t inR, int32_t &outL, int32_t &outR) {
  const uint32_t pos = reverbRingPos_ = (reverbRingPos_ + 1) & 63;
  reverbInL_[pos] = static_cast<int16_t>(sat16(inL));
  reverbInR_[pos] = static_cast<int16_t>(sat16(inR));

  reverbOddTick_ = !reverbOddTick_;
  int32_t wetL = 0, wetR = 0; // this tick's 22.05 kHz result, or 0 between them
  if (reverbOddTick_) {
    const uint16_t *r = reverb_.regs;
    auto V = [r](int i) { return static_cast<int32_t>(static_cast<int16_t>(r[i])); };
    auto M = [r](int i) { return static_cast<uint32_t>(r[i]) * 8; };

    const int32_t Lin = mul(firAt(reverbInL_, pos), V(vLIN));
    const int32_t Rin = mul(firAt(reverbInR_, pos), V(vRIN));

    // Same side and different side reflections.
    auto reflect = [&](int dst, int32_t in, int src) {
      const int32_t prev = reverbRead(M(dst), -2);
      reverbWrite(M(dst), mul(in + mul(reverbRead(M(src)), V(vWALL)) - prev, V(vIIR)) + prev);
    };
    reflect(mLSAME, Lin, dLSAME);
    reflect(mRSAME, Rin, dRSAME);
    reflect(mLDIFF, Lin, dRDIFF);
    reflect(mRDIFF, Rin, dLDIFF);

    // Early echo: four combs.
    int32_t Lout = mul(reverbRead(M(mLCOMB1)), V(vCOMB1)) + mul(reverbRead(M(mLCOMB2)), V(vCOMB2)) +
                   mul(reverbRead(M(mLCOMB3)), V(vCOMB3)) + mul(reverbRead(M(mLCOMB4)), V(vCOMB4));
    int32_t Rout = mul(reverbRead(M(mRCOMB1)), V(vCOMB1)) + mul(reverbRead(M(mRCOMB2)), V(vCOMB2)) +
                   mul(reverbRead(M(mRCOMB3)), V(vCOMB3)) + mul(reverbRead(M(mRCOMB4)), V(vCOMB4));

    // Late reverb: two all-pass filters.
    auto apf = [&](int32_t x, int m, int d, int vol) {
      const int32_t delayed = reverbRead(M(m) - M(d));
      x = sat16(x - mul(delayed, V(vol)));
      reverbWrite(M(m), x);
      return sat16(mul(x, V(vol)) + delayed);
    };
    Lout = apf(apf(Lout, mLAPF1, dAPF1, vAPF1), mLAPF2, dAPF2, vAPF2);
    Rout = apf(apf(Rout, mRAPF1, dAPF1, vAPF1), mRAPF2, dAPF2, vAPF2);

    wetL = Lout;
    wetR = Rout;

    const uint32_t base = static_cast<uint32_t>(reverb_.workAreaStart) * 8;
    reverbBufferAddr_ = std::max(base, (reverbBufferAddr_ + 2) & 0x7FFFE);
  }

  // Upsample: zero-stuffed history through the same FIR, doubled for the
  // zeros.
  reverbOutHistL_[pos] = static_cast<int16_t>(sat16(wetL));
  reverbOutHistR_[pos] = static_cast<int16_t>(sat16(wetR));
  outL = sat16(firAt(reverbOutHistL_, pos) * 2);
  outR = sat16(firAt(reverbOutHistR_, pos) * 2);
}

// Noise Generator

void SPU::tickNoiseGenerator() {
  // psx-spx "Noise Generator": SPUCNT bits 9-8 are the step (4..7), bits
  // 13-10 the shift (frequency); noiseStep_ holds SPUCNT bits 13-8. The
  // output is the whole 16-bit register, signed.
  const int32_t step = 4 + (noiseStep_ & 3);
  const int32_t shift = (noiseStep_ >> 2) & 0xF;
  noiseTimer_ -= step;
  if (noiseTimer_ >= 0)
    return;
  const uint32_t level = static_cast<uint16_t>(noiseLevel_);
  const uint32_t parity =
      ((level >> 15) ^ (level >> 12) ^ (level >> 11) ^ (level >> 10) ^ 1) & 1;
  noiseLevel_ = static_cast<int16_t>(static_cast<uint16_t>((level << 1) | parity));
  noiseTimer_ += 0x20000 >> shift;
  if (noiseTimer_ < 0)
    noiseTimer_ += 0x20000 >> shift;
}

// Per-Voice Processing

int16_t SPU::processVoice(uint32_t voiceIdx, int32_t &outL, int32_t &outR,
                          int16_t prevVoiceOutput) {
  Voice &v = voices_[voiceIdx];

  // A silent voice still walks its sample while IRQ9 is enabled, so it can
  // reach the IRQ address (SwanStation; VS streams cutscene voices on it).
  if (v.adsrPhase == AdsrPhase::Off && !(spuCtrl_ & (1 << 6))) {
    return 0;
  }

  // Get sample
  // The sample walk runs in noise mode too (psx-spx): its block flags still
  // end the note and set ENDX.
  int16_t sample;
  {
    // Pitch modulation
    uint16_t pitch = v.pitch;
    if (v.pitchMod && voiceIdx > 0) {
      int32_t factor = prevVoiceOutput + 0x8000;
      // The pitch counts as signed here ("hardware glitch on VxPitch>7FFFh").
      pitch = static_cast<uint16_t>((static_cast<int16_t>(pitch) * factor) >> 15);
    }
    if (pitch > 0x3FFF)
      pitch = 0x4000; // "IF Step>3FFFh then Step=4000h"

    // Advance pitch counter
    v.pitchCounter += pitch;

    // Number of samples to advance
    while (v.pitchCounter >= 0x1000) {
      v.pitchCounter -= 0x1000;
      v.decodedIndex++;
      if (v.decodedIndex >= ADPCM_SAMPLES_PER_BLOCK) {
        advanceAdpcmBlock(v);
      }
    }

    // A fresh key-on with a pitch below 1000h hasn't crossed a sample yet.
    if (v.decodedIndex >= ADPCM_SAMPLES_PER_BLOCK)
      advanceAdpcmBlock(v);
    // Gaussian interpolation over the four most recent samples.
    auto at = [&v](int back) -> int16_t {
      const int k = static_cast<int>(v.decodedIndex) - back;
      return k >= 0 ? v.decodedSamples[k] : v.previousTail[3 + k];
    };
    sample = v.noiseMode
                 ? static_cast<int16_t>(noiseLevel_)
                 : static_cast<int16_t>(std::clamp(
                       gaussianInterpolate(static_cast<uint8_t>(v.pitchCounter >> 4), at(3), at(2),
                                           at(1), at(0)),
                       -32768, 32767));
  }

  // Apply ADSR envelope
  tickAdsr(v);
  int32_t envelopedSample = (static_cast<int32_t>(sample) * v.adsrVolume) >> 15;

  // Apply per-voice volume
  const int32_t volL = volumeTick(static_cast<uint16_t>(v.volumeLeft), v.sweepLeft,
                                  v.sweepCounterLeft);
  const int32_t volR = volumeTick(static_cast<uint16_t>(v.volumeRight), v.sweepRight,
                                  v.sweepCounterRight);
  int32_t left = (envelopedSample * volL) >> 15;
  int32_t right = (envelopedSample * volR) >> 15;

  outL += left;
  outR += right;
  return static_cast<int16_t>(envelopedSample);
}

// Main Sample Generation


void SPU::generateSamples(int16_t *outputBuffer, uint32_t numSamples) {
  ps1::prof::Scope prof_(ps1::prof::Spu);
  std::lock_guard<std::mutex> lock(mutex_);

  // Replay the queued register writes in order. In real-time mode each one
  // lands at its share of the wall time since the last mix, so key-ons keep
  // their spacing; the whole buffer plays one mix period (plus
  // kReplayDelayNs) later than the writes were stamped. The delay leaves room
  // for a sound-driver tick that runs a little after it was due (writes are
  // stamped with the due time, see setWriteTime): without it, a mix that
  // fell in between put the tick's notes at the start of the next buffer,
  // on top of the following tick's.
  const int64_t now = steadyNowNs() - (realtime_ ? kReplayDelayNs : 0);
  const int64_t windowStart = lastMixTimeNs_ ? lastMixTimeNs_ : now;
  const int64_t window = std::max<int64_t>(1, now - windowStart);
  lastMixTimeNs_ = now;
  s_maxPending = std::max<uint32_t>(s_maxPending, static_cast<uint32_t>(pending_.size()));
  size_t nextWrite = 0;
  if (numSamples == 0) { // nothing to place the writes in: apply them all
    applyPending(pending_.size());
  }
  // The writes due by `now` (in queue order: a later write never goes first).
  size_t dueWrites = pending_.size();
  if (realtime_) {
    dueWrites = 0;
    while (dueWrites < pending_.size() && pending_[dueWrites].timeNs <= now)
      ++dueWrites;
  }
  auto writeSample = [&](const PendingWrite &w) -> uint32_t {
    if (!realtime_ || numSamples == 0)
      return 0;
    const int64_t at = std::clamp<int64_t>(w.timeNs - windowStart, 0, window);
    return static_cast<uint32_t>(std::min<int64_t>(at * numSamples / window, numSamples - 1));
  };
  auto refreshVoiceFlags = [this] {
    for (uint32_t i = 0; i < NUM_VOICES; i++) {
      voices_[i].noiseMode = (noiseOn_ >> i) & 1;
      voices_[i].pitchMod = (i > 0) && ((pitchModOn_ >> i) & 1);
    }
  };
  refreshVoiceFlags();

  for (uint32_t s = 0; s < numSamples; s++) {
    if (nextWrite < dueWrites && writeSample(pending_[nextWrite]) <= s) {
      while (nextWrite < dueWrites && writeSample(pending_[nextWrite]) <= s) {
        replayWrite(pending_[nextWrite]);
        ++nextWrite;
      }
      refreshVoiceFlags();
    }
    ++sampleClock_;
    if (deferredKeyOffMask_)
      for (uint32_t i = 0; i < NUM_VOICES; i++)
        if (((deferredKeyOffMask_ >> i) & 1) && sampleClock_ >= keyOffDueClock_[i]) {
          deferredKeyOffMask_ &= ~(1u << i);
          keyOffVoice(i);
        }
    int32_t mixL = 0, mixR = 0;
    int16_t prevOutput = 0;

    tickNoiseGenerator();

    // Mix all 24 voices
    int32_t revInL = 0, revInR = 0;
    for (uint32_t i = 0; i < NUM_VOICES; i++) {
      int32_t voiceL = 0, voiceR = 0;
      // Its output (after the envelope) modulates the next voice's pitch.
      prevOutput = processVoice(i, voiceL, voiceR, prevOutput);
      mixL += voiceL;
      mixR += voiceR;
      if ((reverbOn_ >> i) & 1) {
        revInL += voiceL;
        revInR += voiceR;
      }
    }

    // CD audio input (XA-ADPCM, CD-DA): consumed whether or not SPUCNT
    // bit 0 lets it through, as the drive keeps streaming; it joins the
    // mix times the CD input volume (0x1DB0/2), and the reverb input with
    // SPUCNT bit 2 (psx-spx "SPU Control and Status Register").
    {
      int32_t cdL = 0, cdR = 0;
      const size_t xaQueued = (xaBuffer_.size() - xaReadPos_) / 2;
      if (!xaPlaying_ && xaQueued > 0 &&
          (xaQueued >= kXaPrimeFrames || xaFramesSincePush_ >= kXaQuietFrames))
        xaPlaying_ = true;
      if (xaPlaying_) {
        if (xaQueued > 0) {
          cdL += xaBuffer_[xaReadPos_];
          cdR += xaBuffer_[xaReadPos_ + 1];
          xaReadPos_ += 2;
          ++xaFramesPlayed_;
        } else {
          xaPlaying_ = false; // ran dry (an underrun, or the stream's end): re-prime
          ++xaUnderruns_;
        }
      }
      if (xaFramesSincePush_ < 0xFFFFFFFFu)
        ++xaFramesSincePush_;
      if (cdDaReadPos_ + 1 < cdDaBuffer_.size()) {
        cdL += cdDaBuffer_[cdDaReadPos_];
        cdR += cdDaBuffer_[cdDaReadPos_ + 1];
        cdDaReadPos_ += 2;
      }
      if (spuCtrl_ & 0x01) {
        cdL = std::clamp(cdL, -32768, 32767) * cdVolL_ >> 15;
        cdR = std::clamp(cdR, -32768, 32767) * cdVolR_ >> 15;
        mixL += cdL;
        mixR += cdR;
        if (spuCtrl_ & 0x04) {
          revInL += cdL;
          revInR += cdR;
        }
      }
    }

    // Reverb: its output (times EVOL) joins the mix before the main volume.
    {
      int32_t wetL = 0, wetR = 0;
      reverbTick(revInL, revInR, wetL, wetR);
      mixL += mul(wetL, reverb_.volumeLeft);
      mixR += mul(wetR, reverb_.volumeRight);
    }

    // Apply master volume
    mixL = (mixL * volumeTick(static_cast<uint16_t>(mainVolL_), mainSweepL_,
                              mainSweepCounterL_)) >> 15;
    mixR = (mixR * volumeTick(static_cast<uint16_t>(mainVolR_), mainSweepR_,
                              mainSweepCounterR_)) >> 15;

    // Clamp to 16-bit
    outputBuffer[s * 2] = static_cast<int16_t>(std::clamp(mixL, -32768, 32767));
    outputBuffer[s * 2 + 1] =
        static_cast<int16_t>(std::clamp(mixR, -32768, 32767));
  }

  // The loop has replayed every due write (each lands at or before the
  // last sample); later ones wait for the next mix.
  pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(nextWrite));

  // Clean up consumed XA/CD-DA buffers
  if (xaReadPos_ > 0 && xaReadPos_ <= xaBuffer_.size()) {
    xaBuffer_.erase(xaBuffer_.begin(), xaBuffer_.begin() + xaReadPos_);
    xaReadPos_ = 0;
  }
  if (cdDaReadPos_ > 0 && cdDaReadPos_ <= cdDaBuffer_.size()) {
    cdDaBuffer_.erase(cdDaBuffer_.begin(), cdDaBuffer_.begin() + cdDaReadPos_);
    cdDaReadPos_ = 0;
  }

  // `PS1_SPU_STATS=1`: once a second, what the mixer saw. Finds where a
  // silent game breaks: no sound RAM data, no key-ons, SPUCNT off or muted,
  // zero volumes, or voices that run but output nothing.
  static const bool stats = std::getenv("PS1_SPU_STATS") != nullptr;
  if (stats) {
    static uint32_t samples = 0;
    static int32_t peak = 0;
    for (uint32_t s = 0; s < numSamples * 2; s++)
      peak = std::max<int32_t>(peak, std::abs(static_cast<int32_t>(outputBuffer[s])));
    samples += numSamples;
    if (samples >= 44100) {
      uint32_t active = 0;
      for (const auto &v : voices_)
        active += v.adsrPhase != AdsrPhase::Off;
      uint32_t nonzero = 0;
      for (uint32_t i = 0x1000; i < SOUND_RAM_SIZE; i += 16)
        nonzero += soundRam_[i] != 0 || soundRam_[i + 2] != 0;
      fmt::print(stderr,
                 "[spu-stats] peak={} active={} keyOnsSeen={} maxQueued={} keyOffAtBirth={} "
                 "SPUCNT=0x{:04X} mainVol={}/{} EVOL={}/{} ESA=0x{:04X} EON=0x{:06X} vIIR=0x{:04X} "
                 "xaQueued={} xaPlayed={} xaUnderruns={} xaDropped={} cdVol={}/{} "
                 "ramBlocksUsed={}\n",
                 peak, active, s_keyOnsForStats, s_maxPending, s_keyOffAtBirth,
                 spuCtrl_, mainVolL_, mainVolR_, reverb_.volumeLeft, reverb_.volumeRight,
                 reverb_.workAreaStart, reverbOn_, reverb_.regs[2],
                 (xaBuffer_.size() - xaReadPos_) / 2, xaFramesPlayed_, xaUnderruns_,
                 xaFramesDropped_, cdVolL_, cdVolR_, nonzero);
      samples = 0;
      s_keyOnsForStats = 0;
      s_maxPending = s_keyOffAtBirth = 0;
      peak = 0;
    }
  }
}

// Save states

template <class Ar> void SPU::stateIo(Ar &a) {
  for (auto &v : voices_)
    a.io(v);
  a.block(soundRam_, sizeof(soundRam_));
  a.io(spuCtrl_);
  a.io(spuStat_);
  a.io(mainVolL_);
  a.io(mainVolR_);
  a.io(mainSweepL_);
  a.io(mainSweepR_);
  a.io(mainSweepCounterL_);
  a.io(mainSweepCounterR_);
  a.io(irqAddr_);
  a.io(irqPending_);
  a.io(noiseOn_);
  a.io(pitchModOn_);
  a.io(reverbOn_);
  a.io(endxFlags_);
  a.io(transferAddr_);
  a.io(transferCtrl_);
  a.io(reverb_);
  a.io(noiseLevel_);
  a.io(noiseTimer_);
  a.io(noiseStep_);
  a.io(cdVolL_);
  a.io(cdVolR_);
  a.io(xaPlaying_);
  a.io(xaFramesSincePush_);
  a.io(xaBuffer_);
  a.io(cdDaBuffer_);
  a.io(xaReadPos_);
  a.io(cdDaReadPos_);
  a.io(pending_);
  a.io(voiceRegShadow_);
  a.io(sampleClock_);
  a.io(lastKeyOnClock_);
  a.io(deferredKeyOffMask_);
  a.io(keyOffDueClock_);
  a.io(keyOnPendingMask_);
  a.io(queuedCount_);
  a.io(queuedLatest_);
  a.io(reverbBufferAddr_);
  a.io(reverbOddTick_);
  a.io(reverbInL_);
  a.io(reverbInR_);
  a.io(reverbOutHistL_);
  a.io(reverbOutHistR_);
  a.io(reverbRingPos_);
}

void SPU::saveState(state::Writer &w) const {
  std::lock_guard<std::mutex> lock(mutex_);
  w.begin("SPU ");
  // The queued writes' times are this run's clock (re-stamped on load):
  // written as 0, so the same state always gives the same bytes.
  auto *self = const_cast<SPU *>(this);
  std::vector<int64_t> times;
  times.reserve(self->pending_.size());
  for (auto &pw : self->pending_) {
    times.push_back(pw.timeNs);
    pw.timeNs = 0;
  }
  self->stateIo(w);
  size_t i = 0;
  for (auto &pw : self->pending_)
    pw.timeNs = times[i++];
  w.end();
}

void SPU::loadState(state::Reader &r) {
  std::lock_guard<std::mutex> lock(mutex_);
  r.begin("SPU ");
  if (!r.ok())
    return;
  stateIo(r);
  r.end();
  if (!r.ok())
    return;
  // Sanitize what indexes tables, and re-stamp the queued writes: their
  // saved times belong to another run's clock.
  for (auto &v : voices_) {
    if (static_cast<uint8_t>(v.adsrPhase) > static_cast<uint8_t>(AdsrPhase::Off))
      v.adsrPhase = AdsrPhase::Off;
    v.currentAddr &= (SOUND_RAM_SIZE - 1);
    if (v.decodedIndex > ADPCM_SAMPLES_PER_BLOCK)
      v.decodedIndex = ADPCM_SAMPLES_PER_BLOCK;
  }
  reverbRingPos_ &= 63;
  const int64_t now = steadyNowNs();
  for (auto &pw : pending_)
    pw.timeNs = now;
  lastMixTimeNs_ = 0;
  xaReadPos_ = std::min<uint32_t>(xaReadPos_, static_cast<uint32_t>(xaBuffer_.size()));
  cdDaReadPos_ = std::min<uint32_t>(cdDaReadPos_, static_cast<uint32_t>(cdDaBuffer_.size()));
  spuStat_ = statusFor(spuCtrl_, spuStat_); // older states lack bits 6-9
  rebuildRegShadow();
}

} // namespace ps1::spu
