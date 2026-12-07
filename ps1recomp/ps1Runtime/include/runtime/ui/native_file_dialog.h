#pragma once
// The system's own "open file" dialog for picking a disc image (the First
// Boot game-files page's "Open file dialog..." row, for mouse users).
// Windows only; elsewhere unavailable and the page's own browser is used.

#include <filesystem>
#include <optional>

namespace ps1::ui {

bool nativeFileDialogAvailable();
/// Blocks until the player picks a file (its path) or cancels (nullopt).
/// `parentWindow`: the HWND the dialog is modal to (may be null).
std::optional<std::filesystem::path> openNativeFileDialog(void *parentWindow,
                                                          const std::filesystem::path &startDir);

} // namespace ps1::ui
