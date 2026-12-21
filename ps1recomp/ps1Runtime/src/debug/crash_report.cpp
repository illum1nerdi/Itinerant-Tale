// Crash reports to GitHub. See runtime/debug/crash_report.h.

#include <runtime/debug/crash_report.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

namespace ps1::debug {

const char *crashPlatformName() {
#if defined(__ANDROID__)
#if defined(__aarch64__)
  return "android-arm64";
#elif defined(__x86_64__)
  return "android-x64";
#else
  return "android";
#endif
#elif defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
  return "windows-arm64";
#else
  return "windows-x64";
#endif
#elif defined(__APPLE__)
  return "macos";
#elif defined(__linux__)
#if defined(__aarch64__)
  return "linux-arm64";
#else
  return "linux-x64";
#endif
#else
  return "unknown";
#endif
}

namespace {

std::vector<std::string_view> splitLines(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t start = 0;
  while (start < s.size()) {
    std::size_t nl = s.find('\n', start);
    if (nl == std::string_view::npos)
      nl = s.size();
    std::string_view line = s.substr(start, nl - start);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    out.push_back(line);
    start = nl + 1;
  }
  return out;
}

bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}

/// Content that goes inside a ``` block must not close it.
std::string fenceSafe(std::string_view s) {
  std::string out(s);
  for (std::size_t p; (p = out.find("```")) != std::string::npos;)
    out.replace(p, 3, "'''");
  return out;
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

bool isSep(char ch) { return ch == '/' || ch == '\\'; }

uint32_t fnv1a(std::string_view s) {
  uint32_t h = 2166136261u;
  for (unsigned char ch : s) {
    h ^= ch;
    h *= 16777619u;
  }
  return h;
}

std::string slurp(const std::filesystem::path &p, std::size_t maxBytes) {
  std::ifstream f(p, std::ios::binary);
  if (!f)
    return {};
  f.seekg(0, std::ios::end);
  const std::streamoff size = f.tellg();
  if (size <= 0)
    return {};
  const std::streamoff start =
      size > static_cast<std::streamoff>(maxBytes) ? size - static_cast<std::streamoff>(maxBytes) : 0;
  f.seekg(start);
  std::string out(static_cast<std::size_t>(size - start), '\0');
  f.read(out.data(), static_cast<std::streamsize>(out.size()));
  out.resize(static_cast<std::size_t>(f.gcount()));
  if (start > 0) { // drop the partial first line
    const std::size_t nl = out.find('\n');
    out.erase(0, nl == std::string::npos ? out.size() : nl + 1);
  }
  return out;
}

} // namespace

CrashSummary parseCrashLog(std::string_view log, std::size_t tailLines) {
  CrashSummary c;
  const std::vector<std::string_view> lines = splitLines(log);
  const std::string tag = std::string(kCrashStackTag) + " ";
  std::size_t reasonAt = lines.size();
  for (std::size_t i = lines.size(); i-- > 0;) {
    const std::string_view l = lines[i];
    if (!startsWith(l, tag))
      continue;
    const std::string_view rest = l.substr(tag.size());
    if (startsWith(rest, "build ")) {
      if (c.build.empty() && c.frames.empty()) {
        // "build <commit> <platform> stack: +A +B ?C"
        std::string_view r = rest.substr(6);
        const std::size_t sp1 = r.find(' ');
        c.build = std::string(r.substr(0, sp1));
        if (sp1 != std::string_view::npos) {
          r = r.substr(sp1 + 1);
          const std::size_t sp2 = r.find(' ');
          c.platform = std::string(r.substr(0, sp2));
          const std::size_t st = r.find("stack:");
          if (st != std::string_view::npos) {
            std::string_view f = r.substr(st + 6);
            while (!(f = trim(f)).empty()) {
              const std::size_t sp = f.find(' ');
              c.frames.emplace_back(f.substr(0, sp));
              if (sp == std::string_view::npos)
                break;
              f.remove_prefix(sp + 1);
            }
          }
        }
      }
      continue;
    }
    c.reason = std::string(trim(rest));
    c.found = true;
    reasonAt = i;
    break;
  }
  if (!c.found)
    return c;
  std::size_t begin = reasonAt;
  std::size_t taken = 0;
  while (begin > 0 && taken < tailLines) {
    const std::string_view l = lines[begin - 1];
    if (startsWith(l, "=== last played log"))
      break;
    --begin;
    ++taken;
  }
  for (std::size_t i = begin; i < reasonAt; ++i)
    if (!startsWith(lines[i], tag))
      c.logTail.emplace_back(lines[i]);
  return c;
}

std::string crashKind(const CrashSummary &c) {
  std::string k = c.reason;
  for (const char *cut : {" at ", " on thread ", " (thread "}) {
    const std::size_t p = k.find(cut);
    if (p != std::string::npos)
      k.erase(p);
  }
  // A long exception message keeps its first line's start only.
  if (k.size() > 120)
    k = k.substr(0, 117) + "...";
  return k.empty() ? std::string("unknown crash") : k;
}

std::string crashSignature(const CrashSummary &c) {
  std::string key = crashKind(c) + "|" + c.build + "|" + c.platform;
  int used = 0;
  for (const std::string &f : c.frames) {
    if (f.empty() || f[0] != '+')
      continue;
    key += "|" + f;
    if (++used == 4)
      break;
  }
  char buf[16];
  std::snprintf(buf, sizeof buf, "%08x", fnv1a(key));
  return buf;
}

std::string redactPersonal(std::string_view text, const std::vector<std::string> &homeDirs,
                           std::string_view userName) {
  std::string out(text);
  // Home folders first (longest first, so a nested one wins).
  std::vector<std::string> homes;
  for (const std::string &h : homeDirs) {
    std::string t = h;
    while (t.size() > 1 && isSep(t.back()))
      t.pop_back();
    if (t.size() >= 3)
      homes.push_back(t);
  }
  std::sort(homes.begin(), homes.end(),
            [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
  auto norm = [](std::string s) {
    for (char &ch : s)
      ch = ch == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
  };
  for (const std::string &h : homes) {
    const std::string nh = norm(h);
    std::string nout = norm(out);
    std::size_t p = 0;
    while ((p = nout.find(nh, p)) != std::string::npos) {
      const std::size_t end = p + nh.size();
      if (end < nout.size() && nout[end] != '/' && nout[end] != '"' && nout[end] != '\'' &&
          !std::isspace(static_cast<unsigned char>(nout[end]))) {
        p = end; // "C:\Users\bob" must not eat "C:\Users\bobby"
        continue;
      }
      out.replace(p, nh.size(), "~");
      nout.replace(p, nh.size(), "~");
      p += 1;
    }
  }
  // Any other profile folder.
  {
    const std::string l = lower(out);
    std::string res;
    std::size_t i = 0;
    while (i < out.size()) {
      std::size_t nameAt = std::string::npos;
      if (i + 7 <= out.size() && isSep(out[i]) && l.compare(i + 1, 5, "users") == 0 &&
          isSep(out[i + 6]))
        nameAt = i + 7;
      else if (i + 6 <= out.size() && isSep(out[i]) && l.compare(i + 1, 4, "home") == 0 &&
               isSep(out[i + 5]))
        nameAt = i + 6;
      if (nameAt != std::string::npos) {
        std::size_t e = nameAt;
        while (e < out.size() && !isSep(out[e]) && out[e] != '"' && out[e] != '\'' &&
               out[e] != '\n' && out[e] != ':')
          ++e;
        res.append(out, i, nameAt - i);
        if (e > nameAt) {
          const std::string name = lower(std::string_view(out).substr(nameAt, e - nameAt));
          const bool shared = name == "public" || name == "default" || name == "all users";
          res += shared ? out.substr(nameAt, e - nameAt) : std::string("<user>");
        }
        i = e;
        continue;
      }
      res += out[i++];
    }
    out = std::move(res);
  }
  // The user name as a path component anywhere else.
  if (userName.size() >= 2) {
    const std::string nu = lower(userName);
    std::string l = lower(out);
    std::size_t p = 0;
    while ((p = l.find(nu, p)) != std::string::npos) {
      const std::size_t end = p + nu.size();
      const bool leftOk = p > 0 && isSep(out[p - 1]);
      const bool rightOk = end == out.size() || isSep(out[end]) || out[end] == '"' ||
                           std::isspace(static_cast<unsigned char>(out[end]));
      if (leftOk && rightOk) {
        out.replace(p, nu.size(), "<user>");
        l.replace(p, nu.size(), "<user>");
        p += 6;
      } else {
        p = end;
      }
    }
  }
  return out;
}

std::string crashReportMarkdown(const CrashSummary &c, const CrashFiles &files,
                                const CrashReportLimits &limits) {
  std::string md;
  md += "**Crash:** " + (c.found ? fenceSafe(c.reason) : std::string("(no crash line in the log)")) +
        "\n";
  md += "**Build:** " + (c.build.empty() ? std::string("unknown") : c.build) + " (" +
        (c.platform.empty() ? std::string(crashPlatformName()) : c.platform) + ")\n";
  md += "**Signature:** " + crashSignature(c) + "\n\n";

  md += "**Call stack** (`+` = offset in ItinerantTale, innermost first):\n```\n";
  if (c.frames.empty()) {
    md += "(not recorded by this build)\n";
  } else {
    std::string line;
    for (std::size_t i = 0; i < c.frames.size(); ++i) {
      line += (i ? " " : "") + c.frames[i];
      if ((i + 1) % 8 == 0) {
        md += line + "\n";
        line.clear();
      }
    }
    if (!line.empty())
      md += line + "\n";
  }
  md += "```\n";

  if (limits.state && !files.stateCsv.empty()) {
    const std::vector<std::string_view> rows = splitLines(files.stateCsv);
    std::string_view header, last;
    for (std::string_view r : rows) {
      if (trim(r).empty())
        continue;
      if (header.empty() && startsWith(r, "vblank"))
        header = r;
      else
        last = r;
    }
    if (!header.empty() && !last.empty()) {
      md += "\n**Where** (game state at the crash):\n```\n" + fenceSafe(header) + "\n" +
            fenceSafe(last) + "\n```\n";
    }
  }

  if (limits.events > 0 && !files.eventsLog.empty()) {
    std::vector<std::string_view> ev;
    for (std::string_view l : splitLines(files.eventsLog))
      if (!trim(l).empty())
        ev.push_back(l);
    const std::size_t from = ev.size() > limits.events ? ev.size() - limits.events : 0;
    if (from < ev.size()) {
      md += "\n**Last events:**\n```\n";
      for (std::size_t i = from; i < ev.size(); ++i)
        md += fenceSafe(ev[i].substr(0, 300)) + "\n";
      md += "```\n";
    }
  }

  if (limits.logLines > 0 && !c.logTail.empty()) {
    const std::size_t from =
        c.logTail.size() > limits.logLines ? c.logTail.size() - limits.logLines : 0;
    md += "\n**Log before the crash:**\n```\n";
    for (std::size_t i = from; i < c.logTail.size(); ++i)
      md += fenceSafe(std::string_view(c.logTail[i]).substr(0, 300)) + "\n";
    md += "```\n";
  }

  const std::string_view inputs = trim(files.inputsTxt);
  if (!inputs.empty() && inputs.size() <= limits.inputsBytes) {
    md += "\n**Pad input, last 5 minutes** (`PS1_INPUT_SCRIPT`):\n```\n" + fenceSafe(inputs) +
          "\n```\n";
  }
  return md;
}

std::string crashIssueTitle(const CrashSummary &c) {
  return "Crash: " + crashKind(c) + " [" + crashSignature(c) + "]";
}

std::string urlEncode(std::string_view s) {
  static const char *hex = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() * 3);
  for (unsigned char ch : s) {
    if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
      out += static_cast<char>(ch);
    } else {
      out += '%';
      out += hex[ch >> 4];
      out += hex[ch & 15];
    }
  }
  return out;
}

std::string crashIssueUrl(const CrashSummary &c, const CrashFiles &files, std::size_t maxUrl,
                          bool *trimmed) {
  const std::string base = "https://github.com/" + std::string(kCrashIssueRepo) +
                           "/issues/new?template=" + std::string(kCrashIssueTemplate) +
                           "&title=" + urlEncode(crashIssueTitle(c)) + "&" +
                           std::string(kCrashIssueField) + "=";
  // Smaller and smaller reports, the first that fits wins.
  const CrashReportLimits steps[] = {
      {25, 40, 4000, true}, {25, 20, 1500, true}, {15, 10, 0, true},
      {8, 0, 0, true},      {3, 0, 0, true},      {0, 0, 0, false},
  };
  std::string url;
  for (std::size_t i = 0; i < std::size(steps); ++i) {
    std::string md = crashReportMarkdown(c, files, steps[i]);
    if (i > 0)
      md += "\n_Shortened to fit the link: the full report is on your clipboard, paste it "
            "below if you like._\n";
    url = base + urlEncode(md);
    if (trimmed)
      *trimmed = i > 0;
    if (url.size() <= maxUrl)
      return url;
  }
  // Even the smallest is too long (a huge exception message): cut hard, never
  // inside a %XX escape.
  if (url.size() > maxUrl) {
    url.resize(maxUrl);
    const std::size_t pct = url.rfind('%');
    if (pct != std::string::npos && pct + 3 > url.size())
      url.resize(pct);
  }
  return url;
}

std::vector<std::filesystem::path> unhandledCrashLogs(const std::filesystem::path &crashDir) {
  namespace fs = std::filesystem;
  std::vector<fs::path> out;
  std::error_code ec;
  if (!fs::is_directory(crashDir, ec))
    return out;
  for (fs::directory_iterator it(crashDir, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path &p = it->path();
    const std::string name = p.filename().string();
    // crash_<stamp>.log only, not crash_<stamp>.events.log
    if (!startsWith(name, "crash_") || p.extension() != ".log" ||
        p.stem().string().find('.') != std::string::npos)
      continue;
    fs::path handled = p;
    handled.replace_extension(".handled");
    if (fs::exists(handled, ec))
      continue;
    out.push_back(p);
  }
  // crash_YYYYMMDD-HHMMSS sorts by time.
  std::sort(out.begin(), out.end(), [](const fs::path &a, const fs::path &b) {
    return a.filename().string() > b.filename().string();
  });
  return out;
}

void markCrashHandled(const std::filesystem::path &crashLog) {
  std::filesystem::path handled = crashLog;
  handled.replace_extension(".handled");
  std::ofstream(handled, std::ios::binary) << "answered\n";
}

CrashFiles readCrashFiles(const std::filesystem::path &crashLog) {
  CrashFiles f;
  f.log = slurp(crashLog, 256u << 10); // the end is what matters
  std::filesystem::path base = crashLog;
  base.replace_extension();
  const std::string b = base.string();
  f.stateCsv = slurp(b + ".state.csv", 64u << 10);
  if (!f.stateCsv.empty() && !startsWith(f.stateCsv, "vblank")) {
    // The tail lost the header: put it back from the first line.
    std::ifstream in(b + ".state.csv", std::ios::binary);
    std::string header;
    if (std::getline(in, header) && startsWith(header, "vblank"))
      f.stateCsv = header + "\n" + f.stateCsv;
  }
  f.eventsLog = slurp(b + ".events.log", 64u << 10);
  f.inputsTxt = slurp(b + ".inputs.txt", 64u << 10);
  return f;
}

} // namespace ps1::debug
