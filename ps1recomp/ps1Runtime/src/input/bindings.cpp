// ps1Runtime -- the player's control bindings (runtime/input/bindings.h).

#include <runtime/input/bindings.h>
#include <runtime/input/host_bindings.h>

#include <SDL2/SDL_keyboard.h>
#include <fmt/format.h>
#include <toml.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace ps1::input {

namespace {

const std::pair<const char *, uint16_t> kButtonNames[] = {
    {"up", BTN_UP},         {"down", BTN_DOWN},     {"left", BTN_LEFT},
    {"right", BTN_RIGHT},   {"cross", BTN_CROSS},   {"circle", BTN_CIRCLE},
    {"square", BTN_SQUARE}, {"triangle", BTN_TRIANGLE}, {"l1", BTN_L1},
    {"r1", BTN_R1},         {"l2", BTN_L2},         {"r2", BTN_R2},
    {"l3", BTN_L3},         {"r3", BTN_R3},         {"start", BTN_START},
    {"select", BTN_SELECT},
};

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

// The bottom/right and left/top face pairs of a Nintendo pad.
uint8_t nintendoSwapped(uint8_t b) {
  switch (b) {
  case SDL_CONTROLLER_BUTTON_A: return SDL_CONTROLLER_BUTTON_B;
  case SDL_CONTROLLER_BUTTON_B: return SDL_CONTROLLER_BUTTON_A;
  case SDL_CONTROLLER_BUTTON_X: return SDL_CONTROLLER_BUTTON_Y;
  case SDL_CONTROLLER_BUTTON_Y: return SDL_CONTROLLER_BUTTON_X;
  default: return b;
  }
}

} // namespace

uint16_t padButtonFromName(std::string_view name) {
  const std::string n = lower(name);
  for (const auto &[s, b] : kButtonNames)
    if (n == s)
      return b;
  return 0;
}

const char *padButtonName(uint16_t button) {
  for (const auto &[s, b] : kButtonNames)
    if (b == button)
      return s;
  return "none";
}

bool promptSelectionFromName(std::string_view name, int &selection) {
  const std::string n = lower(name);
  if (n == "off") {
    selection = -1;
    return true;
  }
  if (n == "keyboard") {
    selection = 0;
    return true;
  }
  for (auto f : {PadFamily::Generic, PadFamily::Xbox, PadFamily::PlayStation, PadFamily::Nintendo})
    if (n == iconFamily(f)) {
      selection = 1 + static_cast<int>(f);
      return true;
    }
  return false;
}

bool PromptSchedule::parse(std::string_view text, std::string &err) {
  steps_.clear();
  while (!text.empty()) {
    const size_t comma = text.find(',');
    std::string_view step = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
    uint32_t from = 0;
    if (const size_t colon = step.find(':'); colon != std::string_view::npos) {
      const std::string num(step.substr(0, colon));
      char *end = nullptr;
      const unsigned long v = std::strtoul(num.c_str(), &end, 10);
      if (num.empty() || *end) {
        err = fmt::format("bad VBlank in '{}'", step);
        return false;
      }
      from = static_cast<uint32_t>(v);
      step = step.substr(colon + 1);
    }
    int sel = 0;
    if (!promptSelectionFromName(step, sel)) {
      err = fmt::format("unknown icon set '{}'", step);
      return false;
    }
    if (!steps_.empty() && from < steps_.back().first) {
      err = fmt::format("step '{}' goes back in time", step);
      return false;
    }
    steps_.emplace_back(from, sel);
  }
  return true;
}

std::optional<int> PromptSchedule::at(uint32_t vblank) const {
  std::optional<int> sel;
  for (const auto &[from, s] : steps_)
    if (from <= vblank)
      sel = s;
  return sel;
}

const char *iconFamily(PadFamily family) {
  switch (family) {
  case PadFamily::Xbox: return "xbox";
  case PadFamily::PlayStation: return "playstation";
  case PadFamily::Nintendo: return "nintendo";
  default: return "generic";
  }
}

std::string keyIconName(SDL_Keycode keyCode) {
  std::string n = lower(SDL_GetKeyName(keyCode));
  static const std::pair<const char *, const char *> kRename[] = {
      {"return", "enter"}, {"left shift", "shift"}, {"right shift", "shift"},
      {"escape", "esc"},   {"keypad enter", "enter"}};
  for (const auto &[from, to] : kRename)
    if (n == from)
      n = to;
  static const char *kKnown[] = {"up", "down", "left", "right", "enter", "shift",
                                 "backspace", "tab", "space", "esc"};
  const bool known = (n.size() == 1 && std::isalnum(static_cast<unsigned char>(n[0]))) ||
                     std::find_if(std::begin(kKnown), std::end(kKnown),
                                  [&](const char *s) { return n == s; }) != std::end(kKnown);
  return known ? "key_" + n : std::string();
}

namespace {
// The controller buttons with an icon, in the order a prompt looks for a binding.
const std::pair<int, const char *> kPadIcon[] = {
    {SDL_CONTROLLER_BUTTON_A, "face_bottom"},
    {SDL_CONTROLLER_BUTTON_B, "face_right"},
    {SDL_CONTROLLER_BUTTON_X, "face_left"},
    {SDL_CONTROLLER_BUTTON_Y, "face_top"},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "l1"},
    {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "r1"},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, "l3"},
    {SDL_CONTROLLER_BUTTON_RIGHTSTICK, "r3"},
    {SDL_CONTROLLER_BUTTON_START, "start"},
    {SDL_CONTROLLER_BUTTON_BACK, "select"},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, "dpad_up"},
    {SDL_CONTROLLER_BUTTON_DPAD_DOWN, "dpad_down"},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, "dpad_left"},
    {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, "dpad_right"},
};
} // namespace

std::string padButtonIconName(int sdlButton) {
  for (const auto &[sdl, icon] : kPadIcon)
    if (sdl == sdlButton)
      return icon;
  return {};
}

std::string promptIconName(const Bindings &bindings, uint16_t button, bool keyboard,
                           PadFamily family) {
  if (!button)
    return {};
  if (keyboard) {
    for (const auto &k : bindings.keys())
      if (k.button == button)
        return keyIconName(k.key);
    return {};
  }
  for (const auto &[sdl, icon] : kPadIcon)
    if (bindings.pad(static_cast<uint8_t>(sdl), family) == button)
      return icon;
  if (button == BTN_L2) // the triggers, which aren't rebindable
    return "l2";
  if (button == BTN_R2)
    return "r2";
  return {};
}

Bindings Bindings::defaults() {
  Bindings b;
  for (const auto &k : keyBindings())
    b.keys_.push_back({k.key, k.button});
  for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i)
    b.pad_[i] = controllerButton(static_cast<uint8_t>(i));
  return b;
}

uint16_t Bindings::key(SDL_Keycode key) const {
  for (const auto &k : keys_)
    if (k.key == key)
      return k.button;
  return 0;
}

static bool chordHeld(const std::vector<int> &chord, uint32_t downMask) {
  if (chord.empty())
    return false;
  for (const int b : chord)
    if (!(downMask & (1u << b)))
      return false;
  return true;
}

bool Bindings::bugReportChordHeld(uint32_t downMask) const {
  return chordHeld(bugReportChord, downMask);
}

bool Bindings::debugMenuChordHeld(uint32_t downMask) const {
  return chordHeld(debugMenuChord, downMask);
}

bool Bindings::chordDown(const std::vector<int> &chord, uint32_t downMask) {
  return chordHeld(chord, downMask);
}

uint16_t Bindings::pad(uint8_t sdlButton, PadFamily family) const {
  if (nintendoSwap && family == PadFamily::Nintendo)
    sdlButton = nintendoSwapped(sdlButton);
  return sdlButton < SDL_CONTROLLER_BUTTON_MAX ? pad_[sdlButton] : 0;
}

int snapFastForwardSpeed(double speed) {
  int best = kFastForwardSpeeds[0];
  for (int sp : kFastForwardSpeeds)
    if (std::abs(sp - speed) < std::abs(best - speed))
      best = sp;
  return best;
}

int Bindings::applyToml(std::string_view text, std::vector<std::string> &errors) {
  toml::value doc;
  try {
    doc = toml::parse_str(std::string(text));
  } catch (const std::exception &e) {
    errors.push_back(e.what());
    return 0;
  }
  int applied = 0;
  // `value` is a pad-button name or "none"; false (with a message) if neither.
  auto padValue = [&](const std::string &where, const toml::value &v, uint16_t &out) {
    if (!v.is_string()) {
      errors.push_back(fmt::format("{}: expected a button name in quotes", where));
      return false;
    }
    const std::string s = v.as_string();
    if (lower(s) == "none") {
      out = 0;
      return true;
    }
    if (!(out = padButtonFromName(s))) {
      errors.push_back(fmt::format("{}: unknown pad button \"{}\"", where, s));
      return false;
    }
    return true;
  };

  if (doc.contains("keyboard")) {
    for (const auto &[name, v] : doc.at("keyboard").as_table()) {
      const std::string where = "[keyboard] " + name;
      if (name == "bug_report" || name == "debug_menu") {
        const std::string k = v.is_string() ? v.as_string() : std::string();
        const SDL_Keycode code = lower(k) == "none" ? SDLK_UNKNOWN : SDL_GetKeyFromName(k.c_str());
        if (code == SDLK_UNKNOWN && lower(k) != "none") {
          errors.push_back(fmt::format("{}: unknown key \"{}\"", where, k));
          continue;
        }
        (name == "debug_menu" ? debugMenuKey : bugReportKey) = code;
        ++applied;
        continue;
      }
      if (name == "fast_forward" || name == "map") {
        const std::string k = v.is_string() ? v.as_string() : std::string();
        const SDL_Keycode code = lower(k) == "none" ? SDLK_UNKNOWN : SDL_GetKeyFromName(k.c_str());
        if (code == SDLK_UNKNOWN && lower(k) != "none") {
          errors.push_back(fmt::format("{}: unknown key \"{}\"", where, k));
          continue;
        }
        (name == "map" ? mapKey : fastForwardKey) = code;
        ++applied;
        continue;
      }
      const SDL_Keycode code = SDL_GetKeyFromName(name.c_str());
      if (code == SDLK_UNKNOWN) {
        errors.push_back(fmt::format("{}: unknown key name", where));
        continue;
      }
      uint16_t btn = 0;
      if (!padValue(where, v, btn))
        continue;
      std::erase_if(keys_, [&](const Key &k) { return k.key == code; });
      if (btn)
        keys_.push_back({code, btn});
      ++applied;
    }
  }

  if (doc.contains("controller")) {
    for (const auto &[name, v] : doc.at("controller").as_table()) {
      const std::string where = "[controller] " + name;
      if (name == "nintendo_swap") {
        if (!v.is_boolean()) {
          errors.push_back(fmt::format("{}: expected true or false", where));
          continue;
        }
        nintendoSwap = v.as_boolean();
        ++applied;
        continue;
      }
      if (name == "bug_report" || name == "debug_menu" || name == "state_save" ||
          name == "state_load" || name == "state_slot") {
        // "leftstick+rightstick": buttons held together; "none" unbinds.
        const std::string s = v.is_string() ? v.as_string() : std::string();
        std::vector<int> chord;
        bool good = !s.empty();
        if (lower(s) != "none") {
          std::string_view rest = s;
          while (good && !rest.empty()) {
            const size_t plus = rest.find('+');
            const std::string part(rest.substr(0, plus));
            rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
            const auto b = SDL_GameControllerGetButtonFromString(part.c_str());
            good = b != SDL_CONTROLLER_BUTTON_INVALID && b < 32;
            if (good)
              chord.push_back(b);
          }
        }
        if (!good) {
          errors.push_back(fmt::format(
              "{}: expected controller buttons joined by '+' (\"leftstick+rightstick\") or "
              "\"none\", not \"{}\"",
              where, s));
          continue;
        }
        (name == "debug_menu"   ? debugMenuChord
         : name == "state_save" ? stateSaveChord
         : name == "state_load" ? stateLoadChord
         : name == "state_slot" ? stateSlotChord
                                : bugReportChord) = std::move(chord);
        ++applied;
        continue;
      }
      if (name == "fast_forward" || name == "map") {
        const std::string s = v.is_string() ? v.as_string() : std::string();
        const auto b = SDL_GameControllerGetButtonFromString(s.c_str());
        if (b == SDL_CONTROLLER_BUTTON_INVALID && lower(s) != "none") {
          errors.push_back(fmt::format("{}: unknown controller button \"{}\"", where, s));
          continue;
        }
        (name == "map" ? mapButton : fastForwardButton) =
            b == SDL_CONTROLLER_BUTTON_INVALID ? -1 : b;
        ++applied;
        continue;
      }
      const auto b = SDL_GameControllerGetButtonFromString(name.c_str());
      if (b == SDL_CONTROLLER_BUTTON_INVALID) {
        errors.push_back(fmt::format("{}: unknown controller button (SDL names: a, b, x, "
                                     "y, back, start, leftshoulder, dpup, ...)",
                                     where));
        continue;
      }
      uint16_t btn = 0;
      if (!padValue(where, v, btn))
        continue;
      pad_[b] = btn;
      ++applied;
    }
  }
  if (doc.contains("fast_forward")) {
    for (const auto &[name, v] : doc.at("fast_forward").as_table()) {
      const std::string where = "[fast_forward] " + name;
      if (name == "speed") {
        const double d = v.is_floating() ? v.as_floating()
                         : v.is_integer() ? static_cast<double>(v.as_integer())
                                          : 0.0;
        if (!(d > 0)) {
          errors.push_back(fmt::format("{}: expected 2, 3, 4 or 8", where));
          continue;
        }
        const int snapped = snapFastForwardSpeed(d);
        if (snapped != d) // an older file allowed 2..64
          fmt::print(stderr, "[controls] {} = {} is now {} (choices: 2, 3, 4, 8)\n", where,
                     d, snapped);
        fastForwardSpeed = snapped;
      } else if (name == "audio") {
        const std::string s = v.is_string() ? lower(v.as_string()) : std::string();
        if (s != "play" && s != "mute") {
          errors.push_back(fmt::format("{}: expected play or mute", where));
          continue;
        }
        fastForwardMute = s == "mute";
      } else {
        errors.push_back(fmt::format("{}: unknown setting", where));
        continue;
      }
      ++applied;
    }
  }
  if (doc.contains("prompts")) {
    for (const auto &[name, v] : doc.at("prompts").as_table()) {
      const std::string where = "[prompts] " + name;
      const std::string s = v.is_string() ? lower(v.as_string()) : std::string();
      auto number = [&](double lo, double hi, double &out) {
        const double d = v.is_floating() ? v.as_floating()
                         : v.is_integer() ? static_cast<double>(v.as_integer())
                                          : -1e300;
        if (d < lo || d > hi) {
          errors.push_back(fmt::format("{}: expected a number from {} to {}", where, lo, hi));
          return false;
        }
        out = d;
        return true;
      };
      double d = 0;
      if (name == "follow") {
        if (s == "last")
          prompts.mode = PromptMode::FollowLast;
        else if (s == "controller")
          prompts.mode = PromptMode::AlwaysGamepad;
        else if (s == "keyboard")
          prompts.mode = PromptMode::AlwaysKeyboard;
        else {
          errors.push_back(fmt::format("{}: expected \"last\", \"controller\" or \"keyboard\"", where));
          continue;
        }
      } else if (name == "icons") {
        // The player's override of the button set (never "game": that is
        // `style`). Generic is reachable only here.
        if (s != "auto" && s != "xbox" && s != "playstation" && s != "nintendo" &&
            s != "generic") {
          errors.push_back(fmt::format(
              "{}: expected auto, xbox, playstation, nintendo or generic", where));
          continue;
        }
        promptStyle = s;
      } else if (name == "style") {
        if (s != "auto" && s != "xbox" && s != "playstation" && s != "nintendo" &&
            s != "generic" && s != "game") {
          errors.push_back(fmt::format(
              "{}: expected auto, xbox, playstation, nintendo, generic or game", where));
          continue;
        }
        promptStyle = s;
      } else if (name == "mouse_distance") {
        if (!number(1, 10000, d))
          continue;
        prompts.mouseDistancePx = d;
      } else if (name == "mouse_window_ms") {
        if (!number(1, 60000, d))
          continue;
        prompts.mouseWindowMs = static_cast<uint32_t>(d);
      } else if (name == "mouse_events") {
        if (!number(1, 1000, d))
          continue;
        prompts.mouseMinEvents = static_cast<int>(d);
      } else if (name == "stick_deadzone") {
        if (!number(0, 0.95, d))
          continue;
        prompts.stickDeadzone = d;
      } else if (name == "hold_off_ms") {
        if (!number(0, 60000, d))
          continue;
        prompts.holdOffMs = static_cast<uint32_t>(d);
      } else {
        errors.push_back(fmt::format("{}: unknown setting", where));
        continue;
      }
      ++applied;
    }
  }
  if (doc.contains("menus")) {
    for (const auto &[name, v] : doc.at("menus").as_table()) {
      const std::string where = "[menus] " + name;
      if (name != "confirm") {
        errors.push_back(fmt::format("{}: unknown setting", where));
        continue;
      }
      bool modern = true;
      if (!v.is_string() || !confirmLayoutFromName(v.as_string(), modern)) {
        errors.push_back(fmt::format("{}: expected \"modern\" or \"original\"", where));
        continue;
      }
      confirmSwap = modern;
      ++applied;
    }
  }

  return applied;
}

} // namespace ps1::input

namespace ps1::input {

bool confirmLayoutFromName(std::string_view name, bool &modern) {
  const std::string n = lower(std::string(name));
  if (n == "modern")
    modern = true;
  else if (n == "original")
    modern = false;
  else
    return false;
  return true;
}

} // namespace ps1::input
