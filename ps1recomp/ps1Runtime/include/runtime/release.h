#pragma once
// Which release of the game is running, and its address table
// (docs/notes/international.md, "Hook gating").
//
// Every game address built into the runtime (hooks, patches, RAM words the
// host reads or writes) belongs to the base release: the one the code was
// written against (Vagrant Story USA, SLUS-01040). Another release's
// counterparts come from generated/<serial>.toml (tools/port_release.py):
// its [addresses] table, and the interpreter metadata whose [[entry_hooks]]
// are the only hooks allowed to run there. Anything not in that table is off
// on that release: a USA address is never used on another disc.
//
// select() runs once at start-up, before the game thread; the rest is read
// only afterwards.

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace ps1::release {

/// The serial the runtime's built-in addresses were written for.
inline constexpr const char *kBaseSerial = "SLUS-01040";

struct Info {
  std::string serial;   // "SLES-02754"; empty: no disc identified (base assumed)
  std::string id;       // "us", "eu", "fr", "de", "jp"
  std::string name;     // "Vagrant Story (Europe)"
  std::string video;    // "ntsc" / "pal"
  std::string language; // "en", "fr", "de", "ja"
  std::string table;    // path of generated/<serial>.toml ("" on the base release)
  bool base = true;     // the base release (or none identified)
  bool tableLoaded = false;
};

/// Chooses the release from the disc's serial. A serial that is no Vagrant
/// Story release (another game) counts as the base: nothing is gated. A non-base serial loads
/// `<generatedDir>/<serial>.toml`; without it (or on a parse error) the
/// release is still non-base, with an empty table, and `err` says why.
bool select(const std::string &serial, const std::string &generatedDir, std::string &err);

/// Loads a release table from TOML text (select() and the unit tests).
bool loadTable(const std::string &serial, const std::string &tomlText, std::string &err);

const Info &current();

/// True on the base release, and when no disc was identified.
bool isBase();

/// The address `name` (configs/release_addresses.toml) on this release:
/// `usAddr` on the base release, the ported one otherwise, 0 when it didn't
/// port (the caller's feature must then stay off).
uint32_t addr(const char *name, uint32_t usAddr);

/// A USA address of `module` ("BOOT", "BATTLE", "MENU7", ...) listed in a
/// [groups.<feature>] table of configs/release_addresses.toml: `usAddr` on
/// the base release, the ported one otherwise, 0 when it didn't port.
uint32_t at(const char *module, uint32_t usAddr);

/// A USA address in whichever module's [groups] table lists it: the ported
/// one, `usAddr` on the base release, 0 when no table lists it (or it didn't
/// port). For data shared by many modules (the debug cheats' RAM).
uint32_t port(uint32_t usAddr);

/// True when every one of `usAddrs` in `module` ported (or on the base
/// release): a feature that needs them all checks this before turning on.
bool allPorted(const char *module, std::initializer_list<uint32_t> usAddrs);

/// A test input script's RAM marker (runtime/input/input_script.h): the USA
/// addresses scripts wait on (vs.menu_state, vs.control_mode,
/// vs.submenu_cursor, vs.zone_id, vs.arts_learned, a few struct members
/// derived from a ported base, and anything a [groups] table ported) moved to
/// this release's, so one script drives every release. Any other address, and every address
/// on the base release, is returned as is; a marker this release didn't port
/// is too, and its name goes in `unported`.
uint32_t scriptAddr(uint32_t usAddr, const char **unported = nullptr);

/// Whether the entry hook `name` may run: always on the base release; on
/// another only when its table ported it ([[entry_hooks]]).
bool hookAllowed(const std::string &name);

/// The release's language from its serial alone (no table needed).
const char *languageOf(const std::string &serial);

/// Back to the base release (tests).
void reset();

} // namespace ps1::release
