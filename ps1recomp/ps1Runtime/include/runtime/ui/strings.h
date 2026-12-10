#pragma once
// The port's own player-visible text (docs/notes/international.md section 6).
//
// Every string the host draws itself -- First Boot, Settings, the debug menu,
// prompt labels, on-screen banners, the chest's added labels -- is looked up
// by a stable id: tr("settings.video.dithering"). The English source is
// assets/lang/en.toml, embedded into the exe at build time (so a missing
// assets folder can never leave the menus blank); further tables can be
// merged over it from a file (loadFile) for translations and overrides.
//
// The file is TOML: tables group ids by screen, and the flat id is the table
// path plus the key ("settings.video" + "dithering"). Values are UTF-8.
// Placeholders are named, {name}, filled from the call's arguments; "{{" and
// "}}" are literal braces. Plurals use a "_one" / "_other" suffix on the id
// (trn, with {count}). A missing id returns the id itself and logs one
// warning.
//
// Never use tr() for game text (item names, room names, ...) or developer log
// lines. tools/check_strings.py checks that every id used exists in en.toml,
// that every id is used, and that no literal reaches a draw call without tr().
//
// No SDL; unit-tested in test_strings.cpp.

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

namespace ps1::ui {

/// One placeholder value: tr("id", {{"count", 3}, {"name", "x"}}).
struct TrArg {
  std::string name;
  std::string value;
  template <typename T>
  TrArg(std::string_view n, const T &v) : name(n), value(fmt::format("{}", v)) {}
};

/// The text for `id` in the active language, with {name} placeholders filled.
std::string tr(std::string_view id, std::initializer_list<TrArg> args = {});
/// Plural form: "<id>_one" when n == 1, else "<id>_other"; {count} is n.
std::string trn(std::string_view id, long long n, std::initializer_list<TrArg> args = {});

namespace strings {

/// Merges TOML `text` over the table (later wins). False and `err` on a parse
/// error; nothing is changed then.
bool loadText(std::string_view text, std::string &err);
/// Merges the TOML file at `path` over the table. False when it is absent or
/// invalid.
bool loadFile(const std::string &path, std::string &err);
/// Switches the text to a language ("en", "fr", "it", "de", "es": the embedded
/// assets/lang/<code>.toml, over the English). An id a translation lacks falls
/// back to English. False (nothing changed) for a code with no table.
bool setLanguage(std::string_view code);
/// The active language code ("en" until setLanguage).
std::string language();
/// The codes setLanguage accepts, "en" first.
std::vector<std::string> languages();
/// A language's name in that language ("Français" for "fr"), as the Settings
/// Language row shows it; the code itself when it is not known.
std::string languageName(std::string_view code);
/// True for an embedded translation still marked `review = "machine"` (not yet
/// checked by a native speaker); false for English and unknown codes.
bool machineTranslated(std::string_view code);
/// The text of `id` in language `code`, whatever language is active (the
/// First Boot language page shows its welcome in each); English where that
/// language lacks it.
std::string textIn(std::string_view code, std::string_view id);
/// Drops merged tables and goes back to the embedded English (tests).
void reset();
/// Every id in the table (sorted), for tests and tools.
std::vector<std::string> ids();
/// True when `id` has text (no warning).
bool has(std::string_view id);
/// Substitutes {name} in `fmt` (used by tr; exposed for tests).
std::string fill(std::string_view fmt, const std::vector<TrArg> &args);

} // namespace strings
} // namespace ps1::ui
