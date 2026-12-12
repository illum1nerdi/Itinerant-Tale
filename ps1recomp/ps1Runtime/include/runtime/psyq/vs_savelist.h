#pragma once
// Vagrant Story: one save list of 50 slots over 10 card files
// (src/psyq/vs_savelist.cpp).

#include "runtime/input/input.h"

#include <cstdint>

namespace ps1::psyq::savelist {

constexpr int kCards = 10; // card1.mcd .. card10.mcd, 5 saves (slots) each

/// The list is on (flag "savelist"; [game] save_list = "list").
bool on();

/// Puts card file `index` (0-based) in port 1 and returns it; nullptr when
/// that file can't be used. A missing file is a formatted card, written to
/// disk with the first save on it.
input::MemoryCard *mount(input::InputController *in, int index);

/// The card file now in port 1 (0-based).
int mounted();

/// The decoded, checked 0x80-byte info frame (vs_SaveInfoFrame) of save file
/// `file` (1..5) on `c`; false if it is missing or bad (vs_chest.cpp).
bool readSaveInfo(const input::MemoryCard &c, int file, uint8_t out[0x80]);

/// on() and every address the list needs ported on this release (always on
/// the base release): the list is really running, so card files 1..10 are in use.
bool active();

} // namespace ps1::psyq::savelist
