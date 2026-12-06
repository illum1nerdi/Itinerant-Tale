#include <runtime/debug/log_level.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace ps1::log {

namespace detail {
std::atomic<uint8_t> g_floor{Debug};
}

namespace {
std::atomic<const Filter *> g_filter{nullptr};
// Set by the capture (log_ring.cpp) once fds 1/2 feed the pump.
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
std::string lowerStr(std::string_view s) {
  std::string o(s);
  std::transform(o.begin(), o.end(), o.begin(), lower);
  return o;
}
std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}
bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool contains(std::string_view s, std::string_view p) { return s.find(p) != std::string_view::npos; }
} // namespace

const char *levelName(Level l) {
  static const char *n[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR"};
  return n[l <= Error ? l : Error];
}

bool parseLevel(std::string_view text, Level &out) {
  const std::string t = lowerStr(trim(text));
  if (t == "trace")
    out = Trace;
  else if (t == "debug")
    out = Debug;
  else if (t == "info")
    out = Info;
  else if (t == "warn" || t == "warning")
    out = Warn;
  else if (t == "error")
    out = Error;
  else
    return false;
  return true;
}

bool Filter::parse(std::string_view spec, std::string *err) {
  while (!spec.empty()) {
    const auto comma = spec.find(',');
    std::string_view tok = trim(spec.substr(0, comma));
    spec = comma == std::string_view::npos ? std::string_view{} : spec.substr(comma + 1);
    if (tok.empty())
      continue;
    Level lv;
    if (const auto eq = tok.find('='); eq != std::string_view::npos) {
      if (!parseLevel(tok.substr(eq + 1), lv)) {
        if (err)
          *err = "bad log level in '" + std::string(tok) + "'";
        return false;
      }
      std::string tag = lowerStr(trim(tok.substr(0, eq)));
      if (!tag.empty() && tag.front() == '[')
        tag.erase(0, 1);
      if (!tag.empty() && tag.back() == ']')
        tag.pop_back();
      tags.emplace_back(std::move(tag), lv);
    } else {
      if (!parseLevel(tok, lv)) {
        if (err)
          *err = "bad log level '" + std::string(tok) + "'";
        return false;
      }
      console = lv;
      ring = std::min(lv, Debug);
    }
  }
  return true;
}

bool Filter::allowsConsole(Level l, std::string_view tag) const {
  for (const auto &[prefix, lv] : tags)
    if (startsWith(tag, prefix))
      return l >= lv;
  return l >= console;
}

bool Filter::allowsRing(Level l, std::string_view tag) const {
  for (const auto &[prefix, lv] : tags)
    if (startsWith(tag, prefix))
      return l >= std::min(lv, ring);
  return l >= ring;
}

Level Filter::floor() const {
  Level f = std::min(console, ring);
  for (const auto &t : tags)
    f = std::min(f, t.second);
  return f;
}

std::string tagOf(std::string_view line) {
  if (line.empty() || line.front() != '[')
    return {};
  const auto end = line.find(']');
  if (end == std::string_view::npos || end > 24)
    return {};
  std::string t = lowerStr(line.substr(1, end - 1));
  // "[Frame 12]" -> "frame": the tag is the first word.
  if (const auto sp = t.find(' '); sp != std::string::npos)
    t.erase(sp);
  return t;
}

Level classifyLine(std::string_view line) {
  // Per-transfer / per-frame counters.
  if (startsWith(line, "[DMA]") || startsWith(line, "[Frame "))
    return Trace;
  // Subsystem detail.
  if (startsWith(line, "[CD-TRACE]") || startsWith(line, "[script]") ||
      startsWith(line, "[EVT-DISABLE]") || startsWith(line, "[auto]") ||
      startsWith(line, "[stall]") || startsWith(line, "[WGUARD]"))
    return Debug;
  if (contains(line, "[DISPATCH]") || contains(line, "FATAL") || contains(line, "unmapped call") ||
      startsWith(line, "[CRASH]") || startsWith(line, "[ERROR]") ||
      startsWith(line, "ERROR") || contains(line, "Exception") || contains(line, "Failed") ||
      contains(line, "failed") || contains(line, "abort") || contains(line, "Assertion"))
    return Error;
  if (contains(line, "WARN") || contains(line, "warning") || contains(line, "timeout") ||
      contains(line, "unregistered") || contains(line, "[bugreport] still"))
    return Warn;
  return Info;
}

const Filter &filter() {
  const Filter *f = g_filter.load(std::memory_order_acquire);
  if (f)
    return *f;
  static const Filter def;
  return def;
}

void setFilter(const Filter &f) {
  auto *copy = new Filter(f);
  g_filter.store(copy, std::memory_order_release);
  detail::g_floor.store(copy->floor(), std::memory_order_relaxed);
}

bool configureFromEnv(std::string *err) {
  const char *e = std::getenv("PS1_LOG_LEVEL");
  if (!e || !*e)
    return true;
  Filter f = filter();
  const bool ok = f.parse(e, err);
  setFilter(f);
  return ok;
}

bool enabledSlow(Level level, std::string_view tag) {
  const Filter &f = filter();
  if (f.tags.empty())
    return level >= f.console || level >= f.ring;
  const std::string t = lowerStr(tag);
  return f.allowsConsole(level, t) || f.allowsRing(level, t);
}

} // namespace ps1::log
