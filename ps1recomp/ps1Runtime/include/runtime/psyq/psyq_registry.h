#pragma once
/**
 * @file psyq_registry.h
 * @brief Name-keyed registry for PsyQ HLE implementations.
 *
 * For every `[[hle_functions]]` entry in the metadata TOML the interpreter
 * dispatches by name (the archived recompiler used to emit a stub of the form):
 *
 *   void func_801ABCDE(uint8_t* rdram, recomp_context* ctx) {
 *       psyq_dispatch("libetc_VSync", ctx);
 *   }
 *
 * Resolution happens at runtime via this registry instead of via linker
 * symbols, so the build does not break when the analyzer detects PsyQ
 * functions for which no C++ implementation exists yet -- those calls fail
 * loudly at runtime with the function name and return address.
 *
 * Names follow the canonical `<library>_<basename>` convention from
 * `configs/psyq_matches.toml` (e.g., `libetc_VSync`,
 * `libgpu_PutDispEnv`). They are matched by C-string equality.
 */

#include "runtime/cpu_context.h"

#include <cstdint>
#include <string>
#include <utility>
#include <cstddef>
#include <vector>

using PsyqHleFn = void (*)(recomp_context *);

/// Register an HLE implementation under the canonical PsyQ name.
/// Re-registering an existing name overwrites the previous binding.
void psyq_register(const char *name, PsyqHleFn fn);

/// Dispatch to a registered HLE by name.
/// If no implementation is registered, prints a fatal diagnostic that
/// includes the call's return address (`ctx->r[31]`) and aborts.
void psyq_dispatch(const char *name, recomp_context *ctx);

/// Entry hooks ([[entry_hooks]] in the metadata TOML): `fn` runs at the
/// start of a translated function, before its body, to observe arguments.
/// General registers are restored afterwards. An unregistered name warns
/// once and does nothing.
void psyq_register_entry_hook(const char *name, PsyqHleFn fn);
/// As psyq_register_entry_hook, but `fn` may change the function's arguments
/// a0-a3 (every other register is still put back).
void psyq_register_arg_hook(const char *name, PsyqHleFn fn);
void psyq_entry_hook(const char *name, recomp_context *ctx);
/// From inside an entry hook: the translated function gets `value` as its
/// argument a<index> (0..3) instead of the caller's.
void psyq_entry_hook_set_arg(int index, uint32_t value);
/// From inside an entry hook: the translated function runs with $r<index>
/// (1..31) set to `value` (a callee-saved register keeps it for the caller,
/// whose function restores it on return). Use sparingly: it changes the
/// game's own variables (vs_title.cpp's menu selection).
void psyq_entry_hook_set_reg(int index, uint32_t value);
/// Diagnostic entry hooks (src/psyq/psyq_diag.cpp), inert unless enabled.
void psyq_register_diag();
/// Vagrant Story instant storage chest hooks (src/psyq/vs_chest.cpp).
void psyq_register_chest();
/// Vagrant Story debug warp, PS1_WARP (src/psyq/vs_warp.cpp); its per-frame
/// step runs from the field frame hook in vs_chest.cpp.
void psyq_register_warp();
void vs_warp_frame(recomp_context *ctx);
/// Settings > Video > Hide minimap (src/psyq/vs_minimap.cpp): while set (the
/// option is on and the second screen is showing), the field minimap is not
/// drawn. Any thread; the game thread sets it once per VBlank.
void vs_minimap_set_hidden(bool hidden);
bool vs_minimap_hidden();
void psyq_register_minimap();
/// The debug menu's warp (any thread): queued like a PS1_WARP entry, taken
/// at the next field frame.
void vs_warp_request(int zone, int map);
/// Every room the map screen names, as "zone map name" entries (map from 0),
/// read from the disc once. Game thread only (or with the game paused).
struct VsWarpRoom {
  int zone, map;
  const char *name; // valid for the run
  const char *area; // the map screen's area title (MENU5 mapNames), or ""
};
namespace ps1::cdrom {
class VirtualFs;
}
std::vector<VsWarpRoom> vs_warp_rooms(ps1::cdrom::VirtualFs *fs);
/// Vagrant Story debug actions, PS1_DEBUG_ACTIONS (src/psyq/vs_actions.cpp):
/// fill-inventory, max-level, report. The per-frame step runs from the
/// field frame hook in vs_chest.cpp; the debug menu queues them from any
/// thread (a comma list).
void psyq_register_actions();
void vs_actions_frame(recomp_context *ctx);
void vs_actions_request(const std::string &actions);
/// Vagrant Story Snowfly Forest map (src/psyq/vs_forestmap.cpp): hooks, the
/// per-field-frame step and the save notice (both from vs_chest.cpp's hooks).
void psyq_register_forestmap();
void vs_forest_frame(recomp_context *ctx);
void vs_forest_on_save(recomp_context *ctx);
/// Vagrant Story translation packs (src/psyq/vs_text.cpp, PS1_TEXT_PACK):
/// loads the pack and registers the text-box and menu-row hooks.
void psyq_register_text();
/// Vagrant Story L2/R2 list paging hook (src/psyq/vs_listpage.cpp).
void psyq_register_listpage();
/// Vagrant Story 50-slot save list hooks (src/psyq/vs_savelist.cpp).
void psyq_register_savelist();
/// Vagrant Story pad-read hook for the confirm/cancel swap (src/psyq/vs_confirm.cpp).
void psyq_register_confirm_swap();
/// Whether a Vagrant Story menu or prompt owns the pad now (vs_confirm.cpp).
bool vs_menu_owns_pad(const uint8_t *ram);
/// Vagrant Story map shortcut (vs_confirm.cpp): a Triangle press now would
/// open the field menu; and "the next field menu opening is the map".
bool vs_field_menu_allowed(const uint8_t *ram);
void vs_map_request();
/// How many times the game has read the pad (one per game frame).
uint32_t vs_pad_reads();
/// Widescreen (src/psyq/vs_widescreen.cpp): whether currentMenu (0x800F51C0)
/// is a full-screen menu, and whether a cutscene is up (shown 4:3); the
/// cutscene check runs at BATTLE's frame swap (vs_widescreen_frame).
bool vs_fullscreen_menu(uint8_t currentMenu);
bool vs_cutscene_43(bool battleResident);
void vs_widescreen_frame(recomp_context *ctx);
/// The confirm/cancel layout in use (modern: Cross confirms in menus), for
/// the Quick Manual's icons (vs_confirm.cpp).
void vs_confirm_set_modern(bool modern);
/// Text packs (src/psyq/vs_text.cpp): the active pack's translation of the
/// encoded string `orig` (without terminator), minus its terminator; false when
/// no pack is active or it has no entry. For labels the game never routes
/// through vs_battle_setMenuItem. The install function is for tests only.
bool vs_text_translate(const uint8_t *orig, size_t n, std::vector<uint8_t> &out);
void vs_text_install_test_pack(
    const std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> &pairs);
// Coverage recording (PS1_TEXT_COVERAGE): start recording to `file` for the
// installed pack (tests; ids are "key:<fnv>"), and write the file now.
void vs_text_set_coverage(const char *file);
void vs_text_write_coverage();
// The file being recorded to (a folder spec resolves to a per-process file).
std::string vs_text_coverage_file();
/// Vagrant Story in-game COMMAND menu: the "Settings" bar (src/psyq/vs_menubar.cpp).
void psyq_register_menubar();
/// Called on the game thread when the bar is chosen; returns once the Settings
/// menu is closed (the game is paused meanwhile).
void vs_menubar_set_pause_handler(void (*handler)());
/// The same for the BESTIARY row: returns once the Bestiary screen is closed.
void vs_menubar_set_bestiary_handler(void (*handler)());
/// Called on the game thread when the COMMAND menu starts opening from the
/// field / battle (before its first frame is drawn): the picture on screen
/// is still menu-free.
void vs_menubar_set_open_handler(void (*handler)());
/// One frame of the bar's selection logic (pure; unit-tested). flags: the
/// game's menuFlags (rows 0-9); sel: the game's selected row; the buttons are
/// this frame's d-pad repeats and presses as the game reads them.
struct BarIn {
  uint16_t flags = 0;
  int sel = 0;
  bool onBar = false;
  int bar = 0;  // which extra row the cursor is on (0: the top one), when onBar
  int bars = 1; // extra rows below the game's (BESTIARY, SETTINGS)
  bool up = false, down = false, confirm = false, cancel = false;
};
struct BarStep {
  bool onBar = false;
  int bar = 0; // the extra row the cursor is on, when onBar
  int sel = 0;
  bool takeDirections = false; // hide Up/Down from the game this frame
  bool takeConfirm = false;    // hide the confirm press from the game
  bool change = false;         // play the cursor-moved sound
  bool select = false;         // play the confirm sound
  bool open = false;           // open the extra row's screen (Bestiary or Settings)
};
BarStep vs_menubar_step(const BarIn &in);
/// The bar's label as the game's text codes plus the 0xFF terminator: "SETTINGS"
/// or the active text pack's translation of it (cut to 30 bytes).
std::vector<uint8_t> vs_menubar_label();
/// The label in a disc's language ("en", "fr", "de", "ja").
std::vector<uint8_t> vs_menubar_label(const char *language);
/// The BESTIARY row's label in the game's text codes plus 0xFF: the port's
/// bestiary.command text (assets/lang) in capitals, or "BESTIARY" when the
/// game's font can't write it.
std::vector<uint8_t> vs_bestiary_label();
/// Vagrant Story title screen (src/psyq/vs_title.cpp): the Settings menu.
void psyq_register_title_settings();
/// The TITLE overlay is in guest RAM (`ram`: the 2 MB main RAM): its two
/// signature words (configs/release_addresses.toml vs.title_sig_a/b) match.
/// False on a release they didn't port to.
bool vs_title_resident(const uint8_t *ram);
/// TITLE's main menu wheel is up and waiting for input (drawn within the last
/// two VBlanks).
bool vs_title_menu_active();
/// Asks for the Settings menu: the next wheel frame within `forVblanks`
/// VBlanks calls the pause handler.
void vs_title_settings_request(uint32_t forVblanks);
/// Called on the game thread from the wheel's frame when a request is due;
/// it returns once the menu is closed (the game is paused meanwhile).
void vs_title_set_pause_handler(void (*handler)());
/// The title menu's own SETTINGS entry (a fifth wheel row, art built in RAM
/// from the disc's own title labels) is up: the "Settings" hint isn't shown.
bool vs_title_settings_entry_active();
/// The game's own sound mode (mono) and vibration flags (vs_main_settings),
/// read from RAM while the title wheel is up on the USA disc. False when they
/// can't be reached (other release, or not on the title).
bool vs_title_game_flags(bool *monoSound, bool *vibrationOn);
/// Writes them where the game reads them (and into its saves).
void vs_title_set_game_flags(bool monoSound, bool vibrationOn);
/// VRAM access for the entry's art (game thread): `read` is the live 1024x512
/// 16-bit VRAM, `write` uploads a rectangle (GPU::writeVramWords).
void vs_title_set_vram_access(const uint16_t *(*read)(),
                              void (*write)(int x, int y, int w, int h, const uint16_t *words));
/// Entry hook on VSync (BOOT 0x8001F6C4): the wheel loop's VSync(-1) after the
/// A save state was loaded: the entry's host state (selection, swap, quiet
/// window) is dropped; it is rebuilt from the guest RAM at the next wheel frame.
void vs_title_load_state();
/// Pure helpers, unit-tested (test_vs_title.cpp). quietActive: the "ignore
/// Cross/Start" window set when Settings closed is still open at `now` (it is
/// at most 20 VBlanks long, so a restored VBlank clock can't hold it open).
/// ramSwapped: slots 0 and 8 are swapped in the title's text-UV table.
bool vs_title_quiet_active(uint32_t quietUntil, uint32_t now);
bool vs_title_ram_swapped(uint32_t uvSlot0, uint32_t uvSlot8);
/// Test access to the entry's host state.
void vs_title_test_set(bool swapped, bool resync, uint32_t quietUntil);
void vs_title_test_get(bool *swapped, bool *resync, uint32_t *quietUntil, bool *active);
/// pad read runs the fifth entry (vs_title.cpp).
/// The SETTINGS label composed from the source labels' 4-bit texel images
/// (each 128x32, row-major, one texel per byte: NewGame, Continue, Sound).
/// False when they are not the game's art (so the entry stays off).
/// Pure; unit-tested without any game data (test_vs_title.cpp).
bool vs_title_compose_settings(const uint8_t *newGame, const uint8_t *cont, const uint8_t *sound,
                               uint8_t out[128 * 32]);

// Save states (runtime/save_state.h): the game hooks' own state, in the
// state's HOST section; the warp and action queues are dropped on a load.
namespace ps1::state {
class Writer;
class Reader;
} // namespace ps1::state
void vs_chest_save_state(ps1::state::Writer &w);
void vs_chest_load_state(ps1::state::Reader &r);
void vs_forest_save_state(ps1::state::Writer &w);
void vs_forest_load_state(ps1::state::Reader &r);
void vs_savelist_save_state(ps1::state::Writer &w);
void vs_savelist_load_state(ps1::state::Reader &r);
void vs_confirm_save_state(ps1::state::Writer &w);
void vs_confirm_load_state(ps1::state::Reader &r);
void vs_widescreen_save_state(ps1::state::Writer &w);
void vs_widescreen_load_state(ps1::state::Reader &r);
void vs_warp_cancel();
void vs_actions_cancel();

// Runtime flags for flagged code patches (configs/patches.txt, set
// "flag:<name>"): the interpreter keeps both the original and the patched
// instruction and picks one with recomp_flag("<name>"). Flags come from
// PS1_FLAGS (comma-separated) and recomp_set_flag (e.g. --skipintro).
bool recomp_flag(const char *name);
/// Where the 50-slot save list finds card1.mcd .. card10.mcd (vs_savelist.cpp).
void psyq_savelist_set_card_dir(const std::string &dir);
void recomp_set_flag(const char *name, bool on);

/// Register the built-in HLE implementations that ship with ps1Runtime.
/// Idempotent -- repeated calls are no-ops after the first.
/// Call once from `main_host.cpp` after `ps1::psyq::configure(...)`.
void psyq_registry_init_defaults();

/// Register the boot-path libapi/libcd/libgte/libgpu HLEs that the hash
/// matcher detects in Rayman.  Adds ~30 entries on top of the 10 builtins
/// from `psyq_registry_init_defaults()`.  Idempotent: later `psyq_register`
/// calls overwrite earlier slots, so re-registering is safe.
void psyq_register_rayman_boot();
