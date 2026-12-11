// ps1Runtime -- the host string table; see runtime/ui/strings.h.

#include "runtime/ui/strings.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <utility>

#include <toml.hpp>

// Generated at configure time from assets/lang/en.toml (CMakeLists.txt).
extern const unsigned char kEmbeddedEnToml[];
extern const unsigned long kEmbeddedEnTomlSize;
// The other languages (strings_lang_embedded.cpp, same place).
struct EmbeddedLang {
  const char *code;
  const unsigned char *data;
  unsigned long size;
};
extern const EmbeddedLang kEmbeddedLangs[];
extern const int kEmbeddedLangCount;

namespace ps1::ui {

namespace {

using Table = std::map<std::string, std::string, std::less<>>;

struct State {
  std::mutex mu;
  Table table;
  Table lang;                // the active translation, over `table`
  std::string langCode = "en";
  std::set<std::string> warned;
  bool loaded = false;
  std::map<std::string, Table, std::less<>> others; // textIn's parsed translations
};

State &state() {
  static State s;
  return s;
}

void flatten(const std::string &prefix, const toml::value &v, Table &out) {
  if (v.is_table()) {
    for (const auto &[k, child] : v.as_table())
      flatten(prefix.empty() ? k : prefix + "." + k, child, out);
  } else if (v.is_string()) {
    out[prefix] = v.as_string();
  }
}

bool parseInto(std::string_view text, Table &out, std::string &err) {
  try {
    const toml::value doc = toml::parse_str(std::string(text));
    flatten("", doc, out);
    return true;
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
}

// The embedded English, merged on first use. Caller holds the lock.
void ensureLoaded(State &s) {
  if (s.loaded)
    return;
  s.loaded = true;
  std::string err;
  const std::string_view text(reinterpret_cast<const char *>(kEmbeddedEnToml),
                              static_cast<size_t>(kEmbeddedEnTomlSize));
  if (!parseInto(text, s.table, err))
    std::fprintf(stderr, "[strings] the embedded en.toml does not parse: %s\n", err.c_str());
}

// Looks `id` up; on a miss logs once and returns false.
bool lookup(std::string_view id, std::string &out) {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  ensureLoaded(s);
  if (!s.lang.empty()) {
    const auto lt = s.lang.find(id);
    if (lt != s.lang.end()) {
      out = lt->second;
      return true;
    }
  }
  const auto it = s.table.find(id);
  if (it != s.table.end()) {
    out = it->second;
    return true;
  }
  if (s.warned.insert(std::string(id)).second)
    std::fprintf(stderr, "[strings] missing string id: %.*s\n", static_cast<int>(id.size()),
                 id.data());
  return false;
}

} // namespace

namespace strings {

std::string fill(std::string_view f, const std::vector<TrArg> &args) {
  std::string out;
  out.reserve(f.size() + 16);
  for (size_t i = 0; i < f.size(); ++i) {
    const char c = f[i];
    if (c == '{' && i + 1 < f.size() && f[i + 1] == '{') {
      out += '{';
      ++i;
    } else if (c == '}' && i + 1 < f.size() && f[i + 1] == '}') {
      out += '}';
      ++i;
    } else if (c == '{') {
      const size_t close = f.find('}', i + 1);
      if (close == std::string_view::npos) {
        out += c;
        continue;
      }
      const std::string_view name = f.substr(i + 1, close - i - 1);
      const auto a = std::find_if(args.begin(), args.end(),
                                  [&](const TrArg &x) { return x.name == name; });
      if (a != args.end())
        out += a->value;
      else
        out.append(f.substr(i, close - i + 1)); // unknown: left as written
      i = close;
    } else {
      out += c;
    }
  }
  return out;
}

bool loadText(std::string_view text, std::string &err) {
  Table add;
  if (!parseInto(text, add, err))
    return false;
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  ensureLoaded(s);
  for (auto &[k, v] : add)
    s.table[k] = std::move(v);
  return true;
}

bool loadFile(const std::string &path, std::string &err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    err = "cannot open " + path;
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return loadText(ss.str(), err);
}

void reset() {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  s.table.clear();
  s.lang.clear();
  s.langCode = "en";
  s.warned.clear();
  s.loaded = false;
}

std::vector<std::string> ids() {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  ensureLoaded(s);
  std::vector<std::string> out;
  for (const auto &kv : s.table)
    out.push_back(kv.first);
  return out;
}

bool setLanguage(std::string_view code) {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  ensureLoaded(s);
  if (code == "en" || code.empty()) {
    s.lang.clear();
    s.langCode = "en";
    return true;
  }
  for (int i = 0; i < kEmbeddedLangCount; ++i) {
    if (code != kEmbeddedLangs[i].code)
      continue;
    Table add;
    std::string err;
    const std::string_view text(reinterpret_cast<const char *>(kEmbeddedLangs[i].data),
                                static_cast<size_t>(kEmbeddedLangs[i].size));
    if (!parseInto(text, add, err)) {
      std::fprintf(stderr, "[strings] the embedded %s.toml does not parse: %s\n",
                   kEmbeddedLangs[i].code, err.c_str());
      return false;
    }
    s.lang = std::move(add);
    s.langCode = std::string(code);
    return true;
  }
  return false;
}

std::string language() {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  return s.langCode;
}

std::vector<std::string> languages() {
  std::vector<std::string> out{"en"};
  for (int i = 0; i < kEmbeddedLangCount; ++i)
    out.emplace_back(kEmbeddedLangs[i].code);
  return out;
}

std::string languageName(std::string_view code) {
  // Each in its own language, so a player can find theirs whatever is shown.
  static const std::pair<const char *, const char *> kNames[] = {
      {"en", "English"},          {"fr", "Fran\xC3\xA7" "ais"}, {"it", "Italiano"},
      {"de", "Deutsch"},          {"es", "Espa\xC3\xB1ol"},    {"ja", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"}};
  for (const auto &[c, name] : kNames)
    if (code == c)
      return name;
  return std::string(code);
}

bool machineTranslated(std::string_view code) {
  for (int i = 0; i < kEmbeddedLangCount; ++i) {
    if (code != kEmbeddedLangs[i].code)
      continue;
    const std::string_view text(reinterpret_cast<const char *>(kEmbeddedLangs[i].data),
                                static_cast<size_t>(kEmbeddedLangs[i].size));
    // The flag sits on its own line near the top (tools/check_strings.py).
    return text.find("\nreview = \"machine\"") != std::string_view::npos ||
           text.rfind("review = \"machine\"", 0) == 0;
  }
  return false;
}

std::string textIn(std::string_view code, std::string_view id) {
  {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    ensureLoaded(s);
    if (code != "en") {
      auto it = s.others.find(code);
      if (it == s.others.end()) {
        Table t;
        for (int i = 0; i < kEmbeddedLangCount; ++i)
          if (code == kEmbeddedLangs[i].code) {
            std::string err;
            parseInto(std::string_view(reinterpret_cast<const char *>(kEmbeddedLangs[i].data),
                                       static_cast<size_t>(kEmbeddedLangs[i].size)),
                      t, err);
          }
        it = s.others.emplace(std::string(code), std::move(t)).first;
      }
      if (const auto f = it->second.find(id); f != it->second.end())
        return f->second;
    }
    if (const auto f = s.table.find(id); f != s.table.end())
      return f->second;
  }
  return std::string(id);
}

bool has(std::string_view id) {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mu);
  ensureLoaded(s);
  return s.table.find(id) != s.table.end();
}

} // namespace strings

std::string tr(std::string_view id, std::initializer_list<TrArg> args) {
  std::string text;
  if (!lookup(id, text))
    return std::string(id);
  return strings::fill(text, std::vector<TrArg>(args));
}

std::string trn(std::string_view id, long long n, std::initializer_list<TrArg> args) {
  // CLDR "one": n == 1, and in French also 0 ("0 objet gardé").
  const bool one = n == 1 || (n == 0 && strings::language() == "fr");
  const std::string key = std::string(id) + (one ? "_one" : "_other");
  std::string text;
  if (!lookup(key, text))
    return key;
  std::vector<TrArg> all(args);
  all.emplace_back("count", n);
  return strings::fill(text, all);
}

} // namespace ps1::ui
