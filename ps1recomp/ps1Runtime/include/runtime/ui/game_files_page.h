#pragma once
// The First Boot menu's game-files page (ROADMAP "First Boot menu" -> "Game
// files first"): when the player's disc image isn't found at start-up (or
// isn't the right game), this is the very first page, and nothing else runs
// until a good image is chosen. It comes back whenever the saved image goes
// missing, even after First Boot was completed.
//
// A controller-first file browser over the menu toolkit: drives (Windows),
// folders and disc-image files (game_files.h isDiscImageExtension), Back goes
// up a folder, L1/R1 scroll a screenful. An "Open file dialog..." row asks the
// host for the system's own file dialog (mouse users). There is no "skip" or
// "continue without the disc": the only way out is Quit.
//
// The chosen file is checked through `Hooks::check` (checkGameFiles); a
// failure is shown under the list and the player stays on the page.
//
// No SDL; unit-tested in test_game_files.cpp.

#include "runtime/cdrom/game_files.h"
#include "runtime/ui/first_boot.h"
#include "runtime/ui/menu.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ps1::ui {

class GameFilesPage {
public:
  struct Hooks {
    std::function<cdrom::GameFilesCheck(const std::filesystem::path &)> check;
    /// The drives to offer above the root folders ("C:/"); unset: none (POSIX).
    std::function<std::vector<std::string>()> drives;
    /// Offer "Open file dialog..." (the host has a native dialog).
    bool dialog = false;
    std::string game; // "Vagrant Story"; empty: "the game"
  };

  struct Entry {
    enum class Kind { Dialog, Up, Drive, Folder, File, Quit };
    Kind kind;
    std::string label;
    std::filesystem::path path;
  };

  /// Starts in `startDir` (or the nearest folder above it that exists; the
  /// working directory when none does), showing `message` (why the page is
  /// up: "Not found: ...").
  GameFilesPage(Hooks hooks, const std::filesystem::path &startDir, std::string message);

  void handle(Action a);
  /// Checks `file` (from the list or the native dialog): accepted(), or the
  /// reason in message(). A check that passes with a message (a warning)
  /// shows it first; choosing the same file again accepts it.
  void choose(const std::filesystem::path &file);
  /// True once after "Open file dialog..." was confirmed: the host opens it
  /// and passes the result to choose().
  bool takeDialogRequest();

  bool accepted() const { return accepted_; }
  /// The accepted image, absolute.
  const std::string &acceptedPath() const { return acceptedPath_; }
  bool quit() const { return quit_; }

  /// The folder shown; empty: the drive list.
  const std::filesystem::path &dir() const { return dir_; }
  const std::vector<Entry> &entries() const { return entries_; }
  int cursor() const { return cursor_; }
  const std::string &message() const { return message_; }
  /// How many rows fit on screen with the current message.
  int visibleRows() const;

  View view(const FirstBootIcons &icons) const;

private:
  void enter(const std::filesystem::path &dir, const std::filesystem::path &select = {});
  void goUp();
  void scrollToCursor();

  Hooks hooks_;
  std::filesystem::path dir_;
  std::vector<Entry> entries_;
  int cursor_ = 0, top_ = 0;
  std::string message_;
  bool dialogRequest_ = false, accepted_ = false, quit_ = false;
  std::string acceptedPath_;
  std::filesystem::path warned_; // the file whose warning is on screen
};

/// The drive roots present on this machine ("C:/", "D:/"); empty off Windows.
std::vector<std::string> systemDrives();

} // namespace ps1::ui
