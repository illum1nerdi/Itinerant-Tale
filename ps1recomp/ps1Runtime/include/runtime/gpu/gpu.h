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

#include <string>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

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

/**
 * @brief PS1 GPU state machine + 1024x512 VRAM + draw/display environment.
 *
 * Owns the entire GPU side of the system: GP0/GP1 command parsing, primitive
 * rasterisation into VRAM, drawing-area and texture-window registers, and
 * the per-frame display-region snapshot consumed by the OpenGL renderer.
 */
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
  void processLinkedList(uint32_t startAddr, const uint8_t *ram);

  // Read GPU response (GPUREAD)
  uint32_t readGPUREAD();

  // Read GPU Status Register (GPUSTAT)
  uint32_t readGPUSTAT() const;

  // Get a pointer to the 1024x512 VRAM framebuffer (live -- game thread writes here)
  const Color16 *getVRAM() const { return vram_.data(); }

  // Host display option: ignore the game's dither bit (set from the UI
  // thread while the game thread draws).
  void setDedither(bool on) { dedither_ = on; }
  bool dedither() const { return dedither_; }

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
  Color16 applyBlend(Color16 fg, Color16 bg);

private:
  // VRAM buffer (live -- game thread writes here)
  std::vector<Color16> vram_;

  // Display snapshot buffer (read by renderer at frame time)
  std::vector<Color16> displayVram_;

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
  std::atomic<bool> dedither_{false};
  uint8_t blendMode_; // 0: B/2+F/2, 1: B+F, 2: B-F, 3: B+F/4
  // Current texture page from the last GP0(0xE1) draw-mode command. Sprites
  // (GP0 0x64-0x7F) carry no tpage word of their own and sample from this.
  uint16_t currentTexpage_;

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
  // texture-modulated primitives only). `stp` is bit 15 of the result.
  Color16 shade(int r, int g, int b, int x, int y, bool dither, uint16_t stp = 0) const;
  // Writes a drawn pixel, honouring the E6 mask settings: never over a pixel
  // whose bit 15 is set when checking, and bit 15 forced on when setting.
  void plot(uint32_t idx, Color16 c) {
    if (maskCheck_ && (vram_[idx].raw & 0x8000))
      return;
    c.raw |= maskSet_;
    vram_[idx] = c;
  }
  bool maskCheck_ = false;
  uint16_t maskSet_ = 0; // 0x8000 when E6 bit 0 is set

  // Rasterize a solid monochrome triangle
  void rasterizeTriangle(Vertex v0, Vertex v1, Vertex v2, Color16 c,
                         bool blend);

  // Sample a single texel from VRAM (texture page + CLUT). raw==0 = transparent.
  Color16 sampleTexel(int u, int v, uint16_t tpage, uint16_t clut) const;

  // Rasterize a textured triangle
  void rasterizeTexturedTriangle(Vertex v0, Vertex v1, Vertex v2, TexCoord t0,
                                 TexCoord t1, TexCoord t2, Color16 color,
                                 uint16_t clut, uint16_t tpage, bool isRaw,
                                 bool blend);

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
