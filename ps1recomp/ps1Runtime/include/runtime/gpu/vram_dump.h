#pragma once

// ps1Runtime -- VRAM dump
// Full 1024x512 VRAM as a P6 PPM, the regression contract tools/smoke_test.py
// reads for game bring-up and the lockstep `shot` command writes.

#include <runtime/gpu/gpu.h>
#include <vector>

namespace ps1::gpu {

/// Write VRAM (ABGR1555, 5-bit channels scaled to 8) to `path`; false when the
/// file cannot be opened.
bool writeVramPpm(const GPU &gpu, const char *path);

/// Visible size of the display from GP1(0x08) (320x240 until the game sets a
/// mode) -- the presenter and the display dump agree on it.
void displaySize(const GPU &gpu, uint32_t &w, uint32_t &h);
void displaySize(const DisplayState &ds, uint32_t &w, uint32_t &h);
/// True in a 480-line interlaced mode (GPUSTAT bits 19 and 22, once the game
/// has set a mode): its lines are half as tall on the TV (display_layout.h).
bool displayLines480(const DisplayState &ds);

/// The displayed image as RGB888, `w` x `h`, read from `vram` at the display
/// area: 15-bit pixels, or packed 24-bit (GPUSTAT bit 21, used by MDEC movies).
void composeDisplay(const GPU &gpu, const Color16 *vram, std::vector<uint8_t> &rgb,
                    uint32_t &w, uint32_t &h);
/// The same for a display state captured with `vram` (the presenters pass
/// GPU::displayStateSnapshot() with getDisplayVRAM()).
void composeDisplay(const DisplayState &ds, const Color16 *vram, std::vector<uint8_t> &rgb,
                    uint32_t &w, uint32_t &h);

/// What the window shows for the last VBlank snapshot: the true-colour
/// picture when true colour drew it (GPU::setTrueColor), else composeDisplay
/// of the snapshot. `vram` is scratch space; `ds` is the snapshot's state.
void composeDisplaySnapshot(const GPU &gpu, std::vector<Color16> &vram, DisplayState &ds,
                            std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h);
/// What a presenter shows: composeDisplaySnapshot's picture (`scale` 1), or
/// the snapshot's internal-resolution picture when it has one (`scale` N,
/// `w` x `h` N x the logical size; GPU::setInternalRes). The layout and the
/// screen filters go by the logical size, `w / scale` x `h / scale`.
/// With the Downsample setting (FilterSettings::downsample) on, the N x
/// picture comes back box-averaged to the logical size, `scale` 1.
void composePresentSnapshot(const GPU &gpu, std::vector<Color16> &vram, DisplayState &ds,
                            std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h,
                            uint32_t &scale);

/// Supersampling: box-averages an RGB888 picture `w` x `h` (both whole
/// multiples of `n`) down by `n` in place, to (w/n) x (h/n). Each output
/// pixel is the rounded mean of its n x n block, so a block of one colour
/// (2D sprites and text drawn at N x) comes back exactly. `n` <= 1: no-op.
void downsampleRgb(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, uint32_t n);

/// Write the displayed image (composeDisplay of live VRAM, or its true-colour
/// picture when true colour is on) as a P6 PPM. Game thread only.
bool writeDisplayPpm(const GPU &gpu, const char *path);
/// The same for the last VBlank snapshot (GPU::copyDisplaySnapshot): exactly
/// what the window presents.
bool writeDisplaySnapshotPpm(const GPU &gpu, const char *path);

} // namespace ps1::gpu
