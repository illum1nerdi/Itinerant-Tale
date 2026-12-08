// Vagrant Story text codec (see runtime/psyq/vs_text_codec.h). The glyph
// table and control codes are rood-reverse's (CC0, tools/etc/vsString.py);
// tools/dump_text.py is the Python twin and must stay in step with this file.

#include "runtime/psyq/vs_text_codec.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace vs_text {
namespace {

// Glyph per byte ("" = not a glyph).
const std::array<const char *, 256> &glyphs() {
  static const std::array<const char *, 256> t = [] {
    std::array<const char *, 256> g{};
    for (auto &p : g)
      p = "";
    static const char *const first[] = {
        "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "A", "B", "C", "D", "E", "F",
        "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V",
        "W", "X", "Y", "Z", "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l",
        "m", "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z", "Œ", "À",
        "Á", "Â", "Ä", "Ç", "È", "É", "Ê", "Ë", "Ì", "Í", "Î", "Ï", "Ò", "Ó", "Ô", "Ö",
        "Ù", "Ú", "Û", "Ü", "ß", "œ", "à", "á", "â", "ä", "ç", "è", "é", "ê", "ë", "ì",
        "í", "î", "ï", "ò", "ó", "ô", "ö", "ù", "ú", "û", "ü"};
    for (size_t i = 0; i < sizeof(first) / sizeof(first[0]); ++i)
      g[i] = first[i];
    static const char *const row80[] = {"", "", "", "", "", "", "„", "‼",
                                        "≠", "≦", "≧", "÷", "·", "—", "⋯", " "};
    for (int i = 0; i < 16; ++i)
      g[0x80 + i] = row80[i];
    static const char *const row90[] = {"!", "\"", "#", "$", "%", "&", "'", "(",
                                        ")", "=", "@", "[", "]", ";", ":", ",",
                                        ".", "/", "\\", "<", ">", "?", "_", "-",
                                        "+", "*", "`", "", "", "♪", "△", "□",
                                        "○", "×", "←", "→", "↑", "↓", "", "★",
                                        "◼", "~"};
    for (size_t i = 0; i < sizeof(row90) / sizeof(row90[0]); ++i)
      g[0x90 + i] = row90[i];
    return g;
  }();
  return t;
}

struct Named {
  uint8_t byte;
  const char *name;
};
// Single bytes written as {name}. 0xAB/0xAC are the '{' '}' glyphs.
constexpr Named kNamed[] = {{0xB6, "Lv"},   {0xAB, "lbrace"}, {0xAC, "rbrace"},
                            {0xE5, "page"}, {0xE6, "wait"},   {0xE8, "br"},
                            {0xEB, "pad"}};
// One-operand codes, written as {name:N}.
constexpr Named kOps[] = {{0xEC, "ctl"}, {0xF8, "speed"}, {0xF9, "sfx"}, {0xFA, "space"},
                          {0xFB, "font"}, {0xFD, "hex"}, {0xFE, "int"}, {0xFF, "str"}};
constexpr uint8_t kJpFirst = 0xED, kJpLast = 0xF7;

const char *opName(uint8_t b) {
  for (const auto &o : kOps)
    if (o.byte == b)
      return o.name;
  return nullptr;
}
const char *namedName(uint8_t b) {
  for (const auto &o : kNamed)
    if (o.byte == b)
      return o.name;
  return nullptr;
}

const std::unordered_map<std::string, uint8_t> &charIndex() {
  static const std::unordered_map<std::string, uint8_t> m = [] {
    std::unordered_map<std::string, uint8_t> r;
    const auto &g = glyphs();
    for (int i = 0; i < 256; ++i)
      if (*g[i])
        r.emplace(g[i], static_cast<uint8_t>(i));
    return r;
  }();
  return m;
}

size_t utf8Len(unsigned char c) {
  if (c < 0x80)
    return 1;
  if ((c >> 5) == 6)
    return 2;
  if ((c >> 4) == 14)
    return 3;
  if ((c >> 3) == 30)
    return 4;
  return 1;
}

bool parseInt(std::string_view s, int &v) {
  if (s.empty())
    return false;
  std::string tmp(s);
  char *end = nullptr;
  long r = std::strtol(tmp.c_str(), &end, 0);
  if (!end || *end)
    return false;
  v = static_cast<int>(r);
  return true;
}

void fail(std::string *err, std::string msg) {
  if (err)
    *err = std::move(msg);
}

} // namespace

bool encode(std::string_view text, int sp, std::vector<uint8_t> &out, std::string *err) {
  out.clear();
  size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '{') {
      const size_t j = text.find('}', i);
      if (j == std::string_view::npos) {
        fail(err, "unterminated tag");
        return false;
      }
      const std::string_view tag = text.substr(i + 1, j - i - 1);
      i = j + 1;
      const size_t colon = tag.find(':');
      const std::string_view name = tag.substr(0, colon);
      const std::string_view arg = colon == std::string_view::npos ? std::string_view{} : tag.substr(colon + 1);
      bool ok = false;
      if (arg.empty() && colon == std::string_view::npos) {
        if (name == "sp") {
          out.push_back(0x8F);
          ok = true;
        }
        for (const auto &n : kNamed)
          if (!ok && name == n.name) {
            out.push_back(n.byte);
            ok = true;
          }
        if (!ok && name.size() == 3 && name[0] == 'x') {
          int v = 0;
          if (parseInt("0x" + std::string(name.substr(1)), v) && v >= 0 && v < 256) {
            out.push_back(static_cast<uint8_t>(v));
            ok = true;
          }
        }
      } else {
        int v = 0;
        if (parseInt(arg, v)) {
          uint8_t code = 0;
          if (name == "colour" || name == "color")
            code = 0xFB;
          for (const auto &o : kOps)
            if (name == o.name)
              code = o.byte;
          if (!code && name.size() >= 2 && name[0] == 'k') {
            int page = 0;
            if (parseInt(name.substr(1), page) && page >= 0 && page <= kJpLast - kJpFirst)
              code = static_cast<uint8_t>(kJpFirst + page);
          }
          if (code) {
            out.push_back(code);
            out.push_back(static_cast<uint8_t>(v & 0xFF));
            ok = true;
          }
        }
      }
      if (!ok) {
        fail(err, "unknown tag {" + std::string(tag) + "}");
        return false;
      }
      continue;
    }
    if (c == ' ' && sp) {
      out.push_back(0xFA);
      out.push_back(static_cast<uint8_t>(sp));
      ++i;
      continue;
    }
    if (c == '\n') {
      out.push_back(0xE8);
      ++i;
      continue;
    }
    const size_t n = utf8Len(static_cast<unsigned char>(c));
    const std::string ch(text.substr(i, n));
    const auto it = charIndex().find(ch);
    if (it == charIndex().end()) {
      fail(err, "no glyph for '" + ch + "'");
      return false;
    }
    out.push_back(it->second);
    i += n;
  }
  return true;
}

std::string decode(const uint8_t *d, size_t n, int sp) {
  std::string out;
  char buf[32];
  const auto &g = glyphs();
  size_t i = 0;
  while (i < n) {
    const uint8_t b = d[i];
    if (sp && b == 0xFA && i + 1 < n && d[i + 1] == sp) {
      out += ' ';
      i += 2;
    } else if (sp && b == 0x8F) {
      out += "{sp}";
      ++i;
    } else if (*g[b]) {
      out += g[b];
      ++i;
    } else if (const char *nm = namedName(b)) {
      out += '{';
      out += nm;
      out += '}';
      ++i;
    } else if ((opName(b) || (b >= kJpFirst && b <= kJpLast)) && i + 1 < n) {
      const uint8_t v = d[i + 1];
      if (const char *op = opName(b))
        std::snprintf(buf, sizeof buf, "{%s:%d}", (b == 0xFB && v <= 3) ? "colour" : op, v);
      else
        std::snprintf(buf, sizeof buf, "{k%d:%d}", b - kJpFirst, v);
      out += buf;
      i += 2;
    } else {
      std::snprintf(buf, sizeof buf, "{x%02X}", b);
      out += buf;
      ++i;
    }
  }
  return out;
}

int wordSpace(const uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (d[i] == 0x8F)
      return 0;
  size_t i = 0;
  while (i + 1 < n) {
    const uint8_t b = d[i];
    if (b == 0xFA && d[i + 1] == 6)
      return 6;
    i += (opName(b) || (b >= kJpFirst && b <= kJpLast)) ? 2 : 1;
  }
  return 0;
}

uint64_t fnv64(const uint8_t *d, size_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < n; ++i)
    h = (h ^ d[i]) * 0x100000001B3ull;
  return h;
}

std::vector<PackEntry> parsePack(std::string_view file) {
  std::vector<PackEntry> out;
  size_t pos = 0;
  if (file.substr(0, 3) == "\xEF\xBB\xBF")
    pos = 3; // UTF-8 BOM
  while (pos < file.size()) {
    size_t eol = file.find('\n', pos);
    if (eol == std::string_view::npos)
      eol = file.size();
    std::string_view line = file.substr(pos, eol - pos);
    pos = eol + 1;
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    if (line.empty())
      continue;
    if (line[0] == '@') {
      PackEntry e;
      size_t k = 1;
      bool firstWord = true;
      while (k < line.size()) {
        size_t sp = line.find(' ', k);
        if (sp == std::string_view::npos)
          sp = line.size();
        const std::string_view w = line.substr(k, sp - k);
        k = sp + 1;
        if (w.empty())
          continue;
        if (firstWord) {
          e.id = std::string(w);
          firstWord = false;
        } else if (w.substr(0, 4) == "fnv=") {
          e.fnv = std::strtoull(std::string(w.substr(4)).c_str(), nullptr, 16);
          e.hasFnv = true;
        } else if (w.substr(0, 3) == "sp=") {
          e.sp = std::atoi(std::string(w.substr(3)).c_str());
        }
      }
      out.push_back(std::move(e));
    } else if (!out.empty() && line[0] == '<') {
      out.back().original = std::string(line.substr(1));
      out.back().hasOriginal = true;
    } else if (!out.empty() && line[0] == '>') {
      out.back().text = std::string(line.substr(1));
      out.back().hasText = true;
    }
  }
  return out;
}

} // namespace vs_text
