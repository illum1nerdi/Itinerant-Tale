// The "report last crash?" dialog. See runtime/debug/crash_prompt.h and
// runtime/debug/crash_report.h (the report itself, unit tested).

#include <runtime/debug/crash_prompt.h>
#include <runtime/debug/crash_report.h>

#include <SDL2/SDL.h>
#include <fmt/format.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace ps1::debug {
namespace {

bool envSet(const char *name) {
  const char *e = std::getenv(name);
  return e && *e && std::string(e) != "0";
}

std::string fileUrl(const std::filesystem::path &p) {
  std::string g = std::filesystem::absolute(p).generic_string();
  std::string out = "file://";
  if (!g.empty() && g[0] != '/')
    out += '/'; // file:///C:/...
  for (char ch : g)
    out += ch == ' ' ? std::string("%20") : std::string(1, ch);
  return out;
}

CrashFiles redacted(CrashFiles f) {
  std::vector<std::string> homes;
  for (const char *v : {"HOME", "USERPROFILE"})
    if (const char *e = std::getenv(v); e && *e)
      homes.emplace_back(e);
  std::string user;
  for (const char *v : {"USERNAME", "USER"})
    if (const char *e = std::getenv(v); e && *e) {
      user = e;
      break;
    }
  f.log = redactPersonal(f.log, homes, user);
  f.stateCsv = redactPersonal(f.stateCsv, homes, user);
  f.eventsLog = redactPersonal(f.eventsLog, homes, user);
  f.inputsTxt = redactPersonal(f.inputsTxt, homes, user);
  return f;
}

} // namespace

void offerCrashReport(const std::filesystem::path &crashDir) {
  namespace fs = std::filesystem;
  for (const char *v : {"PS1_NO_CRASH_PROMPT", "PS1_INPUT_SCRIPT", "PS1_SHOT_DIR", "PS1_TEST_CRASH"})
    if (envSet(v))
      return;
  std::error_code ec;
  if (crashDir.empty() || fs::exists(crashDir / "no_crash_prompt", ec))
    return;
  const std::vector<fs::path> logs = unhandledCrashLogs(crashDir);
  if (logs.empty())
    return;
  const fs::path &newest = logs.front();
  auto answered = [&]() {
    for (const fs::path &p : logs) // older unanswered ones too: ask once
      markCrashHandled(p);
  };

  const CrashFiles files = redacted(readCrashFiles(newest));
  const CrashSummary crash = parseCrashLog(files.log);
  const std::string report = "### What were you doing when it crashed?\n\n(Please describe)\n\n" +
                             crashReportMarkdown(crash, files);
  fs::path reportPath = newest;
  reportPath.replace_extension(".report.md");
  auto writeReport = [&]() {
    std::ofstream(reportPath, std::ios::binary) << report;
  };

  // "crash_20261219-045012" -> "2026-12-19 04:50"
  std::string when = newest.stem().string();
  if (when.size() >= 21)
    when = when.substr(6, 4) + "-" + when.substr(10, 2) + "-" + when.substr(12, 2) + " " +
           when.substr(15, 2) + ":" + when.substr(17, 2);

  const std::string message = fmt::format(
      "Itinerant Tale closed unexpectedly the last time it ran ({}).\n\n"
      "You can report it on GitHub so it can be fixed. Your browser opens a new issue "
      "with the crash details filled in. Nothing is sent until you press Submit there "
      "(you need a free GitHub account).\n\n"
      "The report holds where the game crashed, the game state, recent events and pad "
      "input. It holds no saves, screenshots, game data or personal folders. "
      "Choose \"Show report\" to read it first.",
      when);

  enum { kReport = 1, kShow, kLater, kNever };
  const SDL_MessageBoxButtonData buttons[] = {
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, kReport, "Report on GitHub"},
      {0, kShow, "Show report"},
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, kLater, "Not now"},
      {0, kNever, "Don't ask again"},
  };
  SDL_MessageBoxData box{};
  box.flags = SDL_MESSAGEBOX_INFORMATION;
  box.title = "Itinerant Tale crashed last time";
  box.message = message.c_str();
  box.numbuttons = static_cast<int>(SDL_arraysize(buttons));
  box.buttons = buttons;

  for (int shown = 0; shown < 8; ++shown) {
    int choice = kLater;
    if (SDL_ShowMessageBox(&box, &choice) != 0) {
      fmt::print(stderr, "[crash-report] could not show the dialog: {}\n", SDL_GetError());
      return; // ask again next launch
    }
    switch (choice) {
    case kReport: {
      writeReport();
      bool trimmed = false;
      const std::string url = crashIssueUrl(crash, files, kCrashIssueUrlMax, &trimmed);
      SDL_SetClipboardText(report.c_str());
      const int rc = SDL_OpenURL(url.c_str());
      fmt::print("[crash-report] {} opened the GitHub issue form for {} (signature {}{})\n",
                 rc == 0 ? "" : "FAILED:", newest.filename().string(), crashSignature(crash),
                 trimmed ? ", shortened; full text on the clipboard" : "");
      if (rc != 0) {
        const std::string fallback = fmt::format(
            "The browser could not be opened. The report is on your clipboard and in\n{}\n\n"
            "Please open https://github.com/{}/issues/new?template={} and paste it.",
            reportPath.string(), kCrashIssueRepo, kCrashIssueTemplate);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Crash report", fallback.c_str(),
                                 nullptr);
      }
      answered();
      return;
    }
    case kShow:
      writeReport();
      if (SDL_OpenURL(fileUrl(reportPath).c_str()) != 0) {
        const std::string where = "The report is saved here:\n" + reportPath.string();
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Crash report", where.c_str(),
                                 nullptr);
      }
      continue; // ask again
    case kNever:
      std::ofstream(crashDir / "no_crash_prompt", std::ios::binary)
          << "Delete this file to be asked about crash reports again.\n";
      answered();
      return;
    default:
      answered();
      return;
    }
  }
}

} // namespace ps1::debug
