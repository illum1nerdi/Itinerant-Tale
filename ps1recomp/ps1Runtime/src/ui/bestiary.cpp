// The Bestiary: see runtime/ui/bestiary.h.

#include "runtime/ui/bestiary.h"

#include "runtime/ui/strings.h"

#include <fmt/format.h>

#include <algorithm>
#include <climits>

namespace ps1::ui {

namespace {

int s16At(const std::vector<uint8_t> &d, size_t at) {
  if (at + 2 > d.size())
    return 0;
  return static_cast<int16_t>(d[at] | d[at + 1] << 8);
}
uint32_t u16At(const std::vector<uint8_t> &d, size_t at) {
  if (at + 2 > d.size())
    return 0;
  return static_cast<uint32_t>(d[at] | d[at + 1] << 8);
}
int32_t s32At(const std::vector<uint8_t> &d, size_t at) {
  if (at + 4 > d.size())
    return 0;
  return static_cast<int32_t>(d[at] | d[at + 1] << 8 | d[at + 2] << 16 |
                              static_cast<uint32_t>(d[at + 3]) << 24);
}

constexpr size_t kMonRecords = 150, kMonRecord = 0x2C, kMonName = 0x10, kMonNameLen = 28;
constexpr size_t kZndEnemy = 0x464;

// A game string from `at` up to its terminator (0xE7) or `max` bytes.
std::string gameString(const std::vector<uint8_t> &d, size_t at, size_t max,
                       const GameTextDecoder &decode) {
  if (at >= d.size())
    return {};
  size_t n = 0;
  while (n < max && at + n < d.size() && d[at + n] != 0xE7)
    ++n;
  return decode ? decode(d.data() + at, n) : std::string();
}

} // namespace

int BestiaryCatalog::entryOf(int subtype) const {
  for (size_t i = 0; i < entries.size(); ++i)
    if (subtype >= entries[i].firstSubtype &&
        subtype < entries[i].firstSubtype + entries[i].subtypeCount)
      return static_cast<int>(i);
  return -1;
}

bool parseMonBin(const std::vector<uint8_t> &mon, const GameTextDecoder &decode,
                 BestiaryCatalog &out) {
  out.entries.clear();
  const size_t table = kMonRecords * kMonRecord;
  if (mon.size() < table + 2 * kMonRecords)
    return false;
  for (size_t i = 0; i < kMonRecords; ++i) {
    const size_t r = i * kMonRecord;
    const int first = s16At(mon, r + 4), count = s16At(mon, r + 6);
    if (count <= 0)
      continue;
    if (first < 0 || count > 64 || first + count > kBestiarySubtypes) {
      out.entries.clear();
      return false;
    }
    BestiaryEntry e;
    e.classId = s16At(mon, r + 2);
    e.firstSubtype = first;
    e.subtypeCount = count;
    e.name = gameString(mon, r + kMonName, kMonNameLen, decode);
    // The description table: u16 offsets, in u16 units from the table's start.
    const size_t off = table + 2 * static_cast<size_t>(u16At(mon, table + 2 * i));
    if (off > table && off < mon.size())
      e.description = gameString(mon, off, mon.size() - off, decode);
    out.entries.push_back(std::move(e));
  }
  return !out.entries.empty();
}

int addZndBases(const std::vector<uint8_t> &znd, const GameTextDecoder &decode,
                BestiaryCatalog &out) {
  // ZndHeader: {mpdOffset, mpdLen, enemiesOffset, enemiesLen, ...}; at
  // enemiesOffset: count, count x {lba, size}, then count templates.
  const int32_t eo = s32At(znd, 8);
  if (eo <= 0 || static_cast<size_t>(eo) + 4 > znd.size())
    return 0;
  const int32_t n = s32At(znd, static_cast<size_t>(eo));
  if (n <= 0 || n > 64)
    return 0;
  const size_t base = static_cast<size_t>(eo) + 4 + 8 * static_cast<size_t>(n);
  if (base + kZndEnemy * static_cast<size_t>(n) > znd.size())
    return 0;
  for (int32_t i = 0; i < n; ++i) {
    const size_t r = base + kZndEnemy * static_cast<size_t>(i);
    const int subtype = static_cast<int>(u16At(znd, r));
    if (subtype >= kBestiarySubtypes || out.bases.count(subtype))
      continue;
    EnemyBase b;
    b.enemyClass = znd[r + 3] >> 5;
    b.name = gameString(znd, r + 4, 24, decode);
    b.hp = s16At(znd, r + 0x1C);
    b.mp = s16At(znd, r + 0x1E);
    b.str = znd[r + 0x20];
    b.intel = znd[r + 0x21];
    b.agl = znd[r + 0x22];
    out.bases.emplace(subtype, std::move(b));
  }
  return n;
}

bool entryRevealed(const BestiaryEntry &e, const BestiaryBits &bits) {
  for (int s = e.firstSubtype; s < e.firstSubtype + e.subtypeCount; ++s)
    if (s >= 0 && s < kBestiarySubtypes && bits.test(static_cast<size_t>(s)))
      return true;
  return false;
}

int revealedCount(const BestiaryCatalog &cat, const BestiaryBits &bits) {
  int n = 0;
  for (const auto &e : cat.entries)
    n += entryRevealed(e, bits);
  return n;
}

EntryStats entryStats(const BestiaryCatalog &cat, const BestiaryEntry &e,
                      const BestiaryBits &bits) {
  EntryStats st;
  const auto widen = [&](StatRange &r, int v) {
    if (!st.any)
      r.lo = r.hi = v;
    r.lo = std::min(r.lo, v), r.hi = std::max(r.hi, v);
  };
  for (int s = e.firstSubtype; s < e.firstSubtype + e.subtypeCount; ++s) {
    if (s < 0 || s >= kBestiarySubtypes || !bits.test(static_cast<size_t>(s)))
      continue;
    const auto it = cat.bases.find(s);
    if (it == cat.bases.end())
      continue;
    const EnemyBase &b = it->second;
    widen(st.hp, b.hp);
    widen(st.mp, b.mp);
    widen(st.str, b.str);
    widen(st.intel, b.intel);
    widen(st.agl, b.agl);
    if (st.enemyClass < 0)
      st.enemyClass = b.enemyClass;
    st.any = true;
  }
  if (st.enemyClass < 0 && entryRevealed(e, bits))
    st.enemyClass = e.classId;
  return st;
}

std::string statRangeText(const StatRange &r) {
  return r.lo == r.hi ? fmt::format("{}", r.lo) : fmt::format("{}-{}", r.lo, r.hi);
}

const char *enemyClassId(int enemyClass) {
  static const char *kIds[] = {"second_screen.classes.human",   "second_screen.classes.beast",
                               "second_screen.classes.undead",  "second_screen.classes.phantom",
                               "second_screen.classes.dragon",  "second_screen.classes.evil"};
  return enemyClass >= 0 && enemyClass < 6 ? kIds[enemyClass] : nullptr;
}

// --- The screen ------------------------------------------------------------------

BestiaryMenu::BestiaryMenu(const BestiaryCatalog &cat, BestiaryBits bits)
    : cat_(cat), bits_(bits) {}

void BestiaryMenu::move(int delta) {
  const int n = static_cast<int>(cat_.entries.size());
  if (n <= 0)
    return;
  cursor_ = std::clamp(cursor_ + delta, 0, n - 1);
  if (cursor_ < top_)
    top_ = cursor_;
  if (cursor_ >= top_ + kRows)
    top_ = cursor_ - kRows + 1;
  top_ = std::clamp(top_, 0, std::max(0, n - kRows));
}

void BestiaryMenu::handle(Action a) {
  const int n = static_cast<int>(cat_.entries.size());
  switch (a) {
  case Action::Up:
    if (n > 0)
      move(cursor_ == 0 ? n - 1 : -1); // wraps, as the game's own lists do
    break;
  case Action::Down:
    if (n > 0)
      move(cursor_ == n - 1 ? -(n - 1) : 1);
    break;
  case Action::Left:
  case Action::PrevPage:
    move(-kRows);
    break;
  case Action::Right:
  case Action::NextPage:
    move(kRows);
    break;
  case Action::Back:
    finished_ = true;
    break;
  case Action::Confirm:
    if (n == 0)
      finished_ = true;
    break;
  default:
    break;
  }
}

namespace {

// Text cut to `maxW` pixels, with "..." when it didn't fit.
std::string fitText(const std::string &s, int maxW) {
  if (textWidth(s) <= maxW)
    return s;
  std::string t = s;
  while (!t.empty() && textWidth(t + "...") > maxW) {
    t.pop_back();
    while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80)
      t.pop_back(); // never cut a UTF-8 sequence in half
  }
  return t + "...";
}

// A small up (dir < 0) or down triangle centred on x, 3 rows from y.
void scrollMark(Canvas &c, int x, int y, int dir) {
  for (int r = 0; r < 3; ++r) {
    const int half = dir < 0 ? r : 2 - r;
    c.fill(x - half, y + r, 2 * half + 1, 1, kHeadColor);
  }
}

void statLine(Canvas &c, int x, int y, int w, const std::string &label, const std::string &value,
              bool known) {
  drawText(c, x, y, label, kHeadColor);
  drawText(c, x + w - textWidth(value), y, value, known ? kTextColor : kDimColor);
}

} // namespace

std::string entryNumberText(int index, int total) {
  const int digits = total >= 100 ? 3 : 2;
  return fmt::format("{:0{}}/{}", index + 1, digits, total);
}

void BestiaryMenu::draw(Canvas &c) const {
  // Dim the paused game behind.
  c.blend(0, 0, c.w, c.h, {0, 0, 0}, 150);
  const int n = static_cast<int>(cat_.entries.size());
  const int margin = 6, gap = 4;
  // Title bar.
  const int titleY = margin, titleH = 18;
  drawWindow(c, margin, titleY, c.w - 2 * margin, titleH);
  drawText(c, margin + 8, titleY + 5, tr("bestiary.title"), kHeadColor);
  const std::string count =
      tr("bestiary.revealed", {{"count", revealedCount(cat_, bits_)}, {"total", n}});
  drawText(c, c.w - margin - 8 - textWidth(count), titleY + 5, count, kTextColor);

  const int bodyY = titleY + titleH + gap, bodyH = c.h - bodyY - margin;
  const int listW = 150, listX = margin;
  const int detX = listX + listW + gap, detW = c.w - margin - detX;
  drawWindow(c, listX, bodyY, listW, bodyH);
  drawWindow(c, detX, bodyY, detW, bodyH);

  if (n == 0) {
    const std::string t = tr("bestiary.no_disc");
    drawText(c, listX + 8, bodyY + 8, fitText(t, listW - 16), kDimColor);
    return;
  }

  // The list.
  const int pitch = 11, rowY0 = bodyY + 5;
  const std::string unknown = tr("bestiary.unknown");
  for (int i = 0; i < kRows && top_ + i < n; ++i) {
    const int idx = top_ + i;
    const BestiaryEntry &e = cat_.entries[static_cast<size_t>(idx)];
    const int y = rowY0 + i * pitch;
    const bool sel = idx == cursor_;
    if (sel) {
      drawHighlight(c, listX + 3, y - 1, listW - 6, pitch);
      drawCursor(c, listX + 12, y);
    }
    const bool known = entryRevealed(e, bits_);
    // The entry's place in the catalogue, "##/78", on the row's right: shown
    // whether or not the entry is revealed.
    const std::string no = entryNumberText(idx, n);
    const int noX = listX + listW - 8 - textWidth(no);
    drawText(c, noX, y, no, kDimColor);
    const int nameX = listX + 16;
    drawText(c, nameX, y, known ? fitText(e.name, noX - 6 - nameX) : unknown,
             known ? kTextColor : kDimColor);
  }
  // Scroll marks.
  if (top_ > 0)
    scrollMark(c, listX + listW / 2, bodyY + 1, -1);
  if (top_ + kRows < n)
    scrollMark(c, listX + listW / 2, bodyY + bodyH - 4, 1);

  // The details.
  const BestiaryEntry &e = cat_.entries[static_cast<size_t>(cursor_)];
  const bool known = entryRevealed(e, bits_);
  const int ix = detX + 8, iw = detW - 16;
  int y = bodyY + 6;
  const std::string no = entryNumberText(cursor_, n);
  drawText(c, ix + iw - textWidth(no), y, no, kDimColor);
  y += kLineH;
  drawText(c, ix, y, known ? fitText(e.name, iw) : unknown, known ? kHeadColor : kDimColor);
  y += kLineH;
  const EntryStats st = known ? entryStats(cat_, e, bits_) : EntryStats{};
  const char *cls = enemyClassId(st.enemyClass);
  drawText(c, ix, y, known && cls ? tr(cls) : unknown, known ? kTextColor : kDimColor);
  y += kLineH + 3;
  c.fill(ix, y - 2, iw, 1, {60, 68, 110});
  const std::string q = tr("bestiary.unknown_value");
  const bool have = known && st.any;
  statLine(c, ix, y, iw, tr("second_screen.hp"), have ? statRangeText(st.hp) : q, have);
  y += kLineH;
  statLine(c, ix, y, iw, tr("second_screen.mp"), have ? statRangeText(st.mp) : q, have);
  y += kLineH;
  statLine(c, ix, y, iw, tr("bestiary.str"), have ? statRangeText(st.str) : q, have);
  y += kLineH;
  statLine(c, ix, y, iw, tr("bestiary.int"), have ? statRangeText(st.intel) : q, have);
  y += kLineH;
  statLine(c, ix, y, iw, tr("bestiary.agl"), have ? statRangeText(st.agl) : q, have);
  y += kLineH + 3;
  c.fill(ix, y - 2, iw, 1, {60, 68, 110});
  const std::string text = known ? (e.description.empty() ? std::string() : e.description)
                                 : tr("bestiary.hint");
  for (const auto &l : wrapText(text, iw)) {
    if (y + kGlyphH > bodyY + bodyH - 4)
      break;
    drawText(c, ix, y, l, known ? kTextColor : kDimColor);
    y += kLineH;
  }
  if (have && (st.hp.lo != st.hp.hi || st.str.lo != st.str.hi || st.agl.lo != st.agl.hi ||
               st.intel.lo != st.intel.hi || st.mp.lo != st.mp.hi)) {
    const std::string v = tr("bestiary.variants");
    if (y + kGlyphH <= bodyY + bodyH - 4)
      drawText(c, ix, bodyY + bodyH - 4 - kGlyphH, fitText(v, iw), kNoteColor);
  }
}

} // namespace ps1::ui
