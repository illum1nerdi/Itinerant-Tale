#pragma once
// The Texture packs screen (ROADMAP "Texture and model replacement"):
// Settings > Video > Texture packs... One row for each pack folder found,
// numbered in priority order, each with an On / Off picker, then "Back".
// Packs higher in the list win when two replace the same texture.
//
// Controls (the Controls screen's look and footer): Up/Down move, Left/Right
// or Confirm switch the pack on or off, L2/R2 (PrevStill/NextStill) move the
// highlighted pack up or down the list, Back leaves. Every change applies at
// once: the host reads takeChanged() and list() after each action, sets the
// controller's packs (texrep::Controller::setPacks: live, a pack is indexed
// and its textures decoded on workers, the next draw uses it) and saves
// settings.toml. No SDL; unit-tested in test_texture_packs_menu.cpp.

#include "runtime/gpu/texture_pack_list.h"
#include "runtime/ui/first_boot.h"
#include "runtime/ui/menu.h"

#include <string>

namespace ps1::ui {

class TexturePacksMenu {
public:
  explicit TexturePacksMenu(gpu::texrep::PackList list) : list_(std::move(list)) {}

  void handle(Action a);
  const gpu::texrep::PackList &list() const { return list_; }
  /// True once after the list (an order or a switch) changed.
  bool takeChanged();
  bool finished() const { return finished_; }
  int cursor() const { return cursor_; }
  /// Rows: the packs, then Back.
  int rows() const { return static_cast<int>(list_.order.size()) + 1; }
  /// The text under the rows: what the last press did.
  const std::string &status() const { return status_; }

  View view(const FirstBootIcons &icons) const;

private:
  Row row(int index) const;

  gpu::texrep::PackList list_;
  int cursor_ = 0;
  bool finished_ = false, changed_ = false;
  std::string status_;
};

} // namespace ps1::ui
