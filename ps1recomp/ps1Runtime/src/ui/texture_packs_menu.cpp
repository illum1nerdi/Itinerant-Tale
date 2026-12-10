// ps1Runtime -- the Texture packs screen; see runtime/ui/texture_packs_menu.h.

#include "runtime/ui/texture_packs_menu.h"

#include "runtime/ui/strings.h"

#include <algorithm>

namespace ps1::ui {

bool TexturePacksMenu::takeChanged() {
  const bool c = changed_;
  changed_ = false;
  return c;
}

void TexturePacksMenu::handle(Action a) {
  if (finished_)
    return;
  const int n = static_cast<int>(list_.order.size());
  const bool onPack = cursor_ >= 0 && cursor_ < n;
  switch (a) {
  case Action::Up:
  case Action::Down: {
    std::vector<Row> rs;
    for (int i = 0; i < rows(); ++i)
      rs.push_back(row(i));
    cursor_ = moveCursor(rs, cursor_, a == Action::Up ? -1 : +1);
    status_.clear();
    return;
  }
  case Action::Left:
  case Action::Right:
    if (onPack && list_.isOn(list_.order[cursor_]) != (a == Action::Left)) {
      list_.toggle(cursor_);
      changed_ = true;
      status_.clear();
    }
    return;
  case Action::Confirm:
    if (!onPack) {
      finished_ = true;
    } else {
      list_.toggle(cursor_);
      changed_ = true;
      status_.clear();
    }
    return;
  case Action::PrevStill:
  case Action::NextStill:
    if (!onPack)
      return;
    if (const int to = list_.move(cursor_, a == Action::PrevStill ? -1 : +1); to >= 0) {
      cursor_ = to;
      changed_ = true;
      status_ = tr("texpacks.status.moved", {{"pack", list_.order[to]}, {"place", to + 1}});
    } else {
      status_ = tr(a == Action::PrevStill ? "texpacks.status.at_top" : "texpacks.status.at_bottom");
    }
    return;
  case Action::Back: finished_ = true; return;
  default: return;
  }
}

Row TexturePacksMenu::row(int index) const {
  Row r;
  if (index >= static_cast<int>(list_.order.size())) {
    r.kind = Row::Kind::Action;
    r.label = tr("texpacks.row.back");
    return r;
  }
  const std::string &name = list_.order[index];
  const bool on = list_.isOn(name);
  r.kind = Row::Kind::Picker;
  r.label = std::to_string(index + 1) + ". " + name;
  r.value = tr(on ? "common.on" : "common.off");
  r.canLeft = !on; // two values, `on` on the left: the arrow toward the other is lit
  r.canRight = on;
  return r;
}

View TexturePacksMenu::view(const FirstBootIcons &icons) const {
  View v;
  v.title = tr("texpacks.title");
  const int n = rows();
  for (int i = 0; i < n; ++i)
    v.rows.push_back(row(i));
  v.cursor = cursor_;
  if (!status_.empty())
    v.footnote = status_;
  else if (list_.order.empty())
    v.footnote = tr("texpacks.help.none");
  else
    v.footnote = tr(cursor_ >= n - 1 ? "texpacks.help.back" : "texpacks.help.row");
  constexpr int kRowsTop = 40, kLimit = 206 - 2 * kLineH - 2;
  const int visible = std::max(4, (kLimit - kRowsTop) / v.rowH);
  if (n > visible) {
    const int c = std::clamp(cursor_, 0, n - 1);
    v.maxRows = visible;
    v.firstRow = std::clamp(c - visible / 2, 0, n - visible);
  }
  const bool onPack = cursor_ < n - 1;
  if (onPack) {
    v.prompts.push_back({{icons.stillL, icons.stillR}, tr("texpacks.prompt.move")});
    v.prompts.push_back({{icons.left, icons.right}, tr("prompt.change")});
  }
  v.prompts.push_back({{icons.confirm}, tr(onPack ? "texpacks.prompt.toggle" : "prompt.select")});
  v.prompts.push_back({{icons.back}, tr("prompt.back")});
  return v;
}

} // namespace ps1::ui
