#pragma once

// ps1Runtime -- the player's settings file (settings.toml), written by the
// host's menus (First Boot, Settings).
//
// Where: beside the memory-card folder, like last_played.log and
// bug_reports/ (memcards/../settings.toml); PS1_SETTINGS names another file.
//
// Layering, lowest first:
//   1. built-in defaults;
//   2. the game config's [input.controls];
//   3. controls.toml (hand-edited bindings and options,
//      configs/controls.example.toml);
//   4. settings.toml: what the menus chose. It uses controls.toml's own
//      sections and key names ([display] scaling, [menus] confirm, ...), so
//      the same parsers read it, and a key here wins over controls.toml;
//   5. the command line and PS1_* environment variables, which are never
//      written back.
//
// The file holds only what a menu set (what the player changed, never a
// value that came from controls.toml, the command line or PS1_*), plus
// [setup] first_boot_done. Hand-added bool, integer, float and string keys
// are kept when it saves; arrays and nested tables are not (load() warns),
// so bindings belong in controls.toml.
//
// Pure file logic (no SDL), unit-tested in test_settings.cpp.

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ps1 {

class SettingsFile {
public:
  using Value = std::variant<bool, int64_t, double, std::string>;

  SettingsFile() = default;
  explicit SettingsFile(std::filesystem::path path) : path_(std::move(path)) {}

  /// Reads the file. A missing file is not an error (no settings yet): true,
  /// empty. A malformed file: false, `err` says why, and nothing is loaded
  /// (a later save() then replaces it).
  bool load(std::string &err);
  /// Parses TOML text (tests, and load()). Same rules as load().
  bool loadText(const std::string &text, std::string &err);

  /// Writes every value, through a temporary file renamed over the old one,
  /// so a crash mid-write never leaves half a file. Creates the folder.
  bool save(std::string &err) const;
  /// The file's text as save() writes it.
  std::string text() const;

  const std::filesystem::path &path() const { return path_; }
  void setPath(std::filesystem::path p) { path_ = std::move(p); }
  /// Whether the file existed when load() last ran.
  bool existed() const { return existed_; }

  bool has(const std::string &section, const std::string &key) const;
  std::optional<Value> get(const std::string &section, const std::string &key) const;
  bool getBool(const std::string &section, const std::string &key, bool fallback) const;
  double getNumber(const std::string &section, const std::string &key, double fallback) const;
  std::string getString(const std::string &section, const std::string &key,
                        const std::string &fallback) const;

  void set(const std::string &section, const std::string &key, Value v);
  void erase(const std::string &section, const std::string &key);
  bool empty() const { return values_.empty(); }

  /// [setup] first_boot_done: the First Boot menu was completed.
  bool firstBootDone() const { return getBool("setup", "first_boot_done", false); }
  void setFirstBootDone(bool done) { set("setup", "first_boot_done", done); }

  /// Messages about entries load() skipped (unsupported types).
  const std::vector<std::string> &warnings() const { return warnings_; }

private:
  std::filesystem::path path_;
  std::map<std::string, std::map<std::string, Value>> values_;
  std::vector<std::string> warnings_;
  bool existed_ = false;
};

/// Where settings.toml goes for a memory-card folder: beside it (its
/// parent), or the working directory for a bare "memcards". `envOverride`
/// (PS1_SETTINGS), when non-empty, wins.
std::filesystem::path settingsPathFor(const std::filesystem::path &memcardDir,
                                      const char *envOverride);

/// When the First Boot menu shows (ROADMAP "First Boot menu").
struct FirstBootGate {
  bool forced = false;    // --first-boot (or PS1_FIRST_BOOT=1)
  bool disabled = false;  // PS1_FIRST_BOOT=0 (the test tools)
  bool debug = false;     // --debug / PS1_DEBUG=1
  bool scripted = false;  // PS1_INPUT_SCRIPT, PS1_STEP (lockstep), PS1_AUTO_CROSS
  bool done = false;      // settings.toml [setup] first_boot_done
};
/// Forced wins over everything; otherwise debug, scripted and disabled runs
/// skip it, and it shows until done.
bool shouldShowFirstBoot(const FirstBootGate &g);

} // namespace ps1
