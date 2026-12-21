#pragma once

// ps1Runtime -- the "report last crash?" dialog (docs/notes/crash-reports.md).

#include <filesystem>

namespace ps1::debug {

/// If the last run crashed and the player hasn't answered for that crash yet,
/// asks (an SDL message box) whether to report it on GitHub, and does what
/// they pick. Call after SDL_Init, before the game window opens. Does nothing
/// in test runs (PS1_NO_CRASH_PROMPT, PS1_INPUT_SCRIPT, PS1_SHOT_DIR,
/// PS1_TEST_CRASH) or after "Don't ask again" (crashes/no_crash_prompt).
void offerCrashReport(const std::filesystem::path &crashDir);

} // namespace ps1::debug
