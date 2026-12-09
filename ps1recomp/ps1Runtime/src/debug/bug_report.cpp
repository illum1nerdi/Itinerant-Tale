// ps1Runtime -- gameplay bug reports (runtime/debug/bug_report.h).

#include <algorithm>
#include <runtime/debug/bug_report.h>
#include <runtime/debug/log_ring.h>
#include <runtime/input/bindings.h>
#include <runtime/input/input.h>

#include <fmt/format.h>
#include <miniz.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef PS1_BUILD_GIT
#define PS1_BUILD_GIT "unknown"
#endif

namespace ps1::debug {

namespace fs = std::filesystem;

const char *buildGitHash() { return PS1_BUILD_GIT; }
const char *buildDate() { return __DATE__ " " __TIME__; }

// --- pad log ---------------------------------------------------------------

void PadLog::record(uint32_t vblank, uint16_t pad1, uint16_t pad2) {
  if (!changes_.empty() && changes_.back().pad1 == pad1 && changes_.back().pad2 == pad2)
    return;
  changes_.push_back({vblank, pad1, pad2});
}

std::string padButtonsText(uint16_t activeLow) {
  std::string out;
  const uint16_t held = static_cast<uint16_t>(~activeLow);
  for (int bit = 0; bit < 16; ++bit) {
    const uint16_t b = static_cast<uint16_t>(1u << bit);
    if (!(held & b))
      continue;
    const char *name = ps1::input::padButtonName(b);
    if (!out.empty())
      out += '+';
    out += std::string(name) == "none" ? fmt::format("bit{}", bit) : name;
  }
  return out;
}

std::string PadLog::csv(const std::vector<Change> &changes) {
  std::string out = "vblank,pad1,pad2,held1,held2\n";
  for (const auto &c : changes)
    out += fmt::format("{},{:04X},{:04X},{},{}\n", c.vblank, c.pad1, c.pad2,
                       padButtonsText(c.pad1), padButtonsText(c.pad2));
  return out;
}

// --- naming ----------------------------------------------------------------

std::string reportFolderName(const std::tm &t) {
  return fmt::format("{:04}-{:02}-{:02}_{:02}{:02}{:02}", t.tm_year + 1900, t.tm_mon + 1,
                     t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
}

fs::path uniqueReportDir(const fs::path &root, const std::string &name) {
  std::error_code ec;
  fs::path p = root / name;
  for (int n = 2; fs::exists(p, ec) && n < 1000; ++n)
    p = root / fmt::format("{}-{}", name, n);
  return p;
}

// --- JSON ------------------------------------------------------------------

std::string jsonEscape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20)
        out += fmt::format("\\u{:04x}", c);
      else
        out += ch;
    }
  }
  return out;
}

JsonObject &JsonObject::str(std::string key, std::string_view value) {
  fields_.emplace_back(std::move(key), "\"" + jsonEscape(value) + "\"");
  return *this;
}

JsonObject &JsonObject::raw(std::string key, std::string value) {
  fields_.emplace_back(std::move(key), std::move(value));
  return *this;
}

JsonObject &JsonObject::num(std::string key, double value) {
  return raw(std::move(key), fmt::format("{}", value));
}

std::string JsonObject::text() const {
  std::string out = "{\n";
  for (std::size_t i = 0; i < fields_.size(); ++i)
    out += fmt::format("  \"{}\": {}{}\n", jsonEscape(fields_[i].first), fields_[i].second,
                       i + 1 < fields_.size() ? "," : "");
  return out + "}\n";
}

// --- PNG -------------------------------------------------------------------

std::vector<uint8_t> encodePng(const uint8_t *rgb, uint32_t w, uint32_t h) {
  if (!rgb || w == 0 || h == 0)
    return {};
  std::size_t len = 0;
  // Level 6: a 320x240 frame in a few ms, a quarter to a tenth of its raw size.
  void *png = tdefl_write_image_to_png_file_in_memory_ex(rgb, static_cast<int>(w),
                                                         static_cast<int>(h), 3, &len, 6, 0);
  if (!png)
    return {};
  std::vector<uint8_t> out(static_cast<uint8_t *>(png), static_cast<uint8_t *>(png) + len);
  mz_free(png);
  return out;
}

// --- log tail --------------------------------------------------------------

namespace {

std::string tailOfFile(const fs::path &path, std::size_t maxBytes) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return {};
  f.seekg(0, std::ios::end);
  const std::streamoff size = f.tellg();
  const std::streamoff from = size > static_cast<std::streamoff>(maxBytes)
                                  ? size - static_cast<std::streamoff>(maxBytes)
                                  : 0;
  f.seekg(from);
  std::string out(static_cast<std::size_t>(size - from), '\0');
  f.read(out.data(), static_cast<std::streamsize>(out.size()));
  out.resize(static_cast<std::size_t>(f.gcount()));
  if (from > 0) // start on a whole line
    if (const auto nl = out.find('\n'); nl != std::string::npos)
      out.erase(0, nl + 1);
  return out;
}

} // namespace

std::string readLogTail(std::size_t maxBytes, std::string &where) {
  if (LogRing *ring = logRing()) { // the in-RAM log (log_ring.h)
    where = "in-memory log";
    return ring->snapshot(maxBytes);
  }
#if defined(_WIN32)
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (h == nullptr || h == INVALID_HANDLE_VALUE) {
    where = "no standard output";
    return {};
  }
  const DWORD type = GetFileType(h);
  if (type == FILE_TYPE_DISK) {
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetFinalPathNameByHandleW(h, buf, static_cast<DWORD>(std::size(buf)),
                                              FILE_NAME_NORMALIZED);
    if (n == 0 || n >= std::size(buf)) {
      where = "standard output is a file, but its name is unknown";
      return {};
    }
    std::wstring name(buf, n);
    if (name.rfind(L"\\\\?\\", 0) == 0)
      name.erase(0, 4);
    const fs::path path(name);
    where = path.string();
    return tailOfFile(path, maxBytes);
  }
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (type == FILE_TYPE_CHAR && GetConsoleScreenBufferInfo(h, &info)) {
    // The console's scrollback, up to the cursor.
    const SHORT width = info.dwSize.X;
    const SHORT last = info.dwCursorPosition.Y;
    std::string out;
    std::vector<wchar_t> line(static_cast<std::size_t>(width));
    for (SHORT y = 0; y <= last; ++y) {
      DWORD got = 0;
      if (!ReadConsoleOutputCharacterW(h, line.data(), static_cast<DWORD>(width), COORD{0, y},
                                       &got))
        break;
      std::size_t end = got;
      while (end > 0 && line[end - 1] == L' ')
        --end;
      std::string utf8;
      if (end) {
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(end),
                                              nullptr, 0, nullptr, nullptr);
        utf8.resize(static_cast<std::size_t>(bytes));
        WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(end), utf8.data(), bytes,
                            nullptr, nullptr);
      }
      out += utf8;
      out += '\n';
    }
    if (out.size() > maxBytes)
      out.erase(0, out.size() - maxBytes);
    where = "console scrollback";
    return out;
  }
  where = "the in-RAM log is not running and standard output is a pipe or nothing (unit tests only; "
          "the game always runs it)";
  return {};
#else
  std::error_code ec;
  const fs::path link = fs::read_symlink("/proc/self/fd/1", ec);
  if (ec || !fs::is_regular_file(link, ec)) {
    where = "standard output is not a file (start the game with `> play.log 2>&1`)";
    return {};
  }
  where = link.string();
  return tailOfFile(link, maxBytes);
#endif
}

// --- note ------------------------------------------------------------------

std::string noteTemplate(const BugReportCapture &c) {
  return fmt::format(
      "Bug report, VBlank {} ({} trigger).\n"
      "Write what happened below. Everything else in this folder was saved\n"
      "automatically. Hand over the whole folder (zip it); it holds game data\n"
      "(RAM, screenshots, saves), so share it privately, never in the repository.\n"
      "\n"
      "What happened:\n"
      "\n"
      "\n"
      "What you expected instead:\n"
      "\n"
      "\n"
      "What you did just before (buttons, menus, where in the game):\n"
      "\n"
      "\n"
      "Does it happen again if you repeat it? (always / sometimes / once):\n"
      "\n",
      c.vblank, c.trigger);
}

// --- summary ---------------------------------------------------------------

std::string summaryText(const ReportSummary &s,
                        const std::vector<std::pair<std::string, uint64_t>> &files) {
  std::string out = "Bug report summary\n\n";
  out += fmt::format("build:    {} (compiled {})\n", s.build, s.built);
  out += fmt::format("time:     {}\n", s.time);
  out += fmt::format("trigger:  {}\n", s.trigger);
  out += fmt::format("VBlank:   {}\n", s.vblank);
  if (s.zone >= 0) {
    out += fmt::format("where:    zone {} room {}", s.zone, s.room);
    if (!s.roomName.empty())
      out += fmt::format(" - {}", s.roomName);
    if (!s.areaTitle.empty())
      out += fmt::format(" ({})", s.areaTitle);
    out += '\n';
  } else {
    out += "where:    unknown\n";
  }
  if (s.hasPos)
    out += fmt::format("Ashley:   x {} y {} z {} facing {} (4096 = full turn)\n", s.posX, s.posY,
                       s.posZ, s.facing);
  out += "\nlast events (events.log has the whole 5 minutes):\n";
  if (s.lastEvents.empty())
    out += "  (none)\n";
  for (const auto &e : s.lastEvents)
    out += "  " + e + "\n";
  out += "\nfiles:\n";
  for (const auto &[name, size] : files)
    out += fmt::format("  {:<18} {}\n", name, size);
  out += "\nstate.csv is one row per VBlank for the last 5 minutes. note.txt is yours to fill in.\n";
  if (s.hasInputs && s.hasState)
    out += fmt::format(
        "start.state is the machine at VBlank {}; inputs.txt replays the pad for VBlanks {}..{} "
        "from it. Same build only: PS1_REPLAY_CLOCK=1 PS1_STATE_LOAD=start.state "
        "PS1_INPUT_SCRIPT=@inputs.txt (docs/notes/bug-reports.md).\n",
        s.inputsFrom - 1, s.inputsFrom, s.inputsTo);
  else if (s.hasInputs)
    out += fmt::format(
        "inputs.txt replays the pad for VBlanks {}..{}: load a save state taken at or before "
        "VBlank {} (F7), then run with PS1_INPUT_SCRIPT=@inputs.txt (docs/notes/bug-reports.md).\n",
        s.inputsFrom, s.inputsTo, s.inputsFrom);
  return out;
}


// --- writer ----------------------------------------------------------------

namespace {

bool writeFile(const fs::path &path, const void *data, std::size_t size) {
  std::ofstream f(path, std::ios::binary);
  if (!f)
    return false;
  f.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
  return static_cast<bool>(f);
}

bool writeText(const fs::path &path, const std::string &s) {
  return writeFile(path, s.data(), s.size());
}

} // namespace

fs::path BugReportWriter::write(const BugReportCapture &c) const {
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &c.wallTime);
#else
  localtime_r(&c.wallTime, &local);
#endif
  std::error_code ec;
  fs::create_directories(root_, ec);
  const fs::path dir = uniqueReportDir(root_, reportFolderName(local));
  if (!fs::create_directories(dir / "shots", ec))
    return {};
  bool ok = true;
  ok &= writeText(dir / "report.json", c.info.text());
  ok &= writeText(dir / "note.txt", noteTemplate(c));
  ok &= writeText(dir / "inputs.csv", PadLog::csv(c.inputs));
  if (!c.inputScript.empty())
    ok &= writeText(dir / "inputs.txt", c.inputScript);
  if (c.stateBody && !c.stateBody->empty()) {
    // The save-state file (deflated); dropped when it comes out too big.
    constexpr std::uintmax_t kMaxStateFile = 24u << 20;
    std::string err;
    const fs::path sp = dir / "start.state";
    if (ps1::savestate::writeFile(sp.string(), c.stateInfo, *c.stateBody, err)) {
      std::error_code sec;
      if (fs::file_size(sp, sec) > kMaxStateFile)
        fs::remove(sp, sec);
    }
  }
  for (const auto &[name, data] : c.blobs)
    ok &= writeFile(dir / name, data.data(), data.size());
  for (const auto &[name, text] : c.texts)
    ok &= writeText(dir / name, text);
  if (!c.copies.empty()) {
    fs::create_directories(dir / "settings", ec);
    for (const auto &src : c.copies)
      if (fs::exists(src, ec))
        fs::copy_file(src, dir / "settings" / src.filename(),
                      fs::copy_options::overwrite_existing, ec);
  }
  auto png = [&](const fs::path &path, const BugReportFrame &f) {
    const auto bytes = encodePng(f.rgb.data(), f.w, f.h);
    return !bytes.empty() && writeFile(path, bytes.data(), bytes.size());
  };
  if (!c.current.rgb.empty())
    ok &= png(dir / "screen.png", c.current);
  for (const auto &f : c.shots)
    ok &= png(dir / "shots" / fmt::format("vblank_{:07}.png", f.vblank), f);
  if (!c.states.empty()) {
    std::string csv = stateCsvHeader();
    csv.reserve(csv.size() + c.states.size() * 40);
    char row[128];
    for (const auto &r : c.states)
      csv.append(row, formatStateRow(row, sizeof row, r));
    ok &= writeText(dir / "state.csv", csv);
  }
  ok &= writeText(dir / "events.log", c.events.empty() ? std::string("(no events)\n") : c.events);
  // The log last, so it includes what this report printed so far.
  std::string where;
  std::string log = readLogTail(4u << 20, where);
  if (log.empty())
    log = "(no log: " + where + ")\n";
  ok &= writeText(dir / "log_tail.txt", log);
  // The summary after everything it lists.
  {
    std::vector<std::pair<std::string, uint64_t>> files;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
      const std::string name = e.path().filename().string();
      if (e.is_directory(ec)) {
        uint64_t n = 0;
        for (const auto &f : fs::directory_iterator(e.path(), ec)) {
          (void)f;
          ++n;
        }
        files.emplace_back(name + "/ (" + std::to_string(n) + " files)", 0);
      } else {
        files.emplace_back(name, static_cast<uint64_t>(e.file_size(ec)));
      }
    }
    std::sort(files.begin(), files.end());
    files.emplace_back("summary.txt", 0);
    ok &= writeText(dir / "summary.txt", summaryText(c.summary, files));
  }
  return ok ? dir : fs::path{};
}

bool BugReportWriter::submit(BugReportCapture capture) {
  if (busy_.exchange(true, std::memory_order_acq_rel))
    return false;
  std::lock_guard<std::mutex> lk(threadMtx_);
  if (thread_.joinable())
    thread_.join(); // finished: busy_ was false
  try {
    thread_ = std::thread([this, c = std::move(capture)]() mutable {
      fs::path dir;
      try {
        dir = write(c);
      } catch (const std::exception &e) {
        fmt::print(stderr, "[bugreport] failed: {}\n", e.what());
      } catch (...) {
        fmt::print(stderr, "[bugreport] failed\n");
      }
      try {
        if (onDone)
          onDone(!dir.empty(), dir);
      } catch (...) {
      }
      busy_.store(false, std::memory_order_release);
    });
  } catch (const std::exception &e) { // no thread: drop this report
    fmt::print(stderr, "[bugreport] cannot start the writer: {}\n", e.what());
    busy_.store(false, std::memory_order_release);
    return false;
  }
  return true;
}

bool BugReportWriter::waitIdle(int timeoutMs) const {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (busy()) {
    if (std::chrono::steady_clock::now() >= until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return true;
}

void BugReportWriter::wait() {
  std::lock_guard<std::mutex> lk(threadMtx_);
  if (thread_.joinable())
    thread_.join();
}

BugReportWriter::~BugReportWriter() { wait(); }

} // namespace ps1::debug
