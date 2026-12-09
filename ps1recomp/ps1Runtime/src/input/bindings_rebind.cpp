// ps1Runtime -- in-game rebinding of the player's bindings
// (runtime/input/bindings.h, runtime/ui/controls_menu.h): the changes to a
// Bindings, and the controls.toml text that holds them.

#include <runtime/input/bindings.h>
#include <runtime/input/input.h>

#include <SDL2/SDL_keyboard.h>
#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <iterator>

namespace ps1::input {

namespace {

// The controller buttons in the order the prompt icons look for a binding.
constexpr int kPadOrder[] = {
    SDL_CONTROLLER_BUTTON_A,            SDL_CONTROLLER_BUTTON_B,
    SDL_CONTROLLER_BUTTON_X,            SDL_CONTROLLER_BUTTON_Y,
    SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
    SDL_CONTROLLER_BUTTON_LEFTSTICK,    SDL_CONTROLLER_BUTTON_RIGHTSTICK,
    SDL_CONTROLLER_BUTTON_START,        SDL_CONTROLLER_BUTTON_BACK,
    SDL_CONTROLLER_BUTTON_DPAD_UP,      SDL_CONTROLLER_BUTTON_DPAD_DOWN,
    SDL_CONTROLLER_BUTTON_DPAD_LEFT,    SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
};

std::string lowerStr(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

// The bottom/right and left/top face pairs of a Nintendo pad (as bindings.cpp).
int nintendoSwapOf(int b) {
  switch (b) {
  case SDL_CONTROLLER_BUTTON_A: return SDL_CONTROLLER_BUTTON_B;
  case SDL_CONTROLLER_BUTTON_B: return SDL_CONTROLLER_BUTTON_A;
  case SDL_CONTROLLER_BUTTON_X: return SDL_CONTROLLER_BUTTON_Y;
  case SDL_CONTROLLER_BUTTON_Y: return SDL_CONTROLLER_BUTTON_X;
  default: return b;
  }
}

std::string tomlKey(const std::string &name) {
  bool bare = !name.empty();
  for (const unsigned char ch : name)
    bare = bare && (std::isalnum(ch) || ch == '_' || ch == '-');
  if (bare)
    return name;
  std::string q = "\"";
  for (const char ch : name) {
    if (ch == '"' || ch == '\\')
      q += '\\';
    q += ch;
  }
  return q + "\"";
}

std::string trimmed(std::string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
    ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
    --b;
  return std::string(s.substr(a, b - a));
}

} // namespace

int Bindings::storageIndex(int sdlButton, PadFamily family) const {
  if (nintendoSwap && family == PadFamily::Nintendo)
    return nintendoSwapOf(sdlButton);
  return sdlButton;
}

Bindings::Reserved Bindings::reservedKey(SDL_Keycode key) const {
  if (key == SDLK_ESCAPE || key == SDLK_AC_BACK)
    return Reserved::Escape;
  if (key >= SDLK_F1 && key <= SDLK_F12)
    return Reserved::FunctionKey;
  if (key == SDLK_LALT || key == SDLK_RALT || key == SDLK_LGUI || key == SDLK_RGUI)
    return Reserved::Modifier;
  if (key == SDLK_UNKNOWN)
    return Reserved::None;
  if (key == SDLK_DELETE) // the Controls screen's clear key
    return Reserved::Clear;
  if (key == mapKey)
    return Reserved::Map;
  if (key == bugReportKey)
    return Reserved::BugReport;
  if (key == debugMenuKey)
    return Reserved::DebugMenu;
  return Reserved::None;
}

Bindings::Reserved Bindings::reservedPad(int sdlButton) const {
  if (sdlButton == SDL_CONTROLLER_BUTTON_GUIDE)
    return Reserved::Guide;
  if (sdlButton >= 0 && sdlButton == mapButton)
    return Reserved::Map;
  return Reserved::None;
}

bool Bindings::isFastForwardButton(int sdlButton, PadFamily family) const {
  return fastForwardButton >= 0 && sdlButton >= 0 && sdlButton < SDL_CONTROLLER_BUTTON_MAX &&
         storageIndex(sdlButton, family) == fastForwardButton;
}

int Bindings::fastForwardPadFor(PadFamily family) const {
  return fastForwardButton < 0 ? -1 : storageIndex(fastForwardButton, family);
}

int Bindings::padButtonFor(uint16_t button, PadFamily family) const {
  if (!button)
    return -1;
  for (const int sdl : kPadOrder)
    if (pad(static_cast<uint8_t>(sdl), family) == button)
      return sdl;
  for (int sdl = 0; sdl < SDL_CONTROLLER_BUTTON_MAX; ++sdl) // paddles, ...
    if (pad(static_cast<uint8_t>(sdl), family) == button)
      return sdl;
  return -1;
}

SDL_Keycode Bindings::keyFor(uint16_t button) const {
  for (const auto &k : keys_)
    if (k.button == button)
      return k.key;
  return SDLK_UNKNOWN;
}

Bindings::RebindOutcome Bindings::rebindPad(uint16_t button, int sdlButton, PadFamily family) {
  RebindOutcome out;
  if (!button || sdlButton < 0 || sdlButton >= SDL_CONTROLLER_BUTTON_MAX)
    return out;
  if (const Reserved why = reservedPad(sdlButton); why != Reserved::None) {
    out.result = Rebind::Reserved;
    out.why = why;
    return out;
  }
  const int idx = storageIndex(sdlButton, family);
  if (idx < 0 || idx >= SDL_CONTROLLER_BUTTON_MAX)
    return out;
  const uint16_t other = pad_[idx];
  if (other == button) {
    out.result = Rebind::Unchanged;
    return out;
  }
  // Where this button is now: the first of its inputs, in the icons' order.
  int prev = -1;
  for (const int i : kPadOrder)
    if (pad_[i] == button) {
      prev = i;
      break;
    }
  if (prev < 0)
    for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i)
      if (pad_[i] == button) {
        prev = i;
        break;
      }
  for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i)
    if (pad_[i] == button)
      pad_[i] = 0;
  out.other = other;
  out.result = Rebind::Ok;
  if (other) {
    if (prev >= 0) {
      pad_[prev] = other;
      out.result = Rebind::Swapped;
    } else {
      out.result = Rebind::TookOver;
    }
  } else if (idx == fastForwardButton) {
    // Fast forward alone had this button: it trades places like a PS1 button
    // would, taking the button's old one (or none). If a file made fast
    // forward share it with another PS1 button, that button is the one
    // displaced above and fast forward stays on the shared button.
    out.otherFastForward = true;
    fastForwardButton = prev;
    out.result = prev >= 0 ? Rebind::Swapped : Rebind::TookOver;
  }
  pad_[idx] = button;
  return out;
}

Bindings::RebindOutcome Bindings::rebindFastForwardPad(int sdlButton, PadFamily family) {
  RebindOutcome out;
  if (sdlButton < 0 || sdlButton >= SDL_CONTROLLER_BUTTON_MAX)
    return out;
  if (const Reserved why = reservedPad(sdlButton); why != Reserved::None) {
    out.result = Rebind::Reserved;
    out.why = why;
    return out;
  }
  const int idx = storageIndex(sdlButton, family);
  if (idx < 0 || idx >= SDL_CONTROLLER_BUTTON_MAX)
    return out;
  if (idx == fastForwardButton) {
    out.result = Rebind::Unchanged;
    return out;
  }
  const uint16_t other = pad_[idx];
  const int old = fastForwardButton;
  out.result = Rebind::Ok;
  if (other) { // a PS1 button had it: it takes fast forward's old button, if that is free
    out.other = other;
    pad_[idx] = 0;
    if (old >= 0 && pad_[old] == 0) {
      pad_[old] = other;
      out.result = Rebind::Swapped;
    } else {
      out.result = Rebind::TookOver;
    }
  }
  fastForwardButton = idx;
  return out;
}

Bindings::RebindOutcome Bindings::rebindFastForwardKey(SDL_Keycode key) {
  RebindOutcome out;
  if (key == SDLK_UNKNOWN)
    return out;
  if (const Reserved why = reservedKey(key); why != Reserved::None) {
    out.result = Rebind::Reserved;
    out.why = why;
    return out;
  }
  if (key == fastForwardKey) {
    out.result = Rebind::Unchanged;
    return out;
  }
  const uint16_t other = this->key(key);
  const SDL_Keycode old = fastForwardKey;
  out.result = Rebind::Ok;
  if (other) { // the key's entry goes to fast forward's old key, if that is free
    out.other = other;
    const auto it = std::find_if(keys_.begin(), keys_.end(), [&](const Key &k) { return k.key == key; });
    if (old != SDLK_UNKNOWN && this->key(old) == 0) {
      it->key = old;
      out.result = Rebind::Swapped;
    } else {
      keys_.erase(it);
      out.result = Rebind::TookOver;
    }
  }
  fastForwardKey = key;
  return out;
}

Bindings::RebindOutcome Bindings::rebindKey(uint16_t button, SDL_Keycode key) {
  RebindOutcome out;
  if (!button || key == SDLK_UNKNOWN)
    return out;
  if (const Reserved why = reservedKey(key); why != Reserved::None) {
    out.result = Rebind::Reserved;
    out.why = why;
    return out;
  }
  // Fast forward's key: an entry a file left for it is dead, so it goes.
  const bool ffHad = fastForwardKey != SDLK_UNKNOWN && key == fastForwardKey;
  if (ffHad)
    std::erase_if(keys_, [&](const Key &k) { return k.key == key; });
  const uint16_t other = this->key(key);
  if (other == button) {
    out.result = Rebind::Unchanged;
    return out;
  }
  const SDL_Keycode prevKey = keyFor(button);
  out.other = other;
  out.result = Rebind::Ok;
  if (ffHad) {
    // Fast forward trades places: it takes the button's old first key, which
    // is freed (or it is left with none).
    out.otherFastForward = true;
    if (prevKey != SDLK_UNKNOWN) {
      for (auto &k : keys_)
        if (k.key == prevKey && k.button == button) {
          k.key = key; // in place: its other keys keep their order
          break;
        }
      fastForwardKey = prevKey;
      out.result = Rebind::Swapped;
    } else {
      keys_.push_back({key, button});
      fastForwardKey = SDLK_UNKNOWN;
      out.result = Rebind::TookOver;
    }
  } else if (other) {
    // The key's entry becomes this button's; the other button gets this
    // button's old first key, or nothing.
    for (auto &k : keys_)
      if (k.key == key)
        k.button = button;
    if (prevKey != SDLK_UNKNOWN) {
      for (auto &k : keys_)
        if (k.key == prevKey && k.button == button && k.key != key) {
          k.button = other;
          break;
        }
      out.result = Rebind::Swapped;
    } else {
      out.result = Rebind::TookOver;
    }
  } else if (prevKey != SDLK_UNKNOWN) {
    for (auto &k : keys_)
      if (k.key == prevKey && k.button == button) {
        k.key = key; // in place: its other keys keep their order
        break;
      }
  } else {
    keys_.push_back({key, button});
  }
  // The new key is the button's first, so the icons and the screen show it.
  auto mine = std::find_if(keys_.begin(), keys_.end(), [&](const Key &k) { return k.key == key; });
  auto first = std::find_if(keys_.begin(), keys_.end(),
                            [&](const Key &k) { return k.button == button; });
  if (mine != keys_.end() && first != keys_.end() && first < mine) {
    const Key k = *mine;
    keys_.erase(mine);
    keys_.insert(keys_.begin() + (first - keys_.begin()), k);
  }
  return out;
}

bool Bindings::clearPad(uint16_t button) {
  bool any = false;
  if (!button)
    return false;
  for (auto &p : pad_)
    if (p == button) {
      p = 0;
      any = true;
    }
  return any;
}

bool Bindings::clearKey(uint16_t button) {
  if (!button)
    return false;
  return std::erase_if(keys_, [&](const Key &k) { return k.button == button; }) > 0;
}

bool Bindings::clearFastForwardPad() {
  const bool had = fastForwardButton >= 0;
  fastForwardButton = -1;
  return had;
}

bool Bindings::clearFastForwardKey() {
  const bool had = fastForwardKey != SDLK_UNKNOWN;
  fastForwardKey = SDLK_UNKNOWN;
  return had;
}

bool Bindings::isMenuEssential(uint16_t b) {
  return b == BTN_UP || b == BTN_DOWN || b == BTN_LEFT || b == BTN_RIGHT || b == BTN_CROSS ||
         b == BTN_CIRCLE || b == BTN_START;
}

void Bindings::resetLayout(const Bindings &baseline) {
  keys_ = baseline.keys_;
  fastForwardKey = baseline.fastForwardKey;
  fastForwardButton = baseline.fastForwardButton;
  std::copy(std::begin(baseline.pad_), std::end(baseline.pad_), std::begin(pad_));
}

bool Bindings::sameLayout(const Bindings &o) const {
  if (fastForwardKey != o.fastForwardKey || fastForwardButton != o.fastForwardButton)
    return false;
  for (const auto &k : keys_)
    if (o.key(k.key) != k.button)
      return false;
  for (const auto &k : o.keys_)
    if (key(k.key) != k.button)
      return false;
  return std::equal(std::begin(pad_), std::end(pad_), std::begin(o.pad_));
}

std::string Bindings::controlsToml(std::string_view existing, const Bindings &base) const {
  constexpr int kFastForwardId = -1000; // a `fast_forward = ...` line, not a PS1 binding
  struct Want {
    int id;           // the key code or the controller button, or kFastForwardId
    std::string line; // `Name = "button"`
    bool used = false;
  };
  std::vector<Want> keyW, padW;
  {
    // In the layout's own order, so the file reads like the example; then the
    // keys only the baseline had (now unbound).
    std::vector<SDL_Keycode> ordered;
    for (const auto &k : keys_)
      if (std::find(ordered.begin(), ordered.end(), k.key) == ordered.end())
        ordered.push_back(k.key);
    for (const auto &k : base.keys_)
      if (std::find(ordered.begin(), ordered.end(), k.key) == ordered.end())
        ordered.push_back(k.key);
    for (const SDL_Keycode code : ordered) {
      const uint16_t want = key(code);
      if (want == base.key(code))
        continue;
      const std::string name = SDL_GetKeyName(code);
      if (name.empty() || SDL_GetKeyFromName(name.c_str()) != code)
        continue; // can't be written so the loader reads it back
      keyW.push_back({static_cast<int>(code),
                      fmt::format("{} = \"{}\"", tomlKey(name), want ? padButtonName(want) : "none")});
    }
  }
  if (fastForwardKey != base.fastForwardKey) {
    const std::string name = fastForwardKey == SDLK_UNKNOWN ? "none" : SDL_GetKeyName(fastForwardKey);
    if (!name.empty() && (fastForwardKey == SDLK_UNKNOWN ||
                          SDL_GetKeyFromName(name.c_str()) == fastForwardKey))
      keyW.push_back({kFastForwardId, fmt::format("fast_forward = \"{}\"", name)});
  }
  if (fastForwardButton != base.fastForwardButton) {
    const char *name = fastForwardButton < 0 ? "none"
                       : SDL_GameControllerGetStringForButton(
                             static_cast<SDL_GameControllerButton>(fastForwardButton));
    if (name && *name)
      padW.push_back({kFastForwardId, fmt::format("fast_forward = \"{}\"", name)});
  }
  for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
    if (pad_[i] == base.pad_[i])
      continue;
    const char *name = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(i));
    if (!name || !*name)
      continue;
    padW.push_back({i, fmt::format("{} = \"{}\"", name, pad_[i] ? padButtonName(pad_[i]) : "none")});
  }

  const bool crlf = existing.find("\r\n") != std::string_view::npos;
  const char *eol = crlf ? "\r\n" : "\n";
  std::vector<std::string> lines;
  for (size_t p = 0; p < existing.size();) {
    size_t q = existing.find('\n', p);
    if (q == std::string_view::npos)
      q = existing.size();
    std::string l(existing.substr(p, q - p));
    if (!l.empty() && l.back() == '\r')
      l.pop_back();
    lines.push_back(std::move(l));
    p = q + 1;
  }

  enum class Sec { Other, Keyboard, Controller } sec = Sec::Other;
  bool seen[3] = {false, false, false};
  std::vector<std::string> out;
  size_t insertAt = 0;
  auto wants = [&](Sec s) -> std::vector<Want> & { return s == Sec::Keyboard ? keyW : padW; };
  // At a section's end: the bindings not yet written go after its last
  // key/value line.
  auto flush = [&] {
    if (sec == Sec::Other)
      return;
    for (auto &w : wants(sec))
      if (!w.used) {
        w.used = true;
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(insertAt++), w.line);
      }
  };
  static const char *const kKeySpecial[] = {"map", "bug_report", "debug_menu"};
  static const char *const kPadSpecial[] = {"nintendo_swap", "bug_report", "debug_menu",
                                            "state_save",    "state_load", "state_slot",
                                            "map"};
  for (const std::string &line : lines) {
    const std::string t = trimmed(line);
    if (!t.empty() && t[0] == '[') {
      flush();
      sec = Sec::Other;
      if (t.size() > 1 && t[1] != '[') {
        const size_t close = t.find(']');
        const std::string name =
            trimmed(t.substr(1, close == std::string::npos ? std::string::npos : close - 1));
        if (name == "keyboard")
          sec = Sec::Keyboard;
        else if (name == "controller")
          sec = Sec::Controller;
        if (sec != Sec::Other)
          seen[static_cast<int>(sec)] = true;
      }
      out.push_back(line);
      insertAt = out.size();
      continue;
    }
    if (sec != Sec::Other && !t.empty() && t[0] != '#') {
      // `Name = "button"` or `"Quoted Name" = "button"`.
      std::string name;
      size_t i = 0;
      if (t[0] == '"') {
        const size_t e = t.find('"', 1);
        if (e != std::string::npos) {
          name = t.substr(1, e - 1);
          i = e + 1;
        }
      } else {
        while (i < t.size() && t[i] != '=' && t[i] != ' ' && t[i] != '\t')
          ++i;
        name = t.substr(0, i);
      }
      while (i < t.size() && (t[i] == ' ' || t[i] == '\t'))
        ++i;
      if (!name.empty() && i < t.size() && t[i] == '=') {
        ++i;
        while (i < t.size() && (t[i] == ' ' || t[i] == '\t'))
          ++i;
        const bool stringValue = i < t.size() && t[i] == '"';
        const std::string l = lowerStr(name);
        int id = -1;
        if (stringValue && l == "fast_forward") {
          id = kFastForwardId;
        } else if (stringValue && sec == Sec::Keyboard) {
          bool special = false;
          for (const char *s : kKeySpecial)
            special = special || l == s;
          const SDL_Keycode code = special ? SDLK_UNKNOWN : SDL_GetKeyFromName(name.c_str());
          if (code != SDLK_UNKNOWN)
            id = static_cast<int>(code);
        } else if (stringValue) {
          bool special = false;
          for (const char *s : kPadSpecial)
            special = special || l == s;
          const auto b = special ? SDL_CONTROLLER_BUTTON_INVALID
                                 : SDL_GameControllerGetButtonFromString(name.c_str());
          if (b != SDL_CONTROLLER_BUTTON_INVALID)
            id = static_cast<int>(b);
        }
        if (id != -1) { // a binding line: ours to rewrite or drop
          for (auto &w : wants(sec))
            if (w.id == id && !w.used) {
              w.used = true;
              out.push_back(w.line);
              insertAt = out.size();
              break;
            }
          continue;
        }
        out.push_back(line);
        insertAt = out.size();
        continue;
      }
    }
    out.push_back(line);
  }
  flush();
  // A section the file lacked.
  for (const Sec s : {Sec::Keyboard, Sec::Controller}) {
    bool pending = false;
    for (const auto &w : wants(s))
      pending = pending || !w.used;
    if (!pending)
      continue;
    if (!out.empty() && !trimmed(out.back()).empty())
      out.emplace_back();
    out.push_back(s == Sec::Keyboard ? "[keyboard]" : "[controller]");
    for (auto &w : wants(s))
      if (!w.used) {
        w.used = true;
        out.push_back(w.line);
      }
  }
  std::string text;
  for (const auto &l : out) {
    text += l;
    text += eol;
  }
  return text;
}

} // namespace ps1::input
