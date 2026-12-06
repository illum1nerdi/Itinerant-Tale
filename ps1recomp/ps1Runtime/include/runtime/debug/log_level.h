#pragma once

// ps1Runtime -- log levels (docs/notes/logging.md).
//
// TRACE < DEBUG < INFO < WARN < ERROR. Two thresholds apply to every line:
//   console: what reaches stdout/the console/smoke's run.log (default INFO);
//   ring:    what is kept in the in-RAM log, so last_played.log and bug
//            reports have context the console hid (default DEBUG, or lower
//            if the console is lower).
// PS1_LOG_LEVEL / --log-level take "info" or "info,dma=trace,cd=debug": a bare
// level sets the console, `tag=level` sets both thresholds for lines whose tag
// (the lowercased `[Tag]` the line starts with) begins with that text.
//
// Hot call sites use PS1_LOG(), which tests the level before formatting: a
// disabled TRACE costs one atomic load. The ~380 older fmt::print sites keep
// working unchanged: the log pump (log_ring.h) classifies each line by its tag
// and wording (classifyLine) and filters there.

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

namespace ps1::log {

enum Level : uint8_t { Trace = 0, Debug, Info, Warn, Error };

const char *levelName(Level l);
/// "trace", "debug", "info", "warn"/"warning", "error" (any case).
bool parseLevel(std::string_view text, Level &out);

struct Filter {
  Level console = Info;
  Level ring = Debug;
  /// Lowercase tag prefix -> level, first match wins.
  std::vector<std::pair<std::string, Level>> tags;

  /// Parses "info,dma=trace,cd=debug". False (with `err`) on a bad token; the
  /// tokens before it are applied.
  bool parse(std::string_view spec, std::string *err = nullptr);
  bool allowsConsole(Level l, std::string_view tag) const;
  bool allowsRing(Level l, std::string_view tag) const;
  /// The lowest level any line could be kept at (the fast-path gate).
  Level floor() const;
};

/// "dma" for "[DMA] Ch6 ...", "" when the line has no leading `[Tag]`.
std::string tagOf(std::string_view line);
/// The level of a line printed without PS1_LOG, from its tag and wording.
Level classifyLine(std::string_view line);

/// The active filter (default: console INFO, ring DEBUG).
const Filter &filter();
/// Replaces the filter; the old one is leaked on purpose (readers hold no lock).
void setFilter(const Filter &f);
/// Applies PS1_LOG_LEVEL if set; returns false with `err` on a bad spec.
bool configureFromEnv(std::string *err = nullptr);

namespace detail {
extern std::atomic<uint8_t> g_floor;
}
/// True when a line of `level` with `tag` (lowercase) would be kept anywhere.
bool enabledSlow(Level level, std::string_view tag);
inline bool enabled(Level level, const char *tag) {
  return level >= detail::g_floor.load(std::memory_order_relaxed) && enabledSlow(level, tag);
}

/// Prints one line (no trailing newline in `line`) at `level`. Goes through
/// the pump's marker when the capture runs, else straight to stderr if the
/// console threshold allows.
void emit(Level level, std::string_view line);

/// Marker the pump understands at the start of a line: kMarker, '0'+level.
constexpr char kMarker = '\x01';

} // namespace ps1::log

/// PS1_LOG(ps1::log::Debug, "cd-trace", "[CD-TRACE] #{} ...", n): formats only
/// when some sink keeps the line. The text should start with "[Tag]" matching
/// `tag` (lowercased).
#define PS1_LOG(level, tag, ...)                                                                   \
  do {                                                                                             \
    if (::ps1::log::enabled((level), (tag)))                                                       \
      ::ps1::log::emit((level), ::fmt::format(__VA_ARGS__));                                       \
  } while (0)
