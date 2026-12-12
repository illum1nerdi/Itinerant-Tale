#include "runtime/input/input_script.h"

#include "runtime/input/bindings.h"

#include <SDL2/SDL_keyboard.h>

#include <cctype>
#include <cstdlib>
#include <fmt/format.h>

namespace ps1::input {

namespace {

bool parseNumber(const std::string &s, uint32_t &out) {
  if (s.empty())
    return false;
  char *end = nullptr;
  const unsigned long v = std::strtoul(s.c_str(), &end, 0);
  if (*end != '\0')
    return false;
  out = static_cast<uint32_t>(v);
  return true;
}

// A pad button, or one of the host's pseudo-buttons (`ff`, `report`).
uint16_t pseudoOrPad(const std::string &name) {
  if (name == "ff")
    return InputScript::kFastForward;
  if (name == "report")
    return InputScript::kBugReport;
  if (name == "map")
    return InputScript::kMap;
  if (name == "debug")
    return InputScript::kDebugMenu;
  if (name == "settings")
    return InputScript::kSettings;
  if (name == "state_save")
    return InputScript::kStateSave;
  if (name == "state_load")
    return InputScript::kStateLoad;
  return padButtonFromName(name);
}

// Splits "<body>/<n>" into body and n (kept when there's no slash).
bool splitSlash(std::string &body, uint32_t &n) {
  const std::size_t slash = body.find('/');
  if (slash == std::string::npos)
    return true;
  const bool ok = parseNumber(body.substr(slash + 1), n);
  body.resize(slash);
  return ok;
}

} // namespace

bool InputScript::parseAxes(const std::string &hex, uint32_t &packed) {
  if (hex.size() != 8)
    return false;
  uint32_t v = 0;
  for (std::size_t i = 0; i < 8; i += 2) {
    char *end = nullptr;
    const std::string byte = hex.substr(i, 2);
    const unsigned long b = std::strtoul(byte.c_str(), &end, 16);
    if (*end != '\0' || !std::isxdigit(static_cast<unsigned char>(byte[0])) ||
        !std::isxdigit(static_cast<unsigned char>(byte[1])))
      return false;
    v |= static_cast<uint32_t>(b) << (4 * i); // i = 0,2,4,6 -> shifts 0,8,16,24
  }
  packed = v;
  return true;
}

std::string InputScript::forRelease(const std::string &spec, bool base) {
  static const std::string kBase = "base?";
  std::string out;
  std::size_t pos = 0;
  while (pos <= spec.size()) {
    std::size_t comma = spec.find(',', pos);
    if (comma == std::string::npos)
      comma = spec.size();
    std::string item = spec.substr(pos, comma - pos);
    pos = comma + 1;
    if (item.rfind(kBase, 0) == 0) {
      if (!base)
        continue;
      item.erase(0, kBase.size());
    }
    if (item.empty())
      continue;
    if (!out.empty())
      out += ',';
    out += item;
  }
  return out;
}

InputScript InputScript::parse(const std::string &spec, std::vector<std::string> *errors) {
  InputScript script;
  auto bad = [&](const std::string &item, const char *why) {
    if (errors)
      errors->push_back(fmt::format("\"{}\": {}", item, why));
  };
  std::size_t pos = 0;
  while (pos <= spec.size()) {
    std::size_t comma = spec.find(',', pos);
    if (comma == std::string::npos)
      comma = spec.size();
    const std::string item = spec.substr(pos, comma - pos);
    pos = comma + 1;
    if (item.empty())
      continue;
    const std::size_t colon = item.find(':');
    if (colon == std::string::npos) {
      bad(item, "expected <when>:<what>");
      continue;
    }
    const std::string when = item.substr(0, colon);
    std::string what = item.substr(colon + 1);
    Step s;
    s.text = item;
    if (when == "wait" || when == "until") {
      s.kind = when == "wait" ? Step::Wait : Step::Until;
      if (s.kind == Step::Until &&
          (what.find(':') != std::string::npos || what.find('/') != std::string::npos)) {
        bad(item, "until takes no /<max> or retry button");
        continue;
      }
      if (const std::size_t c = what.find(':'); c != std::string::npos) {
        std::string retry = what.substr(c + 1);
        what.resize(c);
        if (const std::size_t at = retry.find('@'); at != std::string::npos) {
          if (!parseNumber(retry.substr(at + 1), s.retryEvery) || s.retryEvery <= 8) {
            bad(item, "bad @<every> VBlanks (more than 8)");
            continue;
          }
          retry.resize(at);
        }
        s.retryButton = pseudoOrPad(retry);
        if (s.retryButton == 0 || s.retryButton == kBugReport) {
          bad(item, "unknown retry button");
          continue;
        }
      }
      if (!splitSlash(what, s.maxWait)) {
        bad(item, "bad /<max> VBlanks");
        continue;
      }
      std::size_t op = what.find("!=");
      std::size_t opLen = 2;
      if (op != std::string::npos) {
        s.equal = false;
      } else {
        op = what.find('=');
        opLen = 1;
      }
      uint32_t value = 0;
      if (op == std::string::npos || !parseNumber(what.substr(0, op), s.addr) ||
          !parseNumber(what.substr(op + opLen), value) || value > 0xFF) {
        bad(item, "expected wait|until:<addr>=<byte> or wait|until:<addr>!=<byte>");
        continue;
      }
      s.value = static_cast<uint8_t>(value);
    } else {
      s.relative = !when.empty() && when[0] == '+';
      if (!parseNumber(s.relative ? when.substr(1) : when, s.at)) {
        bad(item, "expected a VBlank number or +<offset>");
        continue;
      }
      if (!splitSlash(what, s.holdFor) || s.holdFor == 0) {
        bad(item, "bad /<hold> VBlanks");
        continue;
      }
      if (what.rfind("key=", 0) == 0) { // an SDL key, through the player's bindings
        s.button = kSdlKey;
        s.arg = what.substr(4);
        if (SDL_GetKeyFromName(s.arg.c_str()) == SDLK_UNKNOWN) {
          bad(item, "unknown key name");
          continue;
        }
      } else if (what.rfind("axes=", 0) == 0) { // the analog sticks
        s.button = kAxes;
        s.arg = what.substr(5);
        uint32_t packed = 0;
        if (!parseAxes(s.arg, packed)) {
          bad(item, "axes= takes 8 hex digits (lx ly rx ry)");
          continue;
        }
      } else if (what.rfind("pad=", 0) == 0) { // an SDL controller button
        s.button = kSdlPad;
        s.arg = what.substr(4);
        if (SDL_GameControllerGetButtonFromString(s.arg.c_str()) ==
            SDL_CONTROLLER_BUTTON_INVALID) {
          bad(item, "unknown controller button name");
          continue;
        }
      } else {
        s.button = pseudoOrPad(what);
      }
      if (s.button == 0) {
        bad(item, "unknown button");
        continue;
      }
    }
    script.steps_.push_back(std::move(s));
  }
  return script;
}

std::vector<InputScript::Event>
InputScript::step(uint32_t vblank, const ReadByte &read,
                  const std::function<void(const std::string &)> &log) {
  std::vector<Event> events;
  // Resolve what can be resolved now, in order.
  while (cursor_ < steps_.size()) {
    Step &s = steps_[cursor_];
    if (s.kind == Step::Press) {
      s.time = s.relative ? last_ + s.at : s.at;
      last_ = s.time;
    } else if (s.kind == Step::Until) {
      // Watched from now, whatever the earlier steps scheduled.
      if ((read(s.addr) == s.value) != s.equal)
        break;
      for (std::size_t i = 0; i < cursor_; ++i) {
        Step &p = steps_[i];
        if (p.kind != Step::Press || p.dropped)
          continue;
        if (p.time >= vblank) {
          p.dropped = true; // not pressed yet: never
        } else if (vblank < p.time + p.holdFor) {
          p.dropped = true; // held now: let go
          events.push_back({p.button, false, static_cast<int>(i)});
        }
      }
      s.time = vblank;
      last_ = vblank;
      if (log)
        log(fmt::format("[script] vsync={} {} met", vblank, s.text));
    } else {
      if (vblank < last_)
        break;
      const bool met = (read(s.addr) == s.value) == s.equal;
      s.timedOut = !met && s.maxWait != 0 && vblank >= last_ + s.maxWait;
      const uint32_t phase = s.retryButton ? (vblank - last_) % s.retryEvery : 0;
      if (!met && !s.timedOut) {
        // Retry the press while waiting: down on the period, up 8 later.
        if (s.retryButton && phase == 0)
          events.push_back({s.retryButton, true});
        else if (s.retryButton && phase == 8)
          events.push_back({s.retryButton, false});
        break;
      }
      if (s.retryButton && phase < 8 && vblank > last_)
        events.push_back({s.retryButton, false}); // still held: let go
      s.time = vblank;
      last_ = vblank;
      if (log)
        log(fmt::format("[script] vsync={} {} {}", vblank, s.text,
                        s.timedOut ? "TIMED OUT" : "met"));
    }
    s.resolved = true;
    ++cursor_;
  }
  for (std::size_t i = 0; i < steps_.size(); ++i) {
    const Step &s = steps_[i];
    if (!s.resolved || s.kind != Step::Press || s.dropped)
      continue;
    if (vblank == s.time)
      events.push_back({s.button, true, static_cast<int>(i)});
    else if (vblank == s.time + s.holdFor)
      events.push_back({s.button, false, static_cast<int>(i)});
  }
  return events;
}

} // namespace ps1::input
