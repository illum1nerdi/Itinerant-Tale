#pragma once
// Vagrant Story text encoding <-> editable UTF-8 with {tags}, and the
// translation-pack file format (tools/dump_text.py writes it; the format is
// described there). Pure functions, no game state: unit-tested in
// ps1Test/runtime/test_vs_text_codec.cpp.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vs_text {

constexpr uint8_t kTerminator = 0xE7;

/// Bytes for `text` (no terminator). With `sp` != 0 a plain space is the
/// {space:sp} gap (0xFA sp) dialogue uses between words. Returns false and
/// sets `err` on an unknown character or tag.
bool encode(std::string_view text, int sp, std::vector<uint8_t> &out, std::string *err = nullptr);

/// Text for `data` (no terminator); every byte that is not a known glyph or
/// code becomes {xNN}, so encode(decode(b)) == b.
std::string decode(const uint8_t *data, size_t n, int sp);

/// The {space:N} width a string uses between words (6 for dialogue), else 0.
int wordSpace(const uint8_t *data, size_t n);

/// FNV-1a 64 of the encoded string (the pack's match key).
uint64_t fnv64(const uint8_t *data, size_t n);

struct PackEntry {
  std::string id;          // "<file>:<block>:<index>"
  uint64_t fnv = 0;        // original's key
  bool hasFnv = false;
  int sp = 0;              // word-space mode for both lines
  std::string original;    // '<' line (reference only)
  bool hasOriginal = false;
  std::string text;        // '>' line: the translation
  bool hasText = false;
};

/// Entries of one dump/pack file ("@id fnv=... sp=N", "<orig", ">text").
std::vector<PackEntry> parsePack(std::string_view file);

} // namespace vs_text
