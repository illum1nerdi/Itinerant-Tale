#pragma once

// ps1Runtime -- crash reports to GitHub (docs/notes/crash-reports.md).
//
// After a crash the next launch offers to report it. The player sees the exact
// text first; "Report on GitHub" opens the browser on a new issue with that
// text filled in (their own account submits it), and copies the full report to
// the clipboard. No token, no server, nothing is sent without the player.
//
// The report is plain text built from the crash files (crashes/crash_*.log,
// .state.csv, .events.log, .inputs.txt): no RAM, VRAM, screenshots, saves or
// disc bytes. Home folders and user names are redacted.
//
// Everything here is pure (no SDL, no globals) and unit tested
// (test_crash_report.cpp); the prompt itself is in crash_prompt.cpp.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ps1::debug {

/// The repository crash issues go to.
inline constexpr std::string_view kCrashIssueRepo = "illum1nerdi/Itinerant-Tale";
/// The issue form (.github/ISSUE_TEMPLATE/<this>) and its field ids.
inline constexpr std::string_view kCrashIssueTemplate = "crash.yml";
inline constexpr std::string_view kCrashIssueField = "report";
/// GitHub refuses (or browsers cut) URLs much past 8 KB.
inline constexpr std::size_t kCrashIssueUrlMax = 7500;

/// Tag that starts the crash lines in a crash log.
inline constexpr const char *kCrashStackTag = "[CRASH]";
/// "windows-x64", "linux-x64", "android-arm64"...
const char *crashPlatformName();

/// What a crash log says about the crash.
struct CrashSummary {
  bool found = false;
  std::string reason;   // "unhandled exception 0xC0000005 (access violation) at ..."
  std::string build;    // commit, "abc1234567" ("+dirty" kept)
  std::string platform; // crashPlatformName() of the build that crashed
  std::vector<std::string> frames; // "+1A2B3" (offset in our exe) or "?7FF0..." (elsewhere)
  std::vector<std::string> logTail; // the log lines just before the crash, oldest first
};

/// Reads the last crash in a crash log (last_played.log or crashes/crash_*.log).
/// Logs from before call stacks were added still give `reason`.
CrashSummary parseCrashLog(std::string_view log, std::size_t tailLines = 40);

/// `reason` without addresses, thread ids or exception text that varies run to
/// run: "unhandled exception 0xC0000005 (access violation)", "fatal signal 11
/// (segmentation fault)", "std::terminate: vector::_M_range_check", "abort()".
std::string crashKind(const CrashSummary &c);

/// 8 hex digits naming a crash: the kind plus the first few frames inside our
/// exe. The same bug in the same build gives the same signature, so duplicate
/// issues are easy to find (it is in the title).
std::string crashSignature(const CrashSummary &c);

/// Removes personal paths: each of `homeDirs` (matched case-insensitively,
/// with either slash) becomes "~", and any other C:\Users\<name>, /home/<name>
/// or /Users/<name> becomes .../<user>. `userName` (if not empty) is replaced
/// where it appears as a whole path component.
std::string redactPersonal(std::string_view text, const std::vector<std::string> &homeDirs,
                           std::string_view userName);

/// The crash files of one crash, as read from disk.
struct CrashFiles {
  std::string log;       // crash_<stamp>.log
  std::string stateCsv;  // crash_<stamp>.state.csv
  std::string eventsLog; // crash_<stamp>.events.log
  std::string inputsTxt; // crash_<stamp>.inputs.txt
};

/// Which parts go in a report, in order of priority (the issue link drops the
/// later ones first when it runs out of room).
struct CrashReportLimits {
  std::size_t events = 25;      // last N lines of events.log
  std::size_t logLines = 40;    // last N log lines before the crash
  std::size_t inputsBytes = 4000; // inputs.txt only if it is at most this long
  bool state = true;            // the last state.csv row
};

/// The report as Markdown (what the player previews, what goes to the
/// clipboard and the issue). Personal paths already redacted by the caller.
std::string crashReportMarkdown(const CrashSummary &c, const CrashFiles &files,
                                const CrashReportLimits &limits = {});

/// "Crash: unhandled exception 0xC0000005 (access violation) [1a2b3c4d]".
std::string crashIssueTitle(const CrashSummary &c);

/// Percent-encodes everything but unreserved characters (RFC 3986).
std::string urlEncode(std::string_view s);

/// The new-issue link for a report, shrinking the report (fewer events, no
/// log, no inputs) until the link fits in `maxUrl`. `trimmed` says whether
/// anything was left out (the full text is on the clipboard).
std::string crashIssueUrl(const CrashSummary &c, const CrashFiles &files,
                          std::size_t maxUrl = kCrashIssueUrlMax, bool *trimmed = nullptr);

/// The crash logs in `crashDir` (crash_*.log) not yet answered (no
/// crash_<stamp>.handled beside them), newest first.
std::vector<std::filesystem::path> unhandledCrashLogs(const std::filesystem::path &crashDir);
/// Marks a crash answered (writes crash_<stamp>.handled).
void markCrashHandled(const std::filesystem::path &crashLog);
/// Reads crash_<stamp>.log and its .state.csv/.events.log/.inputs.txt.
CrashFiles readCrashFiles(const std::filesystem::path &crashLog);

} // namespace ps1::debug
