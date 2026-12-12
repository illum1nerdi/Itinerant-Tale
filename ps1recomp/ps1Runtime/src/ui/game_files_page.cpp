// The First Boot menu's game-files page (runtime/ui/game_files_page.h).

#include "runtime/ui/game_files_page.h"

#include "runtime/ui/strings.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace ps1::ui {

namespace {

// The toolkit's body layout (menu.cpp drawView): the text width, and where
// the rows start and the footnote ends.
constexpr int kTextW = kCanvasW - 16 - 20;
constexpr int kRowsW = kTextW - 8 - 14;
constexpr int kBodyTop = 36 + 8, kBodyBottom = 36 + 176 - 6, kRowH = 13;

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return s;
}

// `text` cut to `maxW` pixels: from the left for paths ("...ISO/Vagrant"),
// else from the right.
std::string fit(std::string text, int maxW, bool keepEnd) {
  if (textWidth(text) <= maxW)
    return text;
  while (!text.empty() && textWidth("..." + text) > maxW)
    text = keepEnd ? text.substr(1) : text.substr(0, text.size() - 1);
  return keepEnd ? "..." + text : text + "...";
}

std::string displayPath(const fs::path &p) { return p.generic_string(); }

std::string intro(const std::string &game) {
  return tr("game_files.intro", {{"game", game.empty() ? tr("game_files.the_game") : game}});
}

} // namespace

std::vector<std::string> systemDrives() {
  std::vector<std::string> out;
#ifdef _WIN32
  // An empty card reader or disc drive: "Can't open the folder", not the
  // system's "no disk in the drive" box.
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
  const DWORD mask = GetLogicalDrives();
  for (int i = 0; i < 26; ++i)
    if (mask & (1u << i))
      out.push_back(fmt::format("{}:/", static_cast<char>('A' + i)));
#endif
  return out;
}

GameFilesPage::GameFilesPage(Hooks hooks, const fs::path &startDir, std::string message)
    : hooks_(std::move(hooks)), message_(std::move(message)) {
  std::error_code ec;
  fs::path d = startDir.empty() ? fs::path()
                                : fs::absolute(startDir, ec).lexically_normal().make_preferred();
  while (!d.empty() && !fs::is_directory(d, ec)) {
    const fs::path up = d.parent_path();
    if (up == d)
      break;
    d = up;
  }
  if (d.empty() || !fs::is_directory(d, ec))
    d = fs::current_path(ec);
  enter(d);
}

void GameFilesPage::enter(const fs::path &dir, const fs::path &select) {
  std::vector<Entry> folders, files;
#if defined(__ANDROID__)
  // Only the system file picker: the app's own folders hold no disc image,
  // and the rest of the device is reached through the picker.
  const bool browse = false;
#else
  const bool browse = true;
#endif
  if (browse && !dir.empty()) {
    std::error_code ec;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
      message_ = tr("game_files.cant_open_folder", {{"path", displayPath(dir)}});
      if (!entries_.empty())
        return; // stay where we were
    }
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const fs::path p = it->path();
      const std::string name = p.filename().string();
      if (name.empty() || name[0] == '.' || name[0] == '$')
        continue;
      std::error_code e2;
      if (it->is_directory(e2))
        folders.push_back({Entry::Kind::Folder, name + "/", p});
      else if (it->is_regular_file(e2) && cdrom::isDiscImageExtension(p.extension().string()))
        files.push_back({Entry::Kind::File, name, p});
    }
    auto byName = [](const Entry &a, const Entry &b) { return lower(a.label) < lower(b.label); };
    std::sort(folders.begin(), folders.end(), byName);
    std::sort(files.begin(), files.end(), byName);
  }

  dir_ = dir;
  entries_.clear();
  if (hooks_.dialog)
#if defined(__ANDROID__) // the system file picker
    entries_.push_back({Entry::Kind::Dialog, tr("game_files.choose_image"), {}});
#else
    entries_.push_back({Entry::Kind::Dialog, tr("game_files.open_dialog"), {}});
#endif
  if (browse && !dir_.empty() && (dir_.parent_path() != dir_ || hooks_.drives))
    entries_.push_back({Entry::Kind::Up, tr("game_files.up_one"), {}});
  if (dir_.empty() && hooks_.drives)
    for (const auto &d : hooks_.drives())
      entries_.push_back({Entry::Kind::Drive, d, fs::path(d)});
  for (auto &e : folders)
    entries_.push_back(std::move(e));
  for (auto &e : files)
    entries_.push_back(std::move(e));
  entries_.push_back({Entry::Kind::Quit, tr("game_files.quit"), {}});

  // The cursor: on `select` (the folder just left), else the first image
  // file, else the first folder, else the first row.
  cursor_ = 0;
  int firstFile = -1, firstFolder = -1;
  for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
    const Entry &e = entries_[static_cast<size_t>(i)];
    if (!select.empty() && e.path == select) {
      firstFile = i;
      break;
    }
    if (e.kind == Entry::Kind::File && firstFile < 0)
      firstFile = i;
    if ((e.kind == Entry::Kind::Folder || e.kind == Entry::Kind::Drive) && firstFolder < 0)
      firstFolder = i;
  }
  cursor_ = firstFile >= 0 ? firstFile : firstFolder >= 0 ? firstFolder : 0;
  top_ = 0;
  scrollToCursor();
}

void GameFilesPage::goUp() {
  if (dir_.empty())
    return; // the drive list is the top
  const fs::path up = dir_.parent_path();
  if (up != dir_ && !up.empty())
    enter(up, dir_);
  else if (hooks_.drives)
    enter({}, dir_);
}

int GameFilesPage::visibleRows() const {
  int y = kBodyTop;
  for (const std::string &para : {intro(hooks_.game), std::string("x")})
    y += static_cast<int>(wrapText(para, kTextW).size()) * kLineH + 4;
  y += 2;
  const int note = message_.empty() ? 0 : static_cast<int>(wrapText(message_, kTextW).size());
  const int bottom = kBodyBottom - note * kLineH - 2;
  return std::max(1, (bottom - y) / kRowH);
}

void GameFilesPage::scrollToCursor() {
  const int vis = visibleRows();
  const int n = static_cast<int>(entries_.size());
  if (cursor_ < top_)
    top_ = cursor_;
  if (cursor_ >= top_ + vis)
    top_ = cursor_ - vis + 1;
  top_ = std::clamp(top_, 0, std::max(0, n - vis));
}

void GameFilesPage::handle(Action a) {
  const int n = static_cast<int>(entries_.size());
  switch (a) {
  case Action::Up: cursor_ = (cursor_ + n - 1) % n; break;
  case Action::Down: cursor_ = (cursor_ + 1) % n; break;
  case Action::PrevPage: cursor_ = std::max(0, cursor_ - visibleRows()); break;
  case Action::NextPage: cursor_ = std::min(n - 1, cursor_ + visibleRows()); break;
  case Action::Back: goUp(); break;
  case Action::Confirm: {
    const Entry e = entries_[static_cast<size_t>(cursor_)];
    switch (e.kind) {
    case Entry::Kind::Dialog: dialogRequest_ = true; break;
    case Entry::Kind::Up: goUp(); break;
    case Entry::Kind::Drive:
    case Entry::Kind::Folder: enter(e.path); break;
    case Entry::Kind::File: choose(e.path); break;
    case Entry::Kind::Quit: quit_ = true; break;
    }
    break;
  }
  default: break;
  }
  scrollToCursor();
}

void GameFilesPage::choose(const fs::path &file) {
  const cdrom::GameFilesCheck r =
      hooks_.check ? hooks_.check(file) : cdrom::GameFilesCheck{false, tr("game_files.no_checker"), {}, {}};
  message_ = r.message;
  if (r.ok && !r.message.empty() && warned_ != file) {
    // A usable image with a warning (a bad dump, no movies): shown first;
    // choosing the same file again goes on with it.
    warned_ = file;
    message_ += " " + tr("game_files.continue_hint");
    scrollToCursor();
    return;
  }
  warned_.clear();
  if (r.ok) {
    std::error_code ec;
    const fs::path abs = fs::absolute(file, ec);
    acceptedPath_ = (ec ? file : abs).lexically_normal().make_preferred().string();
    accepted_ = true;
  }
  scrollToCursor(); // the message may take a row
}

bool GameFilesPage::takeDialogRequest() {
  const bool r = dialogRequest_;
  dialogRequest_ = false;
  return r;
}

View GameFilesPage::view(const FirstBootIcons &icons) const {
  View v;
  v.title = tr("first_boot.title");
  v.heading = tr("game_files.heading");
  v.body.push_back(intro(hooks_.game));
#if defined(__ANDROID__) // no folder browser: no path line
  v.body.push_back(tr("game_files.picker_note"));
#else
  v.body.push_back(fit(dir_.empty() ? tr("game_files.drives") : displayPath(dir_), kTextW, true));
#endif
  const int vis = visibleRows();
  const int n = static_cast<int>(entries_.size());
  for (int i = top_; i < std::min(n, top_ + vis); ++i) {
    const Entry &e = entries_[static_cast<size_t>(i)];
    Row r;
    r.kind = Row::Kind::Action;
    r.label = fit(e.label, kRowsW, false);
    v.rows.push_back(r);
  }
  v.cursor = cursor_ - top_;
  if (n > vis) {
    v.scrollTotal = n;
    v.scrollFirst = top_;
  }
  if (n > vis)
    v.pageInfo = fmt::format("{}/{}", cursor_ + 1, n);
  v.footnote = message_;
#if !defined(__ANDROID__) // Android: two rows, no folders
  v.prompts.push_back(Prompt{{icons.pageL, icons.pageR}, tr("prompt.scroll")});
  v.prompts.push_back(Prompt{{icons.back}, tr("prompt.up_folder")});
#endif
  v.prompts.push_back(Prompt{{icons.confirm}, tr("prompt.select")});
  return v;
}

} // namespace ps1::ui
