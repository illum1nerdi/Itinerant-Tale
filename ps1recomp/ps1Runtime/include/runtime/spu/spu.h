#pragma once

// ps1Runtime -- SPU (Sound Processing Unit)
// 24 voice channels, ADPCM decoding, ADSR envelopes, reverb, 512KB Sound RAM

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include "runtime/state_io.h"

namespace ps1::spu {

// Constants
static constexpr uint32_t NUM_VOICES = 24;
static constexpr uint32_t SOUND_RAM_SIZE = 512 * 1024; // 512KB
static constexpr uint32_t SAMPLE_RATE = 44100;
static constexpr uint32_t ADPCM_BLOCK_SIZE = 16; // bytes per ADPCM block
static constexpr uint32_t ADPCM_SAMPLES_PER_BLOCK =
    28; // samples decoded per block

// ADSR Phase
enum class AdsrPhase : uint8_t { Attack, Decay, Sustain, Release, Off };

// Voice State
struct Voice {
  // Registers (set via I/O writes)
  int16_t volumeLeft = 0;
  int16_t volumeRight = 0;
  uint16_t pitch = 0;     // 4.12 fixed-point (1.0 = 0x1000 = 44100 Hz)
  uint16_t startAddr = 0; // in 8-byte units in SPU RAM
  uint16_t adsrLo = 0;    // Attack/Decay rates
  uint16_t adsrHi = 0;    // Sustain level / Sustain/Release rates
  uint16_t currentVolume = 0;
  uint16_t repeatAddr = 0; // Loop address in 8-byte units

  // Internal state
  bool keyOn = false;
  bool keyOff = false;
  bool loopFlag = false;
  bool endFlag = false;

  AdsrPhase adsrPhase = AdsrPhase::Off;
  int32_t adsrVolume = 0; // 0..0x7FFF
  uint32_t adsrCounter = 0; // envelope rate counter (SPU::envelopeTick)
  // Volume sweep state (VOLL/VOLR with bit 15 set): the current level.
  int32_t sweepLeft = 0, sweepRight = 0;
  uint32_t sweepCounterLeft = 0, sweepCounterRight = 0;
  int32_t adsrTarget = 0;
  int32_t adsrRate = 0;

  // ADPCM decode state
  int16_t prevSample1 = 0;   // s(n-1)
  int16_t prevSample2 = 0;   // s(n-2)
  uint32_t currentAddr = 0;  // byte address in SPU RAM of the block playing
  // The block at currentAddr has been read (its samples are in
  // decodedSamples); its flags take effect when its last sample is passed.
  bool hasBlock = false;
  uint8_t blockFlags = 0;
  // Still in the first block after key-on: a repeat-address write here
  // doesn't stop loop-start flags from setting it (psx-spx; SwanStation).
  bool firstBlock = false;
  // The game wrote the repeat address while the voice played: loop-start
  // flags no longer overwrite it until the next key-on (VS steers its
  // streamed cutscene voices this way).
  bool ignoreLoopAddress = false;
  uint32_t pitchCounter = 0; // 4.12 fixed-point accumulator

  // Decoded sample buffer (28 samples from current ADPCM block)
  int16_t decodedSamples[ADPCM_SAMPLES_PER_BLOCK] = {};
  uint32_t decodedIndex = 0; // current position in decoded buffer
  // The previous block's last three samples, oldest first: the Gaussian
  // interpolation reads up to three samples back across a block boundary.
  int16_t previousTail[3] = {};

  // Noise mode
  bool noiseMode = false;

  // Pitch modulation (use output of voice N-1)
  bool pitchMod = false;
};

// Reverb Config
struct ReverbConfig {
  uint16_t regs[32] = {}; // 32 reverb working area registers
  uint16_t workAreaStart = 0;
  int16_t volumeLeft = 0;
  int16_t volumeRight = 0;
};

/// Stamp the game thread's SPU register writes with this steady-clock time
/// (ns) instead of the time they are made; 0 goes back to the current time.
/// Set around each sound-driver tick (a root-counter event handler) to the
/// time the tick was due: ticks often run two at a time, and stamped by
/// when they ran a note one tick long collapsed to nothing in the mixer.
void setWriteTime(int64_t ns);

// SPU Class
class SPU {
public:
  /// Spread queued register writes over each mixed buffer by the wall-clock
  /// time they were made (the host's audio callback). Off: every write since
  /// the last mix applies, in order, before the first sample.
  void setRealtimeScheduling(bool on);
  /// The shortest a note may sound before a key-off releases it, in samples
  /// (default: one tick of a 240 Hz sound driver). 0 releases at once.
  void setMinNoteSamples(uint32_t samples);

  /// One 44.1 kHz step of the SPU's envelope generator (ADSR phases and
  /// volume sweeps share it; psx-spx "SPU Envelope Operation"). `shift`
  /// 0..31 and `step` 0..3 are the register fields. `negative` is a sweep's
  /// phase bit: it runs towards -0x8000 instead of 0x7FFF.
  static void envelopeTick(int32_t &level, uint32_t &counter, int shift, int step,
                           bool exponential, bool decrease, bool negative = false);
  /// The volume a VOLL/VOLR/MVOLL/MVOLR register gives this sample: fixed
  /// mode (bit 15 clear) is bits 0-14 as volume/2; sweep mode runs the
  /// envelope from the current level.
  static int32_t volumeTick(uint16_t reg, int32_t &level, uint32_t &counter);
  /// The SPU's 4-tap Gaussian interpolation (psx-spx "Pitch Counter"):
  /// `i` is bits 4-11 of the pitch counter, the samples are oldest..newest.
  static int32_t gaussianInterpolate(uint8_t i, int16_t oldest, int16_t older, int16_t old,
                                     int16_t newest);

  SPU();
  ~SPU();

  void reset();

  // Register I/O -- called by Memory I/O routing
  void writeRegister(uint32_t addr, uint16_t val);
  uint16_t readRegister(uint32_t addr) const;

  /// Debug trace of the game's register accesses (`PS1_SPU_TRACE`): called on
  /// the game thread for every register write ('W') and for reads of the
  /// registers the hardware updates itself ('R': 0x0C, 0x0E, ENDX, SPUSTAT);
  /// and on the mixer thread when a key-on or key-off reaches the voices
  /// ('K': `sample` is the mixer's sample clock then). `offset` is relative
  /// to 1F801C00h.
  using AccessTrace = void (*)(char kind, uint32_t offset, uint16_t value, uint64_t sample);
  void setAccessTrace(AccessTrace fn) { trace_ = fn; }

  // Tick: generate samples for the audio callback
  // outputBuffer is interleaved stereo S16 (left, right, left, right...)
  void generateSamples(int16_t *outputBuffer, uint32_t numSamples);

  // Sound RAM access (for DMA ch4)
  uint8_t *soundRamPtr() { return soundRam_; }
  const uint8_t *soundRamPtr() const { return soundRam_; }
  void writeSoundRam(uint32_t addr, uint16_t val);
  uint16_t readSoundRam(uint32_t addr) const;

  // Load 512KB of Sound RAM from a save-state buffer.
  void loadSoundRam(const uint8_t *data);

  // Transfer (manual via registers)
  void setTransferAddr(uint16_t val);
  void writeTransferData(uint16_t val);
  /// DMA4 device -> RAM: the next halfword at the transfer address, which moves on
  uint16_t readTransferData();

  // XA-ADPCM input from the CD-ROM decoder: 44.1 kHz stereo, interleaved
  // L/R (`count` int16 values), already through the drive's volume matrix.
  // The drive delivers whole sectors in bursts (~53 ms of sound each at
  // 1/8 interleave), so the mixer starts on kXaPrimeFrames of backlog, or
  // on what it has once the stream goes quiet, and plays continuously from
  // there. A backlog beyond kXaTrimFrames (fast forward, or the drive
  // catching up in a burst) drops the oldest frames down to
  // kXaTargetFrames, so the audio doesn't stay late for the rest of the
  // stream. The steady state peaks just under the target (the prime level
  // plus one 1/8-interleave sector), with one audio callback of slack.
  void pushXaSamples(const int16_t *samples, uint32_t count);
  // Drop everything queued (the host changed speed: what's queued was
  // timed for the old one).
  void flushCdAudio();
  static constexpr uint32_t kXaPrimeFrames = 4096;     // ~93 ms
  static constexpr uint32_t kXaQuietFrames = 2048;     // no push for ~46 ms
  static constexpr uint32_t kXaSectorFrames = 2352;    // one 37.8 kHz stereo sector
  static constexpr uint32_t kXaTargetFrames = kXaPrimeFrames + kXaSectorFrames;
  static constexpr uint32_t kXaTrimFrames = kXaTargetFrames + 1024;
  // CD audio statistics: frames mixed from the XA queue, times it ran dry
  // (each stream's end counts once; more means underruns), frames dropped by
  // the trim or a flush.
  struct CdAudioStats {
    uint64_t framesPlayed, underruns, framesDropped;
    uint32_t queuedFrames;
  };
  CdAudioStats cdAudioStats() const;

  // CD-DA audio input
  void pushCdDaSamples(const int16_t *samples, uint32_t count);

  // IRQ
  bool hasIrq() const { return irqPending_; }
  void clearIrq() { irqPending_ = false; }

  /// Save-state section "SPU ": sound RAM, registers, voices, reverb, noise,
  /// the XA/CD-DA queues and the queued register writes (re-stamped with the
  /// load time). Takes the mixer mutex. Statistics, the host-timing settings
  /// and the trace hook are not saved.
  void saveState(state::Writer &w) const;
  void loadState(state::Reader &r);

  // Thread safety for audio callback
  std::mutex &getMutex() { return mutex_; }

  // Test-only hook (ps1Test/runtime/test_spu.cpp): decode a single 16-byte
  // SPU-ADPCM block in isolation, using the same algorithm as
  // advanceAdpcmBlock() (see spu.cpp for citations), so decoded PCM output
  // can be checked against hand-worked values without routing through
  // pitch/ADSR/mixing.
  std::array<int16_t, ADPCM_SAMPLES_PER_BLOCK>
  decodeAdpcmBlockForTest(const uint8_t block[ADPCM_BLOCK_SIZE],
                          int16_t prevSample1, int16_t prevSample2) const;

  // Test-only accessor (ps1Test/runtime/test_spu.cpp): a voice's ADPCM
  // playback/loop state. Needed because an End+Mute block can force
  // AdsrPhase::Off within a sample or two of being read, which would
  // otherwise make the repeat-address jump unobservable through audio
  // output or through registers (there is no hardware-readable "current
  // address" register).
  struct VoiceDebugState {
    uint32_t currentAddr; // byte address in SPU RAM of the next block to read
    uint16_t repeatAddr;  // loop target, in 8-byte units
    bool loopFlag;
    bool endFlag;
    // Envelope phase. Exposed because key-on and key-off precedence when both
    // latches are set for the same voice is not observable any other way: no
    // register reports the phase, and both outcomes can produce near-silent
    // output for the first few samples.
    AdsrPhase adsrPhase;
  };
  VoiceDebugState debugVoiceState(uint32_t voiceIdx) const;

private:
  template <class Ar> void stateIo(Ar &a);

  // Voices
  Voice voices_[NUM_VOICES];

  // Sound RAM
  uint8_t soundRam_[SOUND_RAM_SIZE];

  // Control Registers
  uint16_t spuCtrl_ = 0; // SPUCNT (0x1F801D80)
  uint16_t spuStat_ = 0; // SPUSTAT (0x1F801D86)
  int16_t mainVolL_ = 0; // Main Volume Left (register as written)
  int16_t mainVolR_ = 0; // Main Volume Right
  int32_t mainSweepL_ = 0, mainSweepR_ = 0; // sweep-mode levels
  uint32_t mainSweepCounterL_ = 0, mainSweepCounterR_ = 0;
  uint16_t irqAddr_ = 0; // IRQ trigger address (in 8-byte units)
  bool irqPending_ = false;


  // Noise / Pitch Mod / Reverb on flags
  uint32_t noiseOn_ = 0;
  uint32_t pitchModOn_ = 0;
  uint32_t reverbOn_ = 0;
  uint32_t endxFlags_ = 0; // End of sample flags

  // Transfer
  uint32_t transferAddr_ = 0; // current address for manual transfer
  uint16_t transferCtrl_ = 0;

  // Reverb
  ReverbConfig reverb_;

  // Noise Generator
  int32_t noiseLevel_ = 0;
  int32_t noiseTimer_ = 0;
  uint32_t noiseStep_ = 0;

  // CD audio input volume (0x1F801DB0/2, -8000h..+7FFFh) and SPUCNT bits
  // 0 (CD audio enable) and 2 (CD audio reverb).
  int16_t cdVolL_ = 0, cdVolR_ = 0;
  bool xaPlaying_ = false;           // primed: mixing from the queue
  uint32_t xaFramesSincePush_ = 0;   // mixed frames since the last push
  uint64_t xaFramesPlayed_ = 0, xaUnderruns_ = 0, xaFramesDropped_ = 0;

  // XA/CD-DA buffers
  std::vector<int16_t> xaBuffer_;
  std::vector<int16_t> cdDaBuffer_;
  uint32_t xaReadPos_ = 0;
  uint32_t cdDaReadPos_ = 0;

  // Thread safety
  mutable std::mutex mutex_;
  AccessTrace trace_ = nullptr;

  // Register writes that change what the mixer plays (voice registers,
  // KON/KOFF, PMON/NON/EON) are queued with the time they were made and
  // replayed in order inside generateSamples, so a voice's new pitch or loop
  // address can't reach the old sound before its key-on does. In real-time
  // mode each write lands at its share of the time since the last mix;
  // otherwise all of them land at the first sample.
  struct PendingWrite {
    int64_t timeNs;
    uint16_t offset;
    uint16_t value;
  };
  std::vector<PendingWrite> pending_;
  static constexpr int64_t kReplayDelayNs = 12'000'000; // see generateSamples
  bool realtime_ = false;
  int64_t lastMixTimeNs_ = 0;
  uint16_t voiceRegShadow_[0xC0] = {}; // what the game last wrote (readback)
  // The last value written to each register from 0x180 up. Not saved: a load
  // rebuilds it from the state (rebuildRegShadow).
  uint16_t globalRegShadow_[(0x400 - 0x180) / 2] = {};
  uint64_t sampleClock_ = 0;
  uint64_t lastKeyOnClock_[24] = {};
  // Key-offs held back because they arrived within one sequencer tick of the
  // voice's key-on (writes from several ticks can reach one mix together):
  // the voice releases at keyOffDueClock_ instead of at birth.
  uint32_t deferredKeyOffMask_ = 0;
  uint64_t minNoteSamples_ = 44100 / 240;
  uint64_t keyOffDueClock_[24] = {};
  // Voices with a key-on queued but not yet replayed: ENDX reads 0 for them,
  // as it would on hardware right after the KON write.
  uint32_t keyOnPendingMask_ = 0;
  // 0x0C/0x0E readback while the game's own write is still queued: how many
  // writes are queued per register, and the latest value.
  uint16_t queuedCount_[48] = {};
  uint16_t queuedLatest_[48] = {};
  void applyRegister(uint32_t offset, uint16_t val);
  uint16_t readRegisterLocked(uint32_t addr) const;
  void rebuildRegShadow();
  void applyPending(size_t count);
  void replayWrite(const PendingWrite &w);

  // Reverb unit state (psx-spx "SPU Reverb Formula").
  uint32_t reverbBufferAddr_ = 0; // byte address, steps by 2 at 22.05 kHz
  bool reverbOddTick_ = false;
  // 44.1 kHz history for the 39-tap resampling filter: the input, and the
  // output zero-stuffed between the 22.05 kHz results.
  int16_t reverbInL_[64] = {}, reverbInR_[64] = {};
  int16_t reverbOutHistL_[64] = {}, reverbOutHistR_[64] = {};
  uint32_t reverbRingPos_ = 0;

  // Internal Methods
  /// Adds the voice to the mix; returns its output after the envelope.
  int16_t processVoice(uint32_t voiceIdx, int32_t &outL, int32_t &outR,
                       int16_t prevVoiceOutput);
  int16_t decodeAdpcmSample(Voice &v);
  void advanceAdpcmBlock(Voice &v);
  static void tickAdsr(Voice &v);
  // ENVX (the envelope level, 0x0C) as the game would read it now: the
  // mixer's state walked forward through the queued writes (readRegister).
  uint16_t projectedEnvelope(uint32_t voiceIdx) const;
  void keyOnVoice(uint32_t idx);
  void keyOffVoice(uint32_t idx);
  void tickNoiseGenerator();
  /// One 44.1 kHz step of the reverb unit: `inL/inR` is the mix of the
  /// reverb-enabled voices; returns the reverb's output before EVOL.
  void reverbTick(int32_t inL, int32_t inR, int32_t &outL, int32_t &outR);
  int16_t reverbRead(uint32_t rel, int32_t extraBytes = 0) const;
  void reverbWrite(uint32_t rel, int32_t value);

  // ADPCM filter coefficients (5 pairs)
  static constexpr int32_t ADPCM_FILTER_POS[5] = {0, 60, 115, 98, 122};
  static constexpr int32_t ADPCM_FILTER_NEG[5] = {0, 0, -52, -55, -60};
};

} // namespace ps1::spu
