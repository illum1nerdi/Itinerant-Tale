#pragma once
/**
 * @file gpu.h
 * @brief PS1 GPU command processor, 1 MB VRAM, and OpenGL renderer surface.
 *
 * `ps1::gpu::GPU` ingests the GP0 (rendering) and GP1 (display control)
 * command streams written by the game (directly or via DMA channel 2), keeps
 * the 1024x512 VRAM in sync, and exposes the active display region for the
 * SDL2/OpenGL host to upload as a texture.
 *
 * Threading: the game thread writes GP0/GP1 and DMA; the SDL render thread
 * reads `getDisplayVRAM()` after `snapshotDisplayBuffer()` is called from
 * the VBlank tick on the game thread.  Internal state is single-writer.
 */

#include "runtime/gpu/hr_gpu.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gpu/texture_replace.h"
#include "runtime/gpu/model_replace.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <array>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "runtime/state_io.h"

namespace ps1::gpu {

// A 15-bit color with 1 bit for transparency (ABGR1555)
struct Color16 {
  uint16_t raw;
};

// Represents a 2D point/vertex
struct Vertex {
  int32_t x;
  int32_t y;
};

// Represents RGB color
struct Color24 {
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

// Texture coordinates
struct TexCoord {
  uint8_t u;
  uint8_t v;
};

// What the display shows: GPUSTAT, display area (GP1 05), display range
// (GP1 06/07) and on/off. The presenters read the copy taken with the VRAM
// snapshot at VBlank: pairing that VRAM with the live display area showed the
// buffer still being drawn whenever the game flipped in between (the title
// menu's highlight flickered).
struct DisplayState {
  uint32_t stat = 0, x0 = 0, y0 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  bool modeSet = false, blanked = false;
};

// One VBlank's display area at the internal resolution (GPU::setInternalRes),
// as copied by the snapshot: the raw pieces, so the costly RGB composition
// (composeHiResFrame) runs on the presenter's thread, not under the display
// lock nor on the VBlank thread. `w` x `h` is the logical (1x) size.
struct HiResFrame {
  uint32_t n = 1, w = 0, h = 0;
  std::vector<uint16_t> word, tag; // w x h: the VRAM word and its block's tag
  std::vector<uint16_t> pix;       // (w*n) x (h*n): the shadow samples
  // Widescreen (GPU::setWidescreen): `pix` is the whole wide picture, `w` its
  // logical width (e.g. 428 for 16:9); `word` and `tag` are unused.
  bool direct = false;
  // GPU replay (hr_gpu.h): `pix` is empty; the presenter replays the
  // stream's packets up to `gpuSeq` and composes from its own target.
  bool gpu = false;
  uint64_t gpuSeq = 0;
  uint32_t x0 = 0, y0 = 0; // the display area's VRAM position (GPU replay)
  // With `direct`: the picture's first sample in the wide atlas, and the
  // columns (in samples) that are lit; the ones outside are black.
  uint32_t lit0 = 0, lit1 = 0;
};
// The N x picture as RGB888, (w*n) x (h*n): a block whose tag still equals
// its VRAM word shows its shadow samples, any other the 1x pixel.
void composeHiResFrame(const HiResFrame &f, std::vector<uint8_t> &rgb);

// The first bytes of a GPU input recording (GPU, PS1_GPU_RECORD).
inline constexpr char kGpuRecordMagic[] = "PS1GPUREC1";

// The PS1's 4x4 ordered dither (GP0 E1 bit 9) on Gouraud-shaded and
// texture-modulated polygons and on lines, as a host option.
enum class DitherMode : int {
  Auto = 0, // the default: as the game asks in 15-bit colour, off in true colour
  On,       // as the game asks, in either colour depth
  Off,      // never: the plain truncation to 15 bits
  Count
};

/**
 * @brief PS1 GPU state machine + 1024x512 VRAM + draw/display environment.
 *
 * Owns the entire GPU side of the system: GP0/GP1 command parsing, primitive
 * rasterisation into VRAM, drawing-area and texture-window registers, and
 * the per-frame display-region snapshot consumed by the OpenGL renderer.
 */
/// Row tint (game hooks, e.g. the Modern storage chest): while on, gouraud
/// quads `width` pixels wide whose four colours are all `from` colours are
/// drawn with the matching `to` colours. Colours are GP0 24-bit (0xBBGGRR).
void setRowTint(bool on, int width = 0, const uint32_t *from = nullptr,
                const uint32_t *to = nullptr, int n = 0);

class GPU {
public:
  GPU();
  ~GPU();

  // Reset the GPU state
  void reset();

  // Handle a GP0 (Rendering & VRAM) command
  void writeGP0(uint32_t val);
  // Debug (PS1_GP0_EVERY): while set, every GP0 command packet is appended to
  // a per-frame text log, one packet per line in hex. main_host writes it out
  // next to the screenshots.
  void setPacketDump(bool on) { packetDump_ = on; }
  std::string takePacketLog() { std::string s; s.swap(packetLog_); packetLines_ = 0; return s; }
  size_t packetLogLines() const { return packetLines_; }

  // Handle a GP1 (Display Control) command
  void writeGP1(uint32_t val);

  // Process a DMA linked list (Ordering Table) from main RAM
  /// Returns the address that ended the list (normally FFFFFFh).
  uint32_t processLinkedList(uint32_t startAddr, const uint8_t *ram);

  // Read GPU response (GPUREAD)
  uint32_t readGPUREAD();

  // Read GPU Status Register (GPUSTAT)
  uint32_t readGPUSTAT() const;

  // Get a pointer to the 1024x512 VRAM framebuffer (live -- game thread writes here)
  const Color16 *getVRAM() const { return vram_.data(); }

  // Host colour options, set from any thread (the UI thread while the game
  // thread draws). The default (Auto, true colour off) is the console's own
  // output, bit for bit.
  //
  // Dither: see DitherMode. Takes effect from the next pixel drawn.
  void setDither(DitherMode m) { ditherMode_.store(static_cast<int>(m), std::memory_order_relaxed); }
  DitherMode dither() const {
    return static_cast<DitherMode>(ditherMode_.load(std::memory_order_relaxed));
  }
  // Whether the dither pattern shows with the current settings (when the
  // game enables it): On, or Auto in 15-bit colour.
  bool ditherShown() const {
    const DitherMode m = dither();
    return m == DitherMode::On || (m == DitherMode::Auto && !trueColor());
  }
  // True colour: primitives are shaded and blended at 8 bits per channel and
  // the display shows those colours, so gradients don't band. VRAM still
  // holds the 15-bit words (truncated from the 8-bit colour), which uploads,
  // copies, texture reads and VRAM-to-CPU reads see; a parallel buffer keeps
  // the 8-bit colour of every drawn pixel, tagged with the word drawn, and
  // the display uses it only while that word is still in VRAM. The game
  // thread picks a change up at its next GP0 word.
  void setTrueColor(bool on) { trueColorReq_.store(on, std::memory_order_relaxed); }
  bool trueColor() const { return trueColorReq_.load(std::memory_order_relaxed); }

  // Internal resolution (docs/notes/hardware-renderer.md, increment 1):
  // with a scale N of 2..4, polygons are also drawn into a shadow buffer N
  // times as wide and tall, for display only. VRAM stays the 1x source of
  // truth (textures, copies, readbacks, the presented picture). Each shadow
  // block is tagged with the VRAM word it belongs to and is shown only while
  // that word is still in VRAM; anything else that writes a pixel (sprites,
  // lines, fills, copies, uploads) drops its block back to the 1x pixel.
  // Off (1) by default; not combined with true colour yet (true colour wins).
  // Call before the game thread starts drawing (PS1_INTERNAL_RES).
  void setInternalRes(int scale);
  // Live switch (Settings > Video), from any thread: the game thread applies
  // it at its next GP0 word (applyInternalRes). Blocks drawn at the old scale
  // are resampled to the new one; the VBlank snapshot shows 1x for the few
  // microseconds the buffers are swapped.
  void requestInternalRes(int scale) {
    hrScaleReq_.store(scale < 1 ? 1 : (scale > 4 ? 4 : scale), std::memory_order_release);
  }
  // Shadow worker (docs/notes/performance.md): with the scale above 1, the
  // N x shadow pass of polygons runs on worker threads (one, or K below), in
  // submission order, so the game thread only queues it. Default on; PS1_SHADOW_THREAD=0
  // (or setShadowThread(false), before setInternalRes) keeps the inline path.
  // The picture is the same either way, sample for sample.
  // The pass is split over K worker threads by bands of VRAM rows (each owns
  // the rows y % K == its id; all see every job in order), still sample for
  // sample the same. K = min(hardware threads - 2, 4) by default (at least
  // 1); PS1_SHADOW_THREADS=K overrides it (1 = a single worker, 0 = inline).
  void setShadowThread(bool on) { shadowThreadsWanted_ = on ? defaultShadowThreads() : 0; }
  void setShadowThreads(int k) { shadowThreadsWanted_ = std::clamp(k, 0, 8); }
  bool shadowThread() const { return sq_ != nullptr; }
  int shadowThreadCount() const { return shadowThreadsRunning_; }
  static int defaultShadowThreads();
  // Waits until the workers have drained their queue (game thread). Everything
  // that reads or swaps the shadow buffers outside the queue calls it.
  void shadowJoin();
  // The scale in use (published after a switch), safe from any thread.
  int internalRes() const { return hrScalePub_.load(std::memory_order_acquire); }
  // The scale in use once pending requests have applied.
  int wantedInternalRes() const {
    const int r = hrScaleReq_.load(std::memory_order_acquire);
    return r ? r : internalRes();
  }
  /// Texture sources being tracked (texture_replace.h), and the textured
  /// primitives looked up / found in one / drawn with a replacement.
  size_t textureSourceCount() const { return texSrc_.size(); }
  const std::vector<texrep::Tracker::Source> &textureSources() const { return texSrc_.sources(); }
  uint64_t textureLookups() const { return texLookups_; }
  uint64_t textureFound() const { return texFound_; }
  uint64_t textureReplaced() const { return texReplaced_; }
  /// Per textured primitive: the pack has a file for its key (`covered`),
  /// that file was decoded and ready (`hit`), and a draw path (N x shadow
  /// or wide buffer) drew it with the replacement (`drawn`).
  uint64_t textureCovered() const { return texCovered_; }
  uint64_t textureHit() const { return texHit_; }
  uint64_t textureDrawn() const { return texDrawn_; }
  // The last VBlank snapshot's display area at the internal resolution, as
  // RGB888 (`w` x `h` = N x the display size). False when the scale is 1 or
  // the snapshot has no such picture (24-bit, blanked, display off, true
  // colour).
  bool copyHiResSnapshot(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const;
  // The N x picture's largest size: displays whose N x picture would not fit
  // (512/640-wide modes at high N) show the 1x picture, as do 480-line
  // interlaced ones, 24-bit ones and true colour.
  // (2304: a 21:9 picture, 568 wide, at 4x; no PS1 mode reaches it.)
  static constexpr uint32_t kHiResMaxW = 2304, kHiResMaxH = 1024;
  // High-res dither (Settings "Dithering"): the shadow pass dithers by its
  // own samples (the 4x4 pattern at the output pixel size) instead of by
  // the 1x pixel. Takes effect from the next polygon.
  void setHiResDither(bool on) { hrDither_.store(on, std::memory_order_relaxed); }
  // Texture filtering (Settings "Texture filtering"): bilinear taps on
  // textured 3D polygons in the N x shadow pass (CLUT-aware, holes kept).
  // GPU replay of the high-res pass (hr_gpu.h, docs/notes/hardware-renderer.md
  // increment 4). The presenter says it can replay (available), the user or
  // PS1_GPU_REPLAY wants it; the game thread switches at its next GP0 word
  // or polygon. It stays on the CPU while a texture pack, a model pack, the
  // tag overlay or the crack probe is on (those draw into the CPU shadow).
  // A presenter's replayer is (no longer) there. A new one starts with an
  // empty target, so the game thread starts over (all tags stale).
  void setGpuReplayAvailable(bool on) {
    if (on)
      grQ_->requestRestart();
    grAvail_.store(on, std::memory_order_release);
  }
  void setGpuReplay(bool on) { grWant_.store(on, std::memory_order_release); }
  bool gpuReplayWanted() const { return grWant_.load(std::memory_order_acquire); }
  // Whether the game thread is recording for the GPU now (any thread).
  bool gpuReplayOn() const { return grOnPub_.load(std::memory_order_acquire); }
  hrgpu::Queue &gpuReplayQueue() { return *grQ_; }
  // The presenter's last composed GPU-replay picture, RGB888, for the shot
  // path (main_host's hires_*.ppm). The presenter fills it while
  // wantGpuReplayShots() is set.
  void setGpuReplayShots(bool on) { grShots_.store(on, std::memory_order_relaxed); }
  bool wantGpuReplayShots() const { return grShots_.load(std::memory_order_relaxed); }
  void putGpuReplayShot(std::vector<uint8_t> &&rgb, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> l(grShotMu_);
    grShot_ = std::move(rgb);
    grShotW_ = w;
    grShotH_ = h;
  }
  void setTextureFilter(bool on) { texFilter_.store(on, std::memory_order_relaxed); }
  bool textureFilter() const { return texFilter_.load(std::memory_order_relaxed); }
  bool hiResDither() const { return hrDither_.load(std::memory_order_relaxed); }
  // Diagnostics (PS1_PRESENT_TIMING): the time the shadow pass took since
  // the last call, in nanoseconds. Enable before the game thread starts.
  void setHiResTiming(bool on) { hrTiming_ = on; }
  // The wide pass's snow wrap ([widescreen] edge_wrap, docs/notes/hardware-renderer.md).
  void setEdgeWrap(bool on) { edgeWrap_ = on; }
  // Geometry (Settings "Geometry", PS1_PGXP; ROADMAP "Geometry precision"):
  // Clean (on) draws polygons whose vertices all came from the GTE with the
  // sub-pixel position and depth it projected them at (gtetag::Precise):
  // sub-pixel edges and perspective-correct texturing in the display-only
  // passes (the N x shadow, the wide buffer). Original (off) snaps them to
  // whole PS1 pixels and maps textures affinely, as the console. VRAM is
  // the same either way. Takes effect from the next primitive.
  void setPreciseGeometry(bool on) { pgxp_.store(on, std::memory_order_relaxed); }
  bool preciseGeometry() const { return pgxp_.load(std::memory_order_relaxed); }
  uint64_t takeHiResNanos() { return hrNanos_.exchange(0, std::memory_order_relaxed); }
  // The same diagnostics: polygons drawn since the last call whose vertices
  // all came from the GTE (3D), and of those, how many had every vertex's
  // sub-pixel data (Clean geometry), and how many had it for some vertices
  // only (drawn with those sub-pixel, the rest whole-pixel, affine UV).
  void takePreciseStats(uint64_t &polys3D, uint64_t &precise, uint64_t *mixed = nullptr) {
    polys3D = hrPolys3D_.exchange(0, std::memory_order_relaxed);
    precise = hrPolysPrecise_.exchange(0, std::memory_order_relaxed);
    const uint64_t m = hrPolysMixed_.exchange(0, std::memory_order_relaxed);
    if (mixed)
      *mixed = m;
  }
  // Widescreen (docs/notes/hardware-renderer.md, increment 7; widescreen.h):
  // `wideWidth` is the wide picture's logical width for a 320-wide display
  // (aspectWideWidth: 428 for 16:9; 320 = off, the default). Every primitive
  // drawn into a displayed 320-wide buffer is also drawn, at the internal
  // resolution, into a display-only wide buffer: primitives whose vertices
  // all came from the GTE (gtetag) at their unsqueezed X, the rest at their
  // own position plus the margin, so the 4:3 layout stays centred. VRAM is
  // unchanged. A snapshot of a buffer that got 3D since it was last shown is
  // the wide picture (HiResFrame::direct); anything else stays 4:3 and the
  // presenters pillarbox it. Call before the game thread starts drawing.
  void setWidescreen(int wideWidth);
  int wideWidth() const { return wsW_; }
  // A full-screen menu is up (user decision, 2026-12-07: they are
  // pillarboxed 4:3): the GTE stops squeezing, so the game draws its own 4:3
  // picture, and a frame without squeezed 3D (or a copy of one) is shown 4:3.
  // Frames drawn before the switch keep their wide picture, so the cut never
  // shows a squeezed frame. Game thread; inert at 4:3.
  void setPillarbox(bool on);
  bool pillarbox() const { return pillarbox_; }
  // A cinematic is on (vs_widescreen_frame; kept with the 4:3 cutscene setting off):
  // its black credits and text pages keep black side margins (blackPageMargins).
  void setCutscene(bool on) { cutscene_.store(on, std::memory_order_relaxed); }
  // Increment 6's diagnostic (PS1_TAG_OVERLAY): the snapshot's 1x picture is
  // tinted by what drew each pixel, green for 3D (GTE output), magenta for
  // 2D, and shown instead of any N x or wide picture. Call before drawing.
  void setTagOverlay(bool on);
  // Whether the last polygon, line or sprite was 3D (tests).
  bool lastPrimitiveWas3D() const { return prim3D_; }
  // Whether the last polygon was drawn with its sub-pixel vertices (tests).
  bool lastPrimitiveWasPrecise() const { return primPrecise_; }
  // The same from the live buffers (game thread; tests).
  bool composeHiResDisplay(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const;
  /// A replacement room's depth buffer is live (tests).
  bool roomDepthLive() const { return roomZAny(); }

  /// Push accumulated GPU counters into ps1::metrics at shutdown.
  /// `ps1::metrics::count()` accumulates, so this publishes only what has
  /// accrued since the previous call: main_host reaches this from two
  /// shutdown paths (normal join and the forced `_Exit`), and a flat
  /// re-publish would double every `gp0.op.XX` and `gp0.words`.
  void publishMetrics() const;

  // Load 1024x512x2 bytes of VRAM from a save-state buffer.
  void loadVram(const uint8_t *data);

  /// Host-side write of a w x h rect of raw 16-bit words at (x, y), clipped
  /// to VRAM. Call on the game thread, between frames (the rasterizer reads
  /// VRAM directly; there is no texture cache to invalidate).
  void writeVramWords(int x, int y, int w, int h, const uint16_t *words);

  // Get the display-safe snapshot (captured at VBlank)
  const Color16 *getDisplayVRAM() const { return displayVram_.data(); }
  // The display state now, and as of the last snapshotDisplayBuffer().
  DisplayState liveDisplayState() const;
  DisplayState displayStateSnapshot() const {
    std::lock_guard<std::mutex> lock(displayMutex_);
    return displaySnap_;
  }
  // The last VBlank snapshot's VRAM and display state, read together under
  // the lock (presenters and display dumps: a VRAM copy from one VBlank with
  // the state of another shows the half-drawn back buffer).
  void copyDisplaySnapshot(std::vector<Color16> &vram, DisplayState &ds) const {
    std::lock_guard<std::mutex> lock(displayMutex_);
    vram.assign(displayVram_.begin(), displayVram_.end());
    ds = displaySnap_;
  }
  // The live display area with the true colours (writeDisplayPpm), on the
  // game thread: false (and nothing written) unless true colour is on and
  // the display shows 15-bit pixels.
  bool composeTrueColorDisplay(std::vector<uint8_t> &rgb) const;
  // The same, plus the true-colour picture of that snapshot: the display
  // area (displaySize(ds)) as RGB888 when true colour drew it, else empty
  // (15-bit colour, a 24-bit display or a blanked one: compose `vram`).
  void copyDisplaySnapshot(std::vector<Color16> &vram, DisplayState &ds,
                           std::vector<uint8_t> &trueColorRgb) const {
    std::lock_guard<std::mutex> lock(displayMutex_);
    vram.assign(displayVram_.begin(), displayVram_.end());
    ds = displaySnap_;
    trueColorRgb.assign(displayRgb_.begin(), displayRgb_.end());
  }
  // The same, plus that snapshot's internal-resolution frame (null when it
  // has none: scale 1, or a display that falls back to 1x; see
  // kHiResMaxW). Compose it outside any lock with composeHiResFrame.
  void copyDisplaySnapshot(std::vector<Color16> &vram, DisplayState &ds,
                           std::vector<uint8_t> &trueColorRgb,
                           std::shared_ptr<const HiResFrame> &hiRes) const {
    std::lock_guard<std::mutex> lock(displayMutex_);
    vram.assign(displayVram_.begin(), displayVram_.end());
    ds = displaySnap_;
    trueColorRgb.assign(displayRgb_.begin(), displayRgb_.end());
    hiRes = displayHi_;
  }

  // Snapshot the current display region into the display buffer.
  // Call this at VBlank time from the main thread.
  void snapshotDisplayBuffer();

  // Per VBlank: in interlaced mode (GPUSTAT bit 22) the field flips, so
  // GPUSTAT bit 31 (odd/even lines) and bit 13 (field) toggle. libetc
  // VSync(0) busy-waits for bit 31 to change when interlaced.
  void onVBlank();

  // Check if display is enabled (GP1(0x03), GPUSTAT bit 23)
  bool isDisplayEnabled() const { return !(gpuStat_ & (1u << 23)); }
  // Display turned off by an explicit GP1(03h) write. A reset also sets
  // GPUSTAT bit 23, but our HLE BIOS doesn't always re-enable the display
  // afterwards, so only the game's own "off" blanks the screen.
  bool isDisplayBlanked() const { return explicitDisplayOff_; }

  // True once the game has sent GP1(0x08) to explicitly set display mode.
  // When false, the renderer uses safe 320x240 defaults instead of GPUSTAT.
  bool isDisplayModeSet() const { return displayModeSet_; }

  // True once the game has sent GP1(0x05) to explicitly set display area.
  // When false, the renderer may auto-detect the active framebuffer.
  bool isDisplayAreaSet() const { return displayAreaSet_; }

  // Dimensions of VRAM
  static constexpr uint32_t VRAM_WIDTH = 1024;
  static constexpr uint32_t VRAM_HEIGHT = 512;

  // Display State accessors for Renderer
  void getDisplayArea(uint32_t &xStart, uint32_t &yStart) const {
    xStart = displayVRAMXStart_;
    yStart = displayVRAMYStart_;
  }

  void getDisplayRange(uint32_t &x1, uint32_t &x2, uint32_t &y1,
                       uint32_t &y2) const {
    x1 = displayX1_;
    x2 = displayX2_;
    y1 = displayY1_;
    y2 = displayY2_;
  }

  // Helper methods
  Color16 applyBlend(Color16 fg, Color16 bg) { return applyBlendMode(blendMode_, fg, bg); }
  static Color16 applyBlendMode(int mode, Color16 fg, Color16 bg);

  // Save states (section "GPU "): VRAM, GPUSTAT/GPUREAD, the GP0 queue and
  // partial command, draw/display environment, VRAM transfer, then an optional
  // tail: the texture-source list (texrep::Tracker). Game thread, at
  // a VBlank boundary. Host settings and the display-only shadow buffers are
  // not saved: loading invalidates them and refreshes the display snapshot.
  void saveState(state::Writer &w) const;
  void loadState(state::Reader &r);

private:
  template <class Ar> void stateIo(Ar &a);

  // VRAM buffer (live -- game thread writes here)
  std::vector<Color16> vram_;

  // Display snapshot buffer (read by renderer at frame time)
  std::vector<Color16> displayVram_;
  // True colour: the snapshot's display area as RGB888 (see setTrueColor);
  // empty when the snapshot has none. Guarded by displayMutex_.
  std::vector<uint8_t> displayRgb_;

  // Mutex for snapshot buffer access
  mutable std::mutex displayMutex_;
  DisplayState displaySnap_;

  // GPU status registers
  uint32_t gpuStat_;
  uint32_t gpuRead_;

  // GP0 opcode histogram.  Written on the game thread, read by the main
  // thread at shutdown, hence atomic.  Indexed by the command byte.
  mutable std::atomic<uint64_t> gp0Hist_[256]{};
  mutable std::atomic<uint64_t> gp0Words_{0};

  // High-water marks of what publishMetrics() has already handed to
  // ps1::metrics.  Only ever touched by publishMetrics(), which runs on the
  // main thread at shutdown, so these need no synchronisation of their own.
  mutable uint64_t gp0HistPublished_[256]{};
  mutable uint64_t gp0WordsPublished_{0};

  // Debug (PS1_GPU_RECORD=<file>.gpurec): every GP0/GP1 word, GPUREAD read
  // and host VRAM write, in order, so tools/gpu_replay.cpp can feed the
  // game's exact GPU input to two builds of this class and compare their
  // VRAM. Stops after PS1_GPU_RECORD_MB megabytes (default 2048). The file
  // holds the game's textures and screens: it is game data, starts with
  // kGpuRecordMagic, and tools/guard_game_data.py refuses to commit it.
  // recordFile_ is read by the game and VBlank threads; it is opened in the
  // constructor and closed under recordMutex_.
  std::atomic<std::FILE *> recordFile_{nullptr};
  bool recording() const { return recordFile_.load(std::memory_order_relaxed) != nullptr; }
  uint64_t recordLeft_ = 0;
  std::mutex recordMutex_;
  void record(char tag, const void *data, size_t bytes, const void *data2 = nullptr,
              size_t bytes2 = 0);

  // Command buffering
  std::deque<uint32_t> commandQueue_;
  bool packetDump_ = false;
  std::string packetLog_;
  size_t packetLines_ = 0;
  uint32_t expectedCommandWords_;

  // Internal states
  bool isCommandExecuting_;
  // Poly-line (GP0 48-4F, 58-5F) being collected: vertices (and, shaded,
  // colours) keep coming until a word matching 0x5000_5000 ends it.
  bool polyline_ = false;
  bool explicitDisplayOff_ = false; // see isDisplayBlanked
  uint32_t polyIndex_ = 0;            // index of the next word (header = 0)
  uint32_t polyPrevV_ = 0, polyPrevC_ = 0, polyCurC_ = 0;
  std::string polyLog_;               // packet log line being built

  // Drawing attributes
  int32_t drawOffsetX_;
  int32_t drawOffsetY_;
  int32_t drawAreaX1_;
  int32_t drawAreaY1_;
  int32_t drawAreaX2_;
  int32_t drawAreaY2_;
  bool ditherEnable_;
  std::atomic<int> ditherMode_{static_cast<int>(DitherMode::Auto)};
  // Whether the dither offsets apply to a primitive the game dithers.
  bool ditherActive() const {
    const DitherMode m = static_cast<DitherMode>(ditherMode_.load(std::memory_order_relaxed));
    return m == DitherMode::On || (m == DitherMode::Auto && !trueColor_);
  }

  // True colour (setTrueColor). trueColorReq_ is the request from any
  // thread; trueColor_ and the writes to hiRgb_ / hiTag_ belong to the game
  // thread. snapshotDisplayBuffer runs on the VBlank thread: it reads the
  // buffers only while trueColorShown_ is set, which is set after they are
  // allocated and seeded (they are never reallocated), so at worst it sees
  // a half-drawn frame, as its VRAM copy can.
  std::atomic<bool> trueColorReq_{false};
  bool trueColor_ = false;
  std::atomic<bool> trueColorShown_{false};
  // Per VRAM pixel: the 8-bit colour drawn there (0x00BBGGRR, on the GPU's
  // internal scale where a 5-bit channel c is c << 3), valid while
  // hiTag_ equals the VRAM word.
  std::vector<uint32_t> hiRgb_;
  std::vector<uint16_t> hiTag_;
  // Applies a pending setTrueColor (game thread: every GP0 word); on
  // switching on, every pixel's colour starts as its VRAM word's.
  void syncTrueColor() {
    if (hrScaleReq_.load(std::memory_order_relaxed) != 0)
      applyInternalRes();
    const bool want = trueColorReq_.load(std::memory_order_relaxed);
    if (want != trueColor_)
      applyTrueColor(want);
  }
  void applyTrueColor(bool on);
  // A 15-bit write (upload, host write): the pixel shows its VRAM word from
  // now on, even if the word happens to equal the one drawn before.
  void forgetTrueColor(uint32_t idx) {
    if (trueColor_)
      hiTag_[idx] = static_cast<uint16_t>(~vram_[idx].raw);
  }
  // The pixel's colour at 8 bits: the true colour drawn there if still
  // current, else its 15-bit word's.
  uint32_t hiColor(uint32_t idx) const {
    const uint16_t w = vram_[idx].raw;
    if (hiTag_[idx] == w)
      return hiRgb_[idx];
    return ((w & 0x1Fu) << 3) | (((w >> 5) & 0x1Fu) << 11) | (((w >> 10) & 0x1Fu) << 19);
  }
  // True colour's pixel write: `r`, `g`, `b` at 8 bits, dithered if `dither`
  // (and E1 and the setting allow it), blended at 8 bits with the pixel's
  // colour if `blend`, then stored with `stp` as bit 15 (E6 mask bits
  // honoured, as plot()).
  void plotTrue(uint32_t idx, int x, int y, int r, int g, int b, bool dither, bool blend,
                uint16_t stp);
  // The display area of `ds` as RGB888 from the live VRAM and the true
  // colours (displaySize(ds)).
  void composeTrueColor(const DisplayState &ds, std::vector<uint8_t> &rgb) const;
  uint8_t blendMode_; // 0: B/2+F/2, 1: B+F, 2: B-F, 3: B+F/4
  // Current texture page from the last GP0(0xE1) draw-mode command. Sprites
  // (GP0 0x64-0x7F) carry no tpage word of their own and sample from this.
  uint16_t currentTexpage_;
  // GP1(09h): GP0(E1h) bit 11 may switch textures off, which shows in GPUSTAT
  // bit 15 only. Not in save states: no game is known to use it.
  bool texDisableAllowed_ = false;
  // The part of GP0(E1h) that a textured polygon's Texpage sets as well.
  void setTexpage(uint32_t tpage);

  // Set once GP1(0x08) is received; renderer uses defaults until then.
  bool displayModeSet_;

  // Set once GP1(0x05) is received; renderer uses auto-detect until then.
  bool displayAreaSet_;

  // Display attributes
  uint32_t displayVRAMXStart_;
  uint32_t displayVRAMYStart_;
  uint32_t displayX1_, displayX2_;
  uint32_t displayY1_, displayY2_;

  // Texture Window attributes
  uint8_t texWindowMaskX_;
  uint8_t texWindowMaskY_;
  uint8_t texWindowOffsetX_;
  uint8_t texWindowOffsetY_;

  // VRAM copy parameters
  struct {
    uint32_t srcX, srcY;
    uint32_t destX, destY;
    uint32_t currX, currY;
    uint32_t width, height;
    uint32_t transferWordsRemaining;
    bool isWritingToVRAM;
    bool isReadingFromVRAM;
    bool isCopyingVRAM;
  } vramTransfer_;

  // Internal decoding helpers
  void executeGP0Command();
  void executeGP1Command(uint32_t val);

  // GP0 specific commands
  void executeClearCache();
  void executeFillRect();
  void executeCopyVRAM();
  void executeCPUToVRAM();
  void executeVRAMToCPU();
  void executeTextureWindow();

  void executeMonochromePoly3();
  void executeMonochromePoly4();

  void executeTexturedPoly3();
  void executeTexturedPoly4();

  void executeGouraudPoly3();
  void executeGouraudPoly4();
  void executeGouraudTexturedPoly3();
  void executeGouraudTexturedPoly4();

  void executeLine();
  void drawLineSegment(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1,
                       bool gouraud, bool blend);
  void executeRect();

  // Primitive census (`PS1_CENSUS=<from>:<to>`, VBlank window).
  //
  // Answers "did this geometry reach the GPU at all" without knowing which
  // game function submitted it: every triangle is tallied as drawn, degenerate
  // or clipped-away, and its centroid is dropped into a coarse grid over the
  // display area.  Rendering that grid next to the frame shows whether missing
  // content was never submitted or was submitted and thrown away.
public:
  void censusDump(const char *path) const;
  void censusReset();

private:
  void censusRect(int x, int y, int w, int h);
  void censusTriangle(const Vertex &v0, const Vertex &v1, const Vertex &v2,
                      bool degenerate);
  static constexpr int kCensusW = 64;
  static constexpr int kCensusH = 30;
  mutable uint32_t censusGrid_[kCensusH][kCensusW]{};
  mutable uint32_t censusGridTri_[kCensusH][kCensusW]{};
  mutable uint64_t censusTri_ = 0;
  mutable uint64_t censusGt4Start_ = 0;
  mutable uint64_t censusGt4Exec_ = 0;
  mutable uint64_t censusDrawn_ = 0;
  mutable uint64_t censusDegenerate_ = 0;
  mutable uint64_t censusClipped_ = 0;
  mutable uint64_t censusClippedTri_ = 0;
  mutable uint64_t censusClipPrints_ = 0;

  // Helper methods for rasterization
  // An 8-bit-per-channel colour to 15 bits, with the 4x4 dither added first
  // when `dither` is set and E1 enables it (psx-spx: Gouraud-shaded and
  // texture-modulated polygons, and lines). `stp` is bit 15 of the result.
  Color16 shade(int r, int g, int b, int x, int y, bool dither, uint16_t stp = 0) const;
  // Writes a drawn pixel, honouring the E6 mask settings: never over a pixel
  // whose bit 15 is set when checking, and bit 15 forced on when setting.
  void plot(uint32_t idx, Color16 c) {
    const uint16_t old = vram_[idx].raw;
    if (maskCheck_ && (old & 0x8000))
      return;
    c.raw |= maskSet_;
    vram_[idx] = c;
    if (hrScale_ > 1) { // a polygon's own 1x pass keeps its shadow block
      if (grOn_)
        grMarkDirty(idx);
      // (Clean geometry: the shadow pass need not cover every pixel the 1x
      // pass draws, so a block it left stale is dropped, not re-tagged.)
      if (sq_) // the shadow workers own the tags: they apply this in order
        logPlot(idx, old, c.raw, hrRetag_, hrRetagCheck_);
      else
        hrTag_[idx] = hrRetag_ && (!hrRetagCheck_ || hrTag_[idx] == old)
                          ? c.raw
                          : static_cast<uint16_t>(~c.raw);
    }
    if (tagOverlay_)
      cls_[idx] = primClass_;
  }
  // Internal resolution (setInternalRes). hrVram_ is (1024*N) x (512*N);
  // hrTag_ is per VRAM pixel: its N x N block is current while the tag
  // equals the VRAM word. hrRetag_ is set while a polygon's 1x pass runs
  // after its shadow pass, so plot() re-tags instead of dropping the block.
  int hrScale_ = 1;
  // Live switching: hrScalePub_ mirrors hrScale_ for other threads;
  // hrScaleReq_ is a pending request (0 = none). hrSwitching_/hrSnapBusy_
  // keep the VBlank snapshot out of the buffers while the game thread
  // swaps them (a store/load handshake, both sides seq_cst).
  std::atomic<int> hrScalePub_{1};
  std::atomic<int> hrScaleReq_{0};
  std::atomic<bool> hrSwitching_{false};
  std::atomic<int> hrSnapBusy_{0}; // snapshots in progress (VBlank thread, loadState)
  std::mutex snapMutex_; // one snapshot at a time (they share hrSpare_)
  void applyInternalRes();
  void snapshotDisplayBufferImpl(bool hiAllowed);
  // Shadow workers. While sq_ is set, the workers own hrVram_, hrTag_ and
  // wvs_[] (one copy of VRAM per worker, following vram_ through the queue, so a
  // fetch sees VRAM as it was when its polygon was submitted). The game
  // thread queues each polygon's shadow pass (HiResTri + the draw state it
  // reads) and every VRAM write plot() and forgetHiRes() make (idx, old, new,
  // how to re-tag), flushed in order before the next polygon, at a snapshot
  // and at a join. It touches the three buffers itself only after shadowJoin().
  struct ShadowQ;
  struct PlotRec {
    uint32_t idxMode; // idx | retag << 31 | check << 30
    uint16_t oldv, newv;
  };
  std::unique_ptr<ShadowQ> sq_;
  int shadowThreadsWanted_ = defaultShadowThreads(); // 0: inline
  int shadowThreadsRunning_ = 0;
  // The producer (the thread that last logged a plot or queued a polygon): a
  // snapshot from it flushes the log first; one from another thread (tests)
  // waits for what is queued and leaves the log alone.
  std::atomic<size_t> sqOwner_{0};
  bool sqIsOwner() const {
    return sqOwner_.load(std::memory_order_relaxed) ==
           std::hash<std::thread::id>{}(std::this_thread::get_id());
  }
  // One VRAM copy per worker (each replays the whole log, so no worker waits
  // on another; they all agree once the queue is drained: [0] is the one
  // the snapshot reads).
  std::vector<std::vector<Color16>> wvs_;
  std::vector<PlotRec> plotLog_;
  int plotMinX_ = 0, plotMaxX_ = -1, plotMinY_ = 0, plotMaxY_ = -1; // the log's rows and columns
  void logPlot(uint32_t idx, uint16_t old, uint16_t nw, bool retag, bool check) {
    const int x = static_cast<int>(idx & (VRAM_WIDTH - 1)), y = static_cast<int>(idx / VRAM_WIDTH);
    if (plotLog_.empty()) {
      sqOwner_.store(std::hash<std::thread::id>{}(std::this_thread::get_id()),
                     std::memory_order_relaxed);
      plotMinX_ = plotMaxX_ = x;
      plotMinY_ = plotMaxY_ = y;
    } else {
      plotMinX_ = std::min(plotMinX_, x);
      plotMaxX_ = std::max(plotMaxX_, x);
      plotMinY_ = std::min(plotMinY_, y);
      plotMaxY_ = std::max(plotMaxY_, y);
    }
    plotLog_.push_back({idx | (retag ? 0x80000000u : 0u) | (check ? 0x40000000u : 0u), old, nw});
    if (plotLog_.size() >= (1u << 16))
      shadowFlush();
  }
  void shadowFlush();             // the plot log as a job
  void shadowStart();             // make sq_ (the workers) and wvs_[]
  void shadowStop();              // join, then end the workers
  void shadowResync();            // wvs_[] = vram_ (after a join)
  // Waits for every queued job that can touch the VRAM rectangle (1x pixels,
  // inclusive; x0 > x1 means the whole of VRAM wraps).
  void shadowWaitRect(int x0, int y0, int x1, int y1);
  void shadowWaitDisplay(const DisplayState &ds);
  bool hrRetag_ = false;
  bool hrRetagCheck_ = false; // the shadow pass was a Clean-geometry one
  // The last polygon went to its wide buffer only (shadowTriangle): its 1x
  // pass leaves the shadow's blocks stale.
  bool hrWideOnly_ = false;
  std::atomic<bool> pgxp_{false};
  std::atomic<bool> hrDither_{false};
  std::atomic<bool> texFilter_{false};
  bool hrTiming_ = false;
  mutable std::atomic<uint64_t> hrNanos_{0};
  std::atomic<uint64_t> hrPolys3D_{0}, hrPolysPrecise_{0}, hrPolysMixed_{0};
  std::vector<Color16> hrVram_;
  std::vector<uint16_t> hrTag_;
  // The snapshot's frame (guarded by displayMutex_; consumers share it), and
  // the VBlank thread's spare, reused once no consumer holds it.
  std::shared_ptr<const HiResFrame> displayHi_;
  std::shared_ptr<HiResFrame> hrSpare_;
  // Copies the display area's shadow samples, tags and words into `f`.
  // seal: a GPU-replay frame seals the replay queue (the VBlank snapshot);
  // other callers only look.
  void buildHiResFrame(const DisplayState &ds, HiResFrame &f, bool seal = true) const;
  // Whether `ds` gets an N x picture (see kHiResMaxW).
  bool hiResDisplayable(const DisplayState &ds) const;
  void forgetHiRes(uint32_t idx) {
    if (hrScale_ > 1) {
      if (grOn_)
        grMarkDirty(idx);
      if (sq_)
        logPlot(idx, 0, vram_[idx].raw, false, false);
      else
        hrTag_[idx] = static_cast<uint16_t>(~vram_[idx].raw);
    }
    if (tagOverlay_)
      cls_[idx] = 0;
  }
  // GPU replay (hr_gpu.h): the game thread's side.
  std::atomic<bool> grAvail_{false}, grWant_{true}, grOnPub_{false}, grShots_{false};
  mutable bool grSnapSealed_ = false; // this snapshot sealed the queue (under snapMutex_)
  bool grOn_ = false;                  // game thread: recording for the GPU
  std::unique_ptr<hrgpu::Queue> grQ_;
  std::vector<uint32_t> grStamp_;      // per 1x pixel: the segment that last drew its block
  std::vector<uint32_t> grVisited_;    // grTriangle: the blocks its samples fall in
  std::vector<uint8_t> grDirty_;       // per 16x16 VRAM tile: written since sent
  // The wide buffers: a counter per slot of what was recorded into it, and
  // the slot (and its counter) the replayer's slot copy holds (-1: none).
  uint32_t grWideVer_[hrgpu::kWideSlots] = {};
  int grSrcSlot_ = -1;
  uint32_t grSrcVer_ = 0;
  mutable std::mutex grShotMu_;
  std::vector<uint8_t> grShot_;
  uint32_t grShotW_ = 0, grShotH_ = 0;
  uint64_t grTris_ = 0, grMats_ = 0, grUploads_ = 0, grSegs_ = 0, grMaskCheck_ = 0;
  void grMarkDirty(uint32_t idx) {
    grDirty_[((idx >> 14) << 6) | ((idx & (VRAM_WIDTH - 1)) >> 4)] = 1;
  }
  // Whether replay may run now (available, wanted, nothing that needs the
  // CPU shadow), and the switch (game thread, between primitives).
  bool grAllowed() const;
  void grSync();
  void grSwitch(bool on);
  // Sends the dirty tiles of a VRAM rectangle (inclusive; wraps) as Upload ops.
  void grUpload(int x0, int y0, int x1, int y1);
  void grNewSegment();
  void resetHiResTags();
  // Fills a stale block with its VRAM word, so a polygon edge drawn into it
  // keeps the pixel's 1x colour around it.
  void materializeHiRes(uint32_t idx);
  // A triangle (already wound counter-clockwise: area > 0) into the shadow
  // buffer: the same rules as the 1x rasterizers, at N x N samples per pixel.
  struct HiResTri {
    Vertex v[3];
    TexCoord t[3];
    Color24 c[3];
    Color16 flat; // untextured, unshaded
    bool textured, gouraud, raw, blend;
    uint16_t tpage, clut;
    // Clean geometry (setPreciseGeometry): each vertex in 16.16 target
    // pixels, its unsqueezed X's fraction (for the wide pass) and its
    // depth (> 0). Drawn with sub-pixel edges and perspective-correct UV.
    // (A vertex without data has its whole pixel here, fraction 0x8000;
    // persp: every vertex has its depth, so the UV is perspective-correct.)
    bool precise = false, persp = false;
    int32_t px[3]{}, py[3]{};
    uint16_t fox[3]{}, z[3]{};
    // 1/z of each vertex in GTE camera units (a room replacement is drawn:
    // the polygon is tested against its depth), when every vertex's
    // projection is known.
    bool hasIz = false;
    float iz[3]{};
    // Texture replacement (texture_replace.h): sampled instead of VRAM;
    // repU0/repV0 are the texel position of the source's corner in the page.
    const texrep::Replacement *rep = nullptr;
    int repU0 = 0, repV0 = 0;
  };
  void hiResTriangle(const HiResTri &tri);
  // GPU replay: a polygon's display-only N x pass, recorded for the GPU.
  void grTriangle(const HiResTri &tri);
  struct GrTimer;
  struct GrGeom { // a polygon's corners in 1/S sample, wound as the raster wants
    Vertex a, b, c;
    int S = 1;
    HiResTri swapped;
    const HiResTri *tri = nullptr; // the caller's, or `swapped`
  };
  bool grGeometry(const HiResTri &in, GrGeom &g) const; // false: nothing to draw
  hrgpu::Vert grVert(const GrGeom &g) const;
  uint32_t grWindow() const;
  // Under the queue's lock: starts over after an overflow; sends the VRAM a
  // polygon (a CLUT) reads.
  void grCatchUp();
  void grTexture(const HiResTri &tri);
  void grClut(uint32_t depth, uint16_t clut);
  // The shadow pass of `tri` as a worker job (state taken now).
  void shadowQueueTri(const HiResTri &tri);
  // Swaps vertices 1 and 2 with their attributes (the winding).
  static void swapWinding(HiResTri &t);
  // Runs a polygon's shadow pass (when on and true colour is off) and arms
  // the re-tag for its 1x pass; the returned guard disarms it.
  struct RetagGuard {
    bool &flag;
    ~RetagGuard() { flag = false; }
  };
  bool hiResActive() const { return hrScale_ > 1 && !trueColor_; }
  void composeHiRes(const DisplayState &ds, std::vector<uint8_t> &rgb, uint32_t &w,
                    uint32_t &h) const;
  // Where a shadow pass draws: rows of samples, a clip rectangle in samples
  // (inclusive), whether blocks are tagged against VRAM (the VRAM-shaped
  // shadow), and the VRAM position of the target's 1x pixel (0,0) for the
  // dither pattern.
  struct RasterTarget {
    Color16 *pix;
    size_t stride, rows;
    int clipX0, clipY0, clipX1, clipY1;
    bool tags;
    int dOffX, dOffY;
  };
  // The draw state a shadow pass reads, taken when its polygon is
  // submitted (the worker's jobs carry theirs).
  struct RasterEnv {
    const Color16 *vram = nullptr; // textures, CLUTs, tag checks
    uint16_t *tags = nullptr;      // the VRAM-shaped shadow's tags
    Color16 *hrBase = nullptr;     // ... and its samples
    int n = 1;
    bool maskCheck = false, dither = false, hrDither = false, texFilter = false, matOnly = false;
    uint16_t maskSet = 0;
    int blendMode = 0;
    int wmx = 0, wmy = 0, wox = 0, woy = 0; // E2 texture window (mask, offset & mask)
    int rawOx = 0, rawOy = 0;               // ... and the offsets as set
    bool live = true; // the game thread's own pass (a room's depth may apply)
    // A shadow worker draws only the rows of 1x pixels y % bandK == bandId
    // (a block lies in one row: its tag, its samples and its materialising
    // belong to one band).
    int bandK = 1, bandId = 0;
  };
  RasterEnv liveEnv() const;
  void rasterShadow(const HiResTri &tri, const RasterTarget &t, const RasterEnv &env);
  // Texture dump and replacement (runtime/gpu/texture_replace.h): the
  // sources the game uploaded or copied, and what the primitive being drawn
  // samples (texLookup).
  texrep::Tracker texSrc_;
  struct TexUse {
    const texrep::Replacement *rep = nullptr;
    int u0 = 0, v0 = 0;
    bool drawn = false;
    uint64_t tex = 0;            // the texture key (0: no source)
    int sx = 0, sy = 0, sw = 0, sh = 0; // its source (VRAM words)
  } texUse_;
  // Model replacement (runtime/gpu/model_replace.h). A polygon of a weapon
  // the pack replaces: draws the replacement at the first of its polygons
  // in an ordering table, and leaves the original out of the display-only
  // targets (true). False: not a replaced model's, or its transform is
  // unknown (the original draws).
  bool modelPoly(const HiResTri &tri);
  // A polygon of a character (SHP) the pack replaces (model_replace.h):
  // the same, for the SHP block in RAM whose vertices it projects.
  bool charPoly(const HiResTri &tri);
  bool suppressModelPoly(const HiResTri &tri); // leave the original out of the display passes
  // A polygon of a room (MPD) the pack replaces: the first of a frame draws
  // the replacement room with the camera's GTE state; every polygon of the
  // room's geometry (its corners are in the room's vertex set) is left out.
  bool roomPoly(const HiResTri &tri);
  struct RoomBind {
    std::shared_ptr<modelrep::Room> room; // the pack room whose section is in RAM
    std::unordered_set<uint64_t> keys;    // the pack's room keys
    uint32_t checked = 0, next = 0;       // VBlanks: last check, next search
    modelrep::RoomScan scan;              // the search for the section, a slice a VBlank
    uint32_t drawn = ~0u;                 // the VBlank its replacement was drawn
    uint32_t lastHit = 0, bound = 0;      // the last room polygon seen; when it was bound
    modelrep::gtecap::Snap cam;           // the camera state it was drawn with
    std::vector<uint8_t> groupDrawn;      // per group: drawn this VBlank (hasGroups packs)
    std::vector<uint8_t> curSeen;         // per group: a polygon submitted in this picture
    std::vector<uint8_t> seen1;           // ... in the picture before
    std::vector<uint64_t> ownIds;         // GTE states (gtecap ids) of moving groups drawn in this picture
    uint32_t cameraMiss = 0;              // pictures in a row whose first polygon was refused as the camera (headers disagree: the rule is dropped)
    uint32_t missPic = ~0u;               // the picture (pictureSeq_) last counted in cameraMiss
    std::vector<uint8_t> hdrOk;           // per group: a polygon's GTE state equalled its header (the game writes this group's header)
    bool anyHdrOk = false;
    uint32_t pic = ~0u;                   // pictureSeq_ of the picture being drawn
    uint32_t lastPlaced = 0;              // the VBlank of the last polygon placed
    uint64_t warnedKey = 0;               // the room whose pack group ids were checked
    bool ungroupedDrawn = false;          // the group-less meshes (or a whole pack room) drawn this picture
    std::vector<uint16_t> scratch;
    // Polygons the game animates in RAM (scrolling UVs): left to the original.
    modelrep::RoomAnim anim;
    uint32_t animAt = 0;                  // the VBlank of the last sample
    uint32_t animBound = 0;               // the VBlank this room's tracking began
    const modelrep::Model *maskModel = nullptr; // the pack room the mask was made for
    uint32_t maskVersion = ~0u;           // RoomAnim::version it was made at
    std::shared_ptr<const modelrep::TriMask> mask; // null: nothing animated
  } roomBind_;
  struct ModelInst {
    uint64_t key = 0;
    uint32_t blk = 0; // a character's SHP block (RAM offset); 0: a weapon
    uint64_t idLo = 0, idHi = 0; // a character's GTE states (gtecap ids)
    struct Bone {
      bool ok = false; // its own GTE state was found (else the anchor's)
      bool hidden = false; // a character's bone with geometry not drawn
      double r[9] = {}, t[3] = {}; // model space -> camera: r * m + t
      uint64_t snap = 0;           // the GTE state (gtecap::Snap::id)
      bool claimed = false;        // unresolved: snap is its first polygon's
    };
    std::shared_ptr<const modelrep::TriMask> skip; // a room: triangles left to the original (animated polygons)
    bool vcol = false;       // a room: the mesh's vertex colours, no view shading
    int group = -2;          // a room: draw only the meshes of this group (-2: all)
    int phase = 0;           // a room: 1 only its opaque meshes, 2 only its blended ones, 0 both
    std::vector<Bone> bones; // per game bone
    int anchor = 0;          // the bone rigid meshes follow
  };
  std::vector<ModelInst> modelDrawn_; // drawn in this ordering table
  struct WepCache {
    std::shared_ptr<modelrep::Wep> wep; // null: not found (yet)
    uint32_t retry = 0;                 // the VBlank to search RAM again
  };
  std::unordered_map<uint64_t, WepCache> wepCache_;
  // Characters: the SHP blocks found in RAM (checked again each second).
  struct ShpEntry {
    std::shared_ptr<modelrep::Shp> shp;
    std::unordered_map<uint64_t, int16_t> vmap; // input vector -> bone (-1: several)
    std::vector<int> groupPos;                  // per bone: its group's place
    uint32_t checked = 0;                       // the VBlank it was last checked
    double acc[3] = {0, 0, 0};                  // its polygons' colour (this frame)
    uint32_t accN = 0;
    Color24 light{128, 128, 128};
    // The last live frame (the GTE projected it): its polygons' screen
    // words and instances, redrawn while the game is paused.
    uint32_t liveVblank = ~0u;
    std::unordered_set<uint32_t> words;
    struct Last {
      ModelInst inst;
      modelrep::gtecap::Snap snap;
      Color24 light;
      int blend;
    };
    std::vector<Last> lastInsts;
  };
  std::vector<ShpEntry> shps_;
  struct ShpSearch {
    uint32_t next = 0, backoff = 0;
  };
  std::unordered_map<uint64_t, ShpSearch> shpSearch_; // per texture key
  uint32_t shpSearchVblank_ = ~0u;                     // one RAM search per VBlank
  uint64_t modelInst_ = 0, modelPolys_ = 0, modelMiss_ = 0;
  bool hrMaterializeOnly_ = false; // rasterShadow: only make blocks current
  // blend: -1 opaque, else the GPU's semi-transparency mode (a fading
  // character's polygons).
  void drawModel(const modelrep::Model &m, const ModelInst &inst,
                 const modelrep::gtecap::Snap &s, Color24 light, int blend = -1);
  // `shared`: the model's z-buffer is kept there (a room; see roomZ_).
  void rasterModel(const modelrep::Model &m, const ModelInst &inst,
                   const modelrep::gtecap::Snap &s, Color24 light, const RasterTarget &t,
                   bool squeezed, double xOff, double yOff, int blend,
                   modelrep::depth::Buffer *shared = nullptr);
  // The replacement room's depth in each target it was drawn into (the N x
  // shadow, the wide slots): later primitives of the same VBlank are tested
  // against it, so a pillar replaced by the pack hides Ashley behind it and
  // not the one in front. Only the shadows: 1x VRAM is the game's own.
  std::vector<modelrep::depth::Buffer> roomZ_;
  modelrep::depth::Buffer &roomZFor(const void *target);
  const modelrep::depth::Buffer *roomZLive(const void *target) const;
  // A buffer is live in the VBlank it was made, for the room still bound
  // (a room change, an unbind, a reset or a loaded state leaves none). A
  // frame whose lists split across a VBlank loses the test for the rest of
  // it: the room is drawn again in the new VBlank (see the notes).
  bool roomZIsLive(const modelrep::depth::Buffer &b) const {
    return b.vblank == vblanks_ && roomBind_.room && b.key == roomBind_.room->key;
  }
  void roomZDrop() { // the buffers and the room's drawn-this-frame mark are void
    for (auto &b : roomZ_)
      b.vblank = ~0u;
    roomBind_.drawn = ~0u;
    roomBind_.curSeen.clear(); // (no carried groups after a load, unbind, change or reset)
    roomBind_.seen1.clear();
    roomBind_.ownIds.clear();
    roomBind_.cameraMiss = 0;
    roomBind_.missPic = ~0u;
    roomBind_.hdrOk.clear();
    roomBind_.anyHdrOk = false;
    roomBind_.groupDrawn.clear();
    roomBind_.cam = {};
    roomBind_.scan = {}; // a partial RAM scan restarts (a state load or reset changed RAM)
  }
  bool roomZAny() const { // a room was drawn this picture
    for (const auto &b : roomZ_)
      if (roomZIsLive(b))
        return true;
    return false;
  }
  void primDepth(HiResTri &tri) const; // fills tri.iz from the GTE captures
  // A draw path is drawing texUse_.rep (counts the primitive once).
  void texRepDrawn() {
    if (!texUse_.drawn) {
      texUse_.drawn = true;
      ++texDrawn_;
    }
  }
  uint32_t texDrawGen_ = 0;
  int texArea_[4] = {-1, -1, -1, -1};
  bool texDrawHits_ = false;
  uint64_t texLookups_ = 0, texFound_ = 0, texReplaced_ = 0;
  uint64_t texCovered_ = 0, texHit_ = 0, texDrawn_ = 0;
  // The words of the CPU-to-VRAM upload in progress as the game sent them
  // (before the mask bits): a source's key is their hash.
  std::vector<uint16_t> texUpload_;
  // An upload or copy destination became a source. `words` (stride apart):
  // the data as sent; null: VRAM's words there.
  // `hash` (if given): the source's hash itself (a copy of a whole source).
  void texSource(int x, int y, int w, int h, const uint16_t *words = nullptr, size_t stride = 0,
                 const uint64_t *hash = nullptr);
  // A drawing primitive (opcode 0x20-0x7F) may draw over sources.
  void texDrawCheck(uint32_t opcode);
  // A textured primitive samples [uLo,uHi] x [vLo,vHi] of `tpage` through
  // `clut`: dumps its key (if on) and sets texUse_ (null: no replacement).
  void texLookup(uint16_t tpage, uint16_t clut, int uLo, int uHi, int vLo, int vHi);
  // A textured sprite with a replacement into the N x shadow.
  void shadowSpriteRep(const Vertex &v, int w, int h, int uBase, int vBase, bool raw, bool blend,
                       int cR, int cG, int cB);
  // A polygon's display-only passes: the N x shadow and the wide buffer.
  bool shadowActive() const { return hiResActive() || wideActive(); }
  void shadowTriangle(const HiResTri &tri);

  // Widescreen (setWidescreen). wsW_ is the wide logical width, wsM_ the
  // margin on each side ((wsW_ - 320) / 2).
  int wsW_ = 320, wsM_ = 0;
  bool wideActive() const { return wsW_ > 320 && !trueColor_; }
  // GTE tags of the primitive being drawn: whether all its vertices came
  // from the GTE, and each vertex (VRAM position) with its unsqueezed X.
  bool tagging_ = false, tagOverlay_ = false, prim3D_ = false;
  // Whether a vertex of the 3D primitive was projected squeezed (only those
  // make a frame wide); setPillarbox's state.
  bool primSqueezed_ = false, pillarbox_ = false;
  std::atomic<bool> cutscene_{false};
  uint8_t primClass_ = 1; // the overlay's class: 0 none, 1 2D, 2 3D
  std::vector<uint8_t> cls_; // per VRAM pixel, while the overlay is on
  struct WideVert {
    int32_t x, y, ox;
  };
  WideVert wideMap_[4]{};
  int wideMapN_ = 0;
  // Clean geometry: whether every vertex of the polygon has its sub-pixel
  // data, and each vertex (VRAM position) with it.
  bool primPrecise_ = false;
  uint32_t vblanks_ = 0; // onVBlank calls (diagnostics)
  uint32_t pictureSeq_ = 0;     // display-start changes (GP1 05): one per picture the game draws
  uint32_t pictureSeqVblank_ = 0; // the VBlank of the last one
  void bumpPicture() {
    ++pictureSeq_;
    pictureSeqVblank_ = vblanks_;
  }
  uint32_t wideLines3D_ = 0, wideLines2D_ = 0; // wide-pass line segments by class
  // Snow wrap: matching rectangles (flat, translucent, <= 2x2) drawn into each
  // wide slot this frame / in its previous frame; the wrap needs a snowfall's worth.
  bool edgeWrap_ = true;
  uint32_t edgeWrapped_ = 0; // copies drawn since the last [wide] edge-wrap line
  struct PreciseVert {
    int32_t x, y;
    gtetag::Precise p;
  };
  PreciseVert precMap_[4]{};
  int precMapN_ = 0;
  // gtetag on for widescreen, the overlay or an internal resolution (Clean
  // geometry); tagging_ follows it.
  void updateTagging();
  // Classifies a primitive from its vertex words (`sext11`: lines sign-
  // extend 11 bits, polygons and sprites 16).
  // `addr`: the polygon's RAM address in a DMA list (0: none), for
  // packetTags_.
  void classify(const uint32_t *words, int count, bool sext11 = false, uint32_t addr = 0);
  void lineNeighbour(uint32_t opcode, uint32_t cmdWord, const uint32_t *words);
  uint32_t sphereSpans_ = 0; // lines recovered by lineNeighbour (diagnostics)
  // Packets the game draws again without projecting them (the field under
  // the COMMAND menu is a frozen ordering table): a polygon found 3D is
  // remembered by its RAM address with its vertex words and unsqueezed X, and
  // a later polygon at that address with the same words is the same 3D
  // polygon however old its GTE tags are. Polygons only (exact address and
  // words, so a HUD polygon can't match by chance).
  struct PacketTag {
    uint32_t addr = 0;
    uint8_t n = 0;
    bool squeezed = false;
    uint32_t words[4]{};
    int32_t orig[4]{};
    bool hasP = false; // Clean geometry: each vertex's sub-pixel data
    gtetag::Precise p[4]{};
  };
  std::vector<PacketTag> packetTags_;
  static constexpr int kPacketTagBits = 15;
  uint32_t gp0Addr_ = 0; // the RAM address of the GP0 word being written (DMA lists)
  uint32_t cmdAddr_ = 0; // ... of the current command's first word
  void notDrawn() {
    primClass_ = 0;
    prim3D_ = primSqueezed_ = primPrecise_ = false;
    wideMapN_ = precMapN_ = 0;
  }
  // The wide buffers, one per displayed 320-wide buffer (keyed by its VRAM
  // origin; allocated once by setWidescreen/setInternalRes, never resized
  // while the VBlank thread may read them).
  static constexpr int kWideSlots = hrgpu::kWideSlots;
  static constexpr int kWideRows = hrgpu::kWideRows;
  // VBlanks since the display last changed buffers.
  std::atomic<int> sinceFlip_{0};
  // VBlanks a stale slot keeps the last picture on show for at most.
  static constexpr int kWideHold = 20;
  struct WideSlot {
    std::atomic<uint32_t> key{0}; // 0x80000000 | y << 16 | x while in use
    std::atomic<uint32_t> n3d{0}; // squeezed 3D primitives since it was last hidden
    // Sprites copied from a wide slot's picture (framebuffer effects: the
    // COMMAND menu's crossfade, the MAP fade) since it was last hidden.
    std::atomic<uint32_t> ncopy{0};
    // Drawn while a full-screen menu was up (setPillarbox): shown as the
    // centre 4:3 of the wide picture, not the wide picture.
    std::atomic<bool> p43{false};
    uint32_t used = 0;            // LRU (game thread)
    bool shown = false;           // the display has shown it (game thread)
    // Covered edge to edge by a full-width layer (a fill, a flat rectangle
    // or a backdrop) since it was allocated: an offscreen buffer (the glow's
    // at (704,256)) then has no stale margins and may be sampled wide.
    bool cleared = false;
    // The frame in this buffer before the current one was shown wide.
    bool wasWide = false;
    // The high-res pass just moved between the CPU and the GPU (or started
    // over there), so this buffer's picture is missing or half drawn: while
    // above 0 the display keeps its last picture. The snapshot counts it
    // down; a new frame into the buffer ends it.
    std::atomic<int> hold{0};
    // The CPU pass's picture (the GPU replay draws into its own atlas
    // instead: hr_gpu.h).
    std::vector<Color16> pix;     // (wsW_ * N) x (kWideRows * N)
  };
  std::array<WideSlot, kWideSlots> wide_;
  int snowRects_[kWideSlots] = {}, snowPrev_[kWideSlots] = {};
  uint32_t wideClock_ = 0;
  int curSlot_ = -2; // the draw area's slot: -1 none, -2 not looked up yet
  int wholeSlot_ = -1; // the slot of the last whole-buffer draw area (currentSlot)
  // The last window (draw area smaller than a buffer) drawn into; empty: none.
  int winX1_ = 1, winY1_ = 1, winX2_ = 0, winY2_ = 0;
  void configureWide();
  int currentSlot();
  RasterTarget wideTarget(int slot) const;
  // GPU replay of the wide buffers (hr_gpu.cpp).
  struct GrRect { // in the slot's 1x pixels
    enum Src { Flat, Texture, Vram, Slot } src = Flat;
    int x = 0, y = 0, w = 0, h = 0;
    uint32_t colour = 0;         // r | g << 8 | b << 16
    bool blend = false, raw = false;
    bool masked = true;          // E6's mask setting applies (not to fills, copies)
    int u = 0, v = 0;            // Texture: texel; Vram: its position; Slot: its 1x pixel
    uint16_t clut = 0;
    int slot = 0;                // Slot: the source
  };
  int grWideW() const;
  void grWideOp(int slot, hrgpu::Vert v, int x0, int y0, int x1, int y1, bool blend);
  void grWideTriangle(int slot, const HiResTri &tri, const RasterTarget &t);
  // `cx0`..: the clip in the slot's samples (inclusive).
  void grWideRect(int slot, const GrRect &r, int cx0, int cy0, int cx1, int cy1);
  // Every wide buffer's picture is stale until it is drawn again.
  void wideHold();
  // The wide X of a 1x vertex (VRAM coordinates) in `slot`'s 1x columns.
  int wideX(int slot, int x, int y) const;
  // HUD anchoring (user decision, 2026-12-07): the shift of a 2D piece with
  // this bounding box (VRAM coordinates) in `slot`: -wsM_ for the left HUD
  // corners, +wsM_ for the right ones, 0 for anything centred.
  // `corners`: also the bottom corners (not for sprites: message text).
  int hudShift(int slot, int x0, int y0, int x1, int y1, bool corners = true) const;
  bool primSprite_ = false;
  bool partialArea(int slot) const;
  int primShift(int slot) const;
  // A 2D layer across the whole 4:3 picture (a backdrop, a fade, an
  // offscreen buffer's clear): it covers the wide picture edge to edge.
  bool fullWidth2D(int slot) const;
  void markCleared(int slot);
  // The wide column of 1x column `x` (VRAM) for such a layer: 0..320 maps
  // onto 0..wsW_.
  int layerX(int slot, int x) const;
  int primX0_ = 0, primY0_ = 0, primX1_ = 0, primY1_ = 0; // the primitive's box
  void onDisplayArea(uint32_t oldX, uint32_t oldY);
  // A cleared slot for the buffer with this key (the least recently shown).
  int allocSlot(uint32_t key);
  void wideTriangle(const HiResTri &tri);
  void wideBlock(const RasterTarget &t, int X, int Y, Color16 fg, bool blend);
  void wideRectRep(const RasterTarget &t, int X0, int Y0, int w, int h, int uBase, int vBase,
                   bool blend, bool raw, int cR, int cG, int cB);
  void wideRect(const Vertex &v, int w, int h, bool textured, bool blend, bool raw,
                Color16 flat, int cR, int cG, int cB, int uBase, int vBase, uint16_t clut);
  void wideLine(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, bool gouraud,
                bool blend);
  void wideFill(int x, int y, int w, int h, Color16 c);
  void wideBlit(int x, int y, int w, int h); // 1x VRAM -> wide (uploads, copies)
  // The slot whose 320-wide buffer holds the VRAM rectangle, or -1.
  int slotHolding(int x, int y, int w, int h) const;
  bool slotWide(int slot) const {
    return wide_[slot].n3d.load(std::memory_order_relaxed) > 0 ||
           wide_[slot].ncopy.load(std::memory_order_relaxed) > 0;
  }
  // A 15-bit sprite textured from a wide slot (the framebuffer as a
  // texture): drawn from that slot's wide picture. False: not such a sprite.
  bool wideFramebufferRect(int dst, const Vertex &v, int w, int h, bool blend, bool raw,
                           int cR, int cG, int cB, int uBase, int vBase);
  // The snapshot's wide slot for `ds`, or -1 (4:3).
  int wideShown(const DisplayState &ds) const;
  void buildWideFrame(const DisplayState &ds, int slot, HiResFrame &f) const;
  // Counts a stale slot's hold down; true while the display keeps its picture.
  bool wideHeld(int slot);
  // A black 2D page (credits, text) keeps the side margins black: see .cpp.
  bool blackPage(const DisplayState &ds, int rows) const;
  void blackPageMargins(HiResFrame &f) const;
  void tintOverlay(const DisplayState &ds);

  bool maskCheck_ = false;
  uint16_t maskSet_ = 0; // 0x8000 when E6 bit 0 is set

  // Rasterize a solid monochrome triangle (`c24`: its colour before the
  // cut to 15 bits, for true colour)
  void rasterizeTriangle(Vertex v0, Vertex v1, Vertex v2, Color16 c, Color24 c24,
                         bool blend);

  // Sample a single texel from VRAM (texture page + CLUT). raw==0 = transparent.
  Color16 sampleTexel(int u, int v, uint16_t tpage, uint16_t clut) const;

  // Rasterize a textured triangle
  void rasterizeTexturedTriangle(Vertex v0, Vertex v1, Vertex v2, TexCoord t0,
                                 TexCoord t1, TexCoord t2, Color24 color,
                                 uint16_t clut, uint16_t tpage,
                                 bool isRaw, bool blend);

  // Rasterize a gouraud-shaded triangle (per-vertex color interpolation)
  void rasterizeGouraudTriangle(Vertex v0, Vertex v1, Vertex v2,
                                Color24 c0, Color24 c1, Color24 c2,
                                bool blend);

  // Rasterize a gouraud-shaded textured triangle
  void rasterizeGouraudTexturedTriangle(Vertex v0, Vertex v1, Vertex v2,
                                        TexCoord t0, TexCoord t1, TexCoord t2,
                                        Color24 c0, Color24 c1, Color24 c2,
                                        uint16_t clut, uint16_t tpage,
                                        bool isRaw, bool blend);

  // Helper methods for rasterization (to be implemented)
  void drawSolidPoly(bool quad);
  void drawTexturedPoly(bool quad, bool blend, bool raw);
};

} // namespace ps1::gpu
