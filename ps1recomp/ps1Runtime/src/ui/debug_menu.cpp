// ps1Runtime -- the debug menu; see runtime/ui/debug_menu.h.

#include "runtime/ui/debug_menu.h"

#include "runtime/ui/strings.h"

#include <algorithm>
#include <cctype>
#include <fmt/format.h>

namespace ps1::ui {

DebugMenu::DebugMenu(std::vector<Cheat> cheats, std::vector<Room> rooms, int lastZone,
                     std::vector<ActionItem> actions)
    : cheats_(std::move(cheats)), rooms_(std::move(rooms)), actions_(std::move(actions)) {
  std::sort(rooms_.begin(), rooms_.end(), [](const Room &a, const Room &b) {
    return a.zone != b.zone ? a.zone < b.zone : a.map < b.map;
  });
  for (const Room &r : rooms_)
    if (zones_.empty() || zones_.back() != r.zone)
      zones_.push_back(r.zone);
  const auto it = std::find(zones_.begin(), zones_.end(), lastZone);
  zoneCursor_ = it == zones_.end() ? 0 : static_cast<int>(it - zones_.begin());
}

std::vector<int> DebugMenu::roomsOf(int zone) const {
  std::vector<int> out;
  for (size_t i = 0; i < rooms_.size(); ++i)
    if (rooms_[i].zone == zone)
      out.push_back(static_cast<int>(i));
  return out;
}

int DebugMenu::currentZone() const {
  return zones_.empty() ? -1 : zones_[std::clamp(zoneCursor_, 0, static_cast<int>(zones_.size()) - 1)];
}

int DebugMenu::count() const {
  switch (page_) {
  case Page::Cheats: return static_cast<int>(cheats_.size());
  case Page::Warp:
    return inRooms_ ? static_cast<int>(roomsOf(currentZone()).size())
                    : static_cast<int>(zones_.size());
  case Page::Actions: return static_cast<int>(actions_.size());
  default: return 0;
  }
}

int DebugMenu::cursor() const {
  switch (page_) {
  case Page::Cheats: return cheatCursor_;
  case Page::Warp: return inRooms_ ? roomCursor_ : zoneCursor_;
  case Page::Actions: return actionCursor_;
  default: return -1;
  }
}

std::optional<std::pair<std::string, bool>> DebugMenu::takeCheatToggle() {
  auto t = std::move(toggle_);
  toggle_.reset();
  return t;
}

std::optional<DebugMenu::Warp> DebugMenu::takeWarp() {
  auto w = warp_;
  warp_.reset();
  return w;
}

std::optional<std::string> DebugMenu::takeAction() {
  auto a = std::move(action_);
  action_.reset();
  return a;
}

void DebugMenu::openPage(Page p) {
  page_ = p;
  visitedWarp_ = visitedWarp_ || p == Page::Warp;
  inRooms_ = false;
}

void DebugMenu::handle(Action a) {
  if (finished_)
    return;
  const int n = count();
  auto move = [&](int &cur, int step) {
    if (n > 0)
      cur = (cur + step + n) % n;
  };
  int dummy = 0;
  int &cur = page_ == Page::Cheats ? cheatCursor_
           : page_ == Page::Warp   ? (inRooms_ ? roomCursor_ : zoneCursor_)
           : page_ == Page::Actions ? actionCursor_
                                    : dummy;
  switch (a) {
  case Action::Up: move(cur, -1); return;
  case Action::Down: move(cur, +1); return;
  case Action::Left:
  case Action::Right:
    if (page_ == Page::Cheats && n > 0) {
      Cheat &c = cheats_[cheatCursor_];
      const bool want = a == Action::Left; // "On" is on the left, like Settings
      if (c.on != want) {
        c.on = want;
        toggle_ = std::make_pair(c.name, c.on);
      }
    } else if (page_ == Page::Warp) {
      // A page of the list at a time.
      if (n > 0)
        cur = std::clamp(cur + (a == Action::Left ? -kVisibleRows : kVisibleRows), 0, n - 1);
    }
    return;
  case Action::PrevPage:
  case Action::NextPage: {
    const int pages = static_cast<int>(Page::Count);
    openPage(static_cast<Page>((static_cast<int>(page_) + (a == Action::NextPage ? 1 : pages - 1)) %
                               pages));
    return;
  }
  case Action::Confirm:
    if (page_ == Page::Cheats && n > 0) {
      Cheat &c = cheats_[cheatCursor_];
      c.on = !c.on;
      toggle_ = std::make_pair(c.name, c.on);
    } else if (page_ == Page::Warp && n > 0) {
      if (!inRooms_) {
        inRooms_ = true;
        roomCursor_ = 0;
      } else {
        const Room &r = rooms_[roomsOf(currentZone())[roomCursor_]];
        warp_ = Warp{r.zone, r.map};
        finished_ = true;
      }
    } else if (page_ == Page::Actions && n > 0) {
      action_ = actions_[actionCursor_].id;
      finished_ = true;
    }
    return;
  case Action::Back:
    if (page_ == Page::Warp && inRooms_)
      inRooms_ = false;
    else
      finished_ = true;
    return;
  default: return;
  }
}

View DebugMenu::view(const FirstBootIcons &icons) const {
  View v;
  v.title = tr("debug.title");
  v.pageInfo = fmt::format("{}/{}", static_cast<int>(page_) + 1, static_cast<int>(Page::Count));
  // A window of kVisibleRows rows around the cursor.
  auto window = [&](int total, int cur) {
    const int first = std::clamp(cur - kVisibleRows / 2, 0, std::max(0, total - kVisibleRows));
    return std::make_pair(first, std::min(total, first + kVisibleRows));
  };
  bool picker = false;
  switch (page_) {
  case Page::Cheats: {
    v.heading = tr("debug.page.cheats");
    if (cheats_.empty())
      v.body.push_back(tr("debug.empty.cheats"));
    for (const Cheat &c : cheats_) {
      Row r;
      r.kind = Row::Kind::Picker;
      r.label = c.name;
      r.value = tr(c.on ? "common.on" : "common.off");
      r.canLeft = !c.on;
      r.canRight = c.on;
      v.rows.push_back(r);
    }
    v.cursor = cheats_.empty() ? -1 : cheatCursor_;
    if (!cheats_.empty())
      v.footnote = cheats_[cheatCursor_].about;
    picker = !cheats_.empty();
    break;
  }
  case Page::Warp: {
    if (zones_.empty()) {
      v.heading = tr("debug.page.warp");
      v.body.push_back(tr("debug.empty.rooms"));
      break;
    }
    if (!inRooms_) {
      v.heading = tr("debug.page.warp_zone");
      const auto [first, last] = window(static_cast<int>(zones_.size()), zoneCursor_);
      for (int i = first; i < last; ++i) {
        const auto rs = roomsOf(zones_[i]);
        Row r;
        r.kind = Row::Kind::Action;
        // The area the map screen titles the zone with ("Snowfly Forest"),
        // from its first room that has one; else the zone's first room with
        // a real name (a few scenes' rooms are named "2", "<3" or nothing).
        std::string name;
        for (int k : rs)
          if (!rooms_[k].area.empty()) {
            name = rooms_[k].area;
            break;
          }
        if (name.empty()) {
          name = rooms_[rs.front()].name;
          for (int k : rs) {
            const std::string &n = rooms_[k].name;
            if (std::count_if(n.begin(), n.end(), [](char ch) {
                  return std::isalpha(static_cast<unsigned char>(ch));
                }) >= 3) {
              name = n;
              break;
            }
          }
        }
        r.label = tr("debug.warp.zone_row",
                     {{"zone", fmt::format("{:3}", zones_[i])},
                      {"name", name},
                      {"more", rs.size() > 1 ? tr("debug.warp.more", {{"count", rs.size() - 1}})
                                             : std::string()}});
        v.rows.push_back(r);
      }
      v.cursor = zoneCursor_ - first;
      v.footnote = tr("debug.warp.zones_note", {{"count", zones_.size()}});
    } else {
      const int zone = currentZone();
      v.heading = tr("debug.page.warp_zone_n", {{"zone", zone}});
      const auto rs = roomsOf(zone);
      const auto [first, last] = window(static_cast<int>(rs.size()), roomCursor_);
      for (int i = first; i < last; ++i) {
        Row r;
        r.kind = Row::Kind::Action;
        r.label = tr("debug.warp.room_row", {{"zone", zone},
                                           {"map", rooms_[rs[i]].map},
                                           {"name", rooms_[rs[i]].name}});
        v.rows.push_back(r);
      }
      v.cursor = roomCursor_ - first;
      v.footnote = tr("debug.warp.room_note");
    }
    break;
  }
  case Page::Actions: {
    v.heading = tr("debug.page.actions");
    if (actions_.empty())
      v.body.push_back(tr("debug.empty.actions"));
    for (const ActionItem &a : actions_) {
      Row r;
      r.kind = Row::Kind::Action;
      r.label = a.label;
      v.rows.push_back(r);
    }
    v.cursor = actions_.empty() ? -1 : actionCursor_;
    if (!actions_.empty())
      v.footnote = actions_[actionCursor_].about;
    break;
  }
  default:
    v.heading = tr("debug.page.info");
    v.body = info_;
    break;
  }
  v.prompts.push_back({{icons.pageL, icons.pageR}, tr("prompt.page")});
  if (picker)
    v.prompts.push_back({{icons.left, icons.right}, tr("prompt.switch")});
  else if (page_ == Page::Warp && !zones_.empty())
    v.prompts.push_back({{icons.confirm}, tr(inRooms_ ? "prompt.warp" : "prompt.rooms")});
  else if (page_ == Page::Actions && !actions_.empty())
    v.prompts.push_back({{icons.confirm}, tr("prompt.run")});
  v.prompts.push_back(
      {{icons.back}, tr(page_ == Page::Warp && inRooms_ ? "prompt.zones" : "prompt.close")});
  return v;
}

} // namespace ps1::ui
