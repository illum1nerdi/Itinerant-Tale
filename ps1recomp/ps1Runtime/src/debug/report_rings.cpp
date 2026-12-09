// The state and event rings of a bug report. See runtime/debug/report_rings.h.

#include "runtime/debug/report_rings.h"

#include "runtime/debug/log_level.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace ps1::debug {

// --- state ring ------------------------------------------------------------

StateRing::StateRing(std::size_t capacity)
    : buf_(new StateRecord[std::max<std::size_t>(capacity, 1)]),
      cap_(std::max<std::size_t>(capacity, 1)) {}

void StateRing::push(const StateRecord &r) {
  buf_[head_] = r;
  head_ = (head_ + 1) % cap_;
  if (count_ < cap_)
    ++count_;
}

const char *stateCsvHeader() {
  return "vblank,zone,room,control,menu,transition,event,hp,hp_max,mp,x,y,z,facing\n";
}

std::size_t formatStateRow(char *buf, std::size_t n, const StateRecord &r) {
  int w = std::snprintf(buf, n, "%u,%u,%u,%u,%02X,%u,%u,", r.vblank, r.zone, r.room, r.control,
                        r.menu, r.transition, r.event);
  if (w < 0 || static_cast<std::size_t>(w) >= n)
    return 0;
  int w2;
  if (r.hasStats)
    w2 = std::snprintf(buf + w, n - w, "%u,%u,%u,", r.hp, r.hpMax, r.mp);
  else
    w2 = std::snprintf(buf + w, n - w, ",,,");
  if (w2 < 0 || static_cast<std::size_t>(w + w2) >= n)
    return 0;
  w += w2;
  if (r.hasPos)
    w2 = std::snprintf(buf + w, n - w, "%d,%d,%d,%d\n", r.posX, r.posY, r.posZ, r.facing);
  else
    w2 = std::snprintf(buf + w, n - w, ",,,\n");
  if (w2 < 0 || static_cast<std::size_t>(w + w2) >= n)
    return 0;
  return static_cast<std::size_t>(w + w2);
}

std::string stateCsv(const StateRing &ring) {
  std::string out = stateCsvHeader();
  out.reserve(out.size() + ring.size() * 40);
  char row[128];
  for (std::size_t i = 0; i < ring.size(); ++i)
    out.append(row, formatStateRow(row, sizeof row, ring.at(i)));
  return out;
}

// --- event ring ------------------------------------------------------------

EventRing::EventRing(std::size_t capacity)
    : buf_(new Slot[std::max<std::size_t>(capacity, 1)]),
      cap_(std::max<std::size_t>(capacity, 1)) {}

void EventRing::push(uint32_t vblank, std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.remove_suffix(1);
  if (text.size() > kTextMax)
    text = text.substr(0, kTextMax);
  std::lock_guard<std::mutex> lk(mtx_);
  if (count_ > 0) {
    Slot &last = buf_[(head_ + cap_ - 1) % cap_];
    if (last.len == text.size() && std::memcmp(last.text, text.data(), text.size()) == 0) {
      ++last.repeat;
      return;
    }
  }
  Slot &s = buf_[head_];
  s.vblank = vblank;
  s.repeat = 1;
  s.len = static_cast<uint16_t>(text.size());
  std::memcpy(s.text, text.data(), text.size());
  head_ = (head_ + 1) % cap_;
  if (count_ < cap_)
    ++count_;
}

std::size_t EventRing::formatSlot(char *out, std::size_t n, const Slot &s) {
  // "vblank  text (xN)\n"; truncated, never overrun.
  int w = std::snprintf(out, n, "%7u  %.*s", s.vblank, static_cast<int>(s.len), s.text);
  if (w < 0)
    return 0;
  std::size_t len = std::min<std::size_t>(static_cast<std::size_t>(w), n - 1);
  if (s.repeat > 1 && len + 16 < n)
    len += static_cast<std::size_t>(std::snprintf(out + len, n - len, " (x%u)", s.repeat));
  if (len + 1 < n)
    out[len++] = '\n';
  return len;
}

std::string EventRing::text(uint32_t nowVblank, uint32_t windowVblanks) const {
  std::lock_guard<std::mutex> lk(mtx_);
  const uint32_t from = nowVblank > windowVblanks ? nowVblank - windowVblanks : 0;
  std::string out;
  char line[kTextMax + 48];
  for (std::size_t i = 0; i < count_; ++i) {
    const Slot &s = at(i);
    if (s.vblank < from)
      continue;
    out.append(line, formatSlot(line, sizeof line, s));
  }
  return out;
}

std::vector<std::string> EventRing::last(std::size_t n) const {
  std::lock_guard<std::mutex> lk(mtx_);
  std::vector<std::string> out;
  char line[kTextMax + 48];
  for (std::size_t i = count_ > n ? count_ - n : 0; i < count_; ++i) {
    std::string l(line, formatSlot(line, sizeof line, at(i)));
    if (!l.empty() && l.back() == '\n')
      l.pop_back();
    out.push_back(std::move(l));
  }
  return out;
}

void EventRing::dumpRaw(void (*write)(void *, const char *, std::size_t), void *ctx) const {
  char line[kTextMax + 48];
  const std::size_t count = std::min(count_, cap_);
  for (std::size_t i = 0; i < count; ++i)
    if (const std::size_t n = formatSlot(line, sizeof line, at(i)))
      write(ctx, line, n);
}

// --- what counts as an event -----------------------------------------------

bool isEventLine(std::string_view line, int level) {
  if (level >= ps1::log::Warn)
    return true;
  // Tags whose every line is an event: overlay (de)activation, stalls, CD
  // reads, warps, report and crash notes, load timing, the GPU and BIOS
  // layers. Add a tag here to pick up a new log line.
  static constexpr std::string_view kTags[] = {"overlay",  "stall",     "cdread", "cdrom",
                                               "gpu",      "bios",      "dispatch", "warp",
                                               "crash",    "bugreport", "load-turbo", "savelist"};
  const std::string tag = ps1::log::tagOf(line);
  for (const auto t : kTags)
    if (tag == t)
      return true;
  return false;
}

// --- globals ---------------------------------------------------------------

namespace {
std::atomic<uint32_t> g_vblank{0};
StateRing *g_state = nullptr;
EventRing *g_events = nullptr;
InputRing *g_inputs = nullptr;
} // namespace

void setCurrentVblank(uint32_t v) { g_vblank.store(v, std::memory_order_relaxed); }
uint32_t currentVblank() { return g_vblank.load(std::memory_order_relaxed); }

void initReportRings() {
  if (!g_state)
    g_state = new StateRing(kRingVblanks);
  if (!g_events)
    g_events = new EventRing(4096);
  if (!g_inputs)
    g_inputs = new InputRing(kRingVblanks);
}

StateRing *stateRing() { return g_state; }
EventRing *eventRing() { return g_events; }
InputRing *inputRing() { return g_inputs; }

InputRing::InputRing(std::size_t capacity)
    : buf_(new InputRecord[capacity ? capacity : 1]), cap_(capacity ? capacity : 1) {}

std::size_t InputRing::indexAfter(uint32_t vblank) const {
  std::size_t first = count_; // none yet
  for (std::size_t i = count_; i-- > 0;) {
    const InputRecord &r = at(i);
    if (i + 1 < count_ && r.vblank + 1 != at(i + 1).vblank)
      break; // a gap: older records are another timeline
    if (r.vblank <= vblank)
      return first == count_ || at(first).vblank != vblank + 1 ? count_ : first;
    first = i;
  }
  // Ran out of ring before reaching the state's VBlank: usable only when the
  // oldest record is the very next one.
  return first < count_ && at(first).vblank == vblank + 1 ? first : count_;
}

void InputRing::push(uint32_t vblank, uint16_t pad, uint32_t axes) {
  buf_[head_] = InputRecord{vblank, axes, pad};
  head_ = (head_ + 1) % cap_;
  if (count_ < cap_)
    ++count_;
}

void dumpInputScript(const InputRing &ring, void (*write)(void *, const char *, std::size_t),
                     void *ctx, std::size_t first) {
  // Names in the order of BTN_* bit 0..15.
  static constexpr const char *kNames[16] = {"select", "l3", "r3",   "start", "up",   "right",
                                             "down",   "left", "l2", "r2",    "l1",   "r1",
                                             "triangle", "circle", "cross", "square"};
  uint32_t runStart[16];
  bool held[16] = {};
  bool firstItem = true;
  uint32_t prev = 0;
  char item[64];
  auto emit = [&](int b, uint32_t endExclusive) {
    const int n = std::snprintf(item, sizeof item, "%s%u:%s/%u", firstItem ? "" : ",", runStart[b],
                                kNames[b], endExclusive - runStart[b]);
    if (n > 0)
      write(ctx, item, static_cast<std::size_t>(n));
    firstItem = false;
    held[b] = false;
  };
  uint32_t axes = InputRecord::kAxesCentred;
  const std::size_t count = std::min(ring.size(), ring.capacity());
  for (std::size_t i = first; i < count; ++i) {
    const InputRecord &r = ring.at(i);
    if (r.axes != axes) {
      axes = r.axes;
      const int n = std::snprintf(item, sizeof item, "%s%u:axes=%02X%02X%02X%02X", firstItem ? "" : ",",
                                  r.vblank, axes & 0xFF, (axes >> 8) & 0xFF, (axes >> 16) & 0xFF,
                                  axes >> 24);
      if (n > 0)
        write(ctx, item, static_cast<std::size_t>(n));
      firstItem = false;
    }
    if (i > first && r.vblank != prev + 1) // a gap: every run ended at prev + 1
      for (int b = 0; b < 16; ++b)
        if (held[b])
          emit(b, prev + 1);
    for (int b = 0; b < 16; ++b) {
      const bool down = (r.pad & (1u << b)) == 0;
      if (down && !held[b]) {
        held[b] = true;
        runStart[b] = r.vblank;
      } else if (!down && held[b]) {
        emit(b, r.vblank);
      }
    }
    prev = r.vblank;
  }
  for (int b = 0; b < 16; ++b)
    if (held[b])
      emit(b, prev + 1);
}

std::string inputScriptText(const InputRing &ring, std::size_t first) {
  std::string out;
  dumpInputScript(
      ring, [](void *c, const char *p, std::size_t n) { static_cast<std::string *>(c)->append(p, n); },
      &out, first);
  return out;
}

void dumpInputsRaw(void (*write)(void *, const char *, std::size_t), void *ctx) {
  if (g_inputs)
    dumpInputScript(*g_inputs, write, ctx);
}

void noteLogLine(std::string_view line, int level) {
  if (g_events && isEventLine(line, level))
    g_events->push(currentVblank(), line);
}

void dumpStateRaw(void (*write)(void *, const char *, std::size_t), void *ctx) {
  if (!g_state)
    return;
  const char *h = stateCsvHeader();
  write(ctx, h, std::strlen(h));
  char row[128];
  const std::size_t count = std::min(g_state->size(), g_state->capacity());
  for (std::size_t i = 0; i < count; ++i)
    if (const std::size_t n = formatStateRow(row, sizeof row, g_state->at(i)))
      write(ctx, row, n);
}

} // namespace ps1::debug
