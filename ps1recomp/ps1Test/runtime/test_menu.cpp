// Tests for ps1Runtime -- the host menu toolkit (runtime/ui/menu.h) and the
// First Boot menu's logic (runtime/ui/first_boot.h).

#include <gtest/gtest.h>
#include <runtime/input/input.h>
#include <runtime/ui/first_boot.h>
#include <runtime/ui/menu.h>

using namespace ps1::ui;
using ps1::gpu::ScreenFilter;
using Page = FirstBootMenu::Page;

TEST(MenuText, WidthIsProportional) {
  EXPECT_EQ(textWidth(""), 0);
  EXPECT_EQ(textWidth("A"), 5);
  EXPECT_EQ(textWidth("i"), 1);
  EXPECT_EQ(textWidth("AA"), 11); // one pixel between letters
  EXPECT_LT(textWidth("ill"), textWidth("MMM"));
}

TEST(MenuText, DrawsLitPixelsAndAShadow) {
  Canvas c;
  c.clear({0, 0, 0});
  const int w = drawText(c, 10, 10, "I", kTextColor);
  EXPECT_EQ(w, 3);
  // Row 3 of 'I' is " # ": lit at x=11, its shadow at (12, 14).
  const Rgb lit = c.at(11, 13);
  EXPECT_EQ(lit.r, kTextColor.r);
  EXPECT_LT(c.at(12, 14).r, 40);
  EXPECT_EQ(c.at(10, 13).r, 0);
}

TEST(MenuText, WrapsAtSpaces) {
  const auto lines = wrapText("one two three four five six", textWidth("one two three"));
  ASSERT_GE(lines.size(), 2u);
  EXPECT_EQ(lines[0], "one two three");
  for (const auto &l : lines)
    EXPECT_LE(textWidth(l), textWidth("one two three"));
  EXPECT_EQ(wrapText("a\nb", 100).size(), 2u);
}

TEST(MenuText, EveryPrintableAsciiHasAGlyphOrIsSpace) {
  // The menus' own strings must never hit a missing glyph (it would draw as a
  // gap): every letter, digit and the punctuation they use.
  const std::string used =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.,:;!?'\"-+=*/()%<>_&";
  for (const char ch : used) {
    Canvas c;
    c.clear({0, 0, 0});
    drawText(c, 4, 4, std::string(1, ch), kTextColor);
    bool any = false;
    for (int y = 0; y < 20 && !any; ++y)
      for (int x = 0; x < 20 && !any; ++x)
        any = c.at(x, y).r > 100; // lit (any shade of the fill, not the shadow)
    EXPECT_TRUE(any) << "no glyph for '" << ch << "'";
  }
}

TEST(MenuActions, ConfirmFollowsTheLayout) {
  using namespace ps1::input;
  EXPECT_EQ(actionForButton(BTN_CROSS, true), Action::Confirm);
  EXPECT_EQ(actionForButton(BTN_CIRCLE, true), Action::Back);
  EXPECT_EQ(actionForButton(BTN_CROSS, false), Action::Back);
  EXPECT_EQ(actionForButton(BTN_CIRCLE, false), Action::Confirm);
  EXPECT_EQ(actionForButton(BTN_UP, true), Action::Up);
  EXPECT_EQ(actionForButton(BTN_L1, true), Action::PrevPage);
  EXPECT_EQ(actionForButton(BTN_R1, false), Action::NextPage);
  EXPECT_EQ(actionForButton(BTN_SQUARE, true), Action::None);
}

TEST(MenuCursor, SkipsDisabledAndWraps) {
  std::vector<Row> rows(3);
  rows[1].enabled = false;
  EXPECT_EQ(moveCursor(rows, -1, +1), 0);
  EXPECT_EQ(moveCursor(rows, -1, -1), 2);
  EXPECT_EQ(moveCursor(rows, 0, +1), 2);
  EXPECT_EQ(moveCursor(rows, 2, +1), 0);
  EXPECT_EQ(moveCursor({}, 0, +1), -1);
}

TEST(MenuIcons, DrawsAndMeasures) {
  ps1::gpu::Image img;
  img.w = 4;
  img.h = 2;
  img.rgba.assign(4 * 2 * 4, 0);
  for (int i = 0; i < 4; ++i) // top row opaque red
    img.rgba[i * 4 + 0] = 255, img.rgba[i * 4 + 3] = 255;
  IconAtlas a;
  a.addFamily("test", img, {{"face_bottom", {0, 0, 4, 2}}});
  EXPECT_TRUE(a.has("test", "face_bottom"));
  EXPECT_FALSE(a.has("test", "l1"));
  EXPECT_EQ(a.size("test", "face_bottom")[0], 4);
  Canvas c;
  c.clear({0, 0, 255});
  EXPECT_EQ(a.draw(c, 5, 5, "test", "face_bottom"), 4);
  EXPECT_EQ(c.at(5, 5).r, 255);
  EXPECT_EQ(c.at(5, 6).b, 255); // transparent row: untouched
  EXPECT_EQ(a.draw(c, 0, 0, "nope", "face_bottom"), 0);
}

TEST(MenuView, DrawsWithoutTouchingOutsideTheCanvas) {
  View v;
  v.title = "TEST";
  v.heading = "Heading";
  v.pageInfo = "1/2";
  v.body = {"Some body text that is long enough to wrap onto a second line of the window."};
  v.rows = {Row{}, Row{}};
  v.rows[0].label = "One";
  v.rows[1].kind = Row::Kind::Picker;
  v.rows[1].label = "Two";
  v.rows[1].value = "+0.5";
  v.cursor = 1;
  v.footnote = FirstBootMenu::kChestFootnote;
  v.prompts = {{{"face_bottom"}, "Select"}, {{"face_right"}, "Back"}};
  Canvas c;
  IconAtlas none;
  drawView(c, v, none, "playstation");
  EXPECT_EQ(c.rgb.size(), static_cast<size_t>(kCanvasW) * kCanvasH * 3);
}

namespace {
FirstBootMenu fresh() { return FirstBootMenu(FirstBootChoices{}); }
} // namespace

TEST(FirstBoot, FilterPageHasNothingPreselected) {
  auto m = fresh();
  m.handle(Action::Confirm); // display: full screen
  m.handle(Action::Confirm); // scaling: integer
  ASSERT_EQ(m.page(), Page::Filter);
  EXPECT_EQ(m.cursor(), -1);
  EXPECT_FALSE(m.live().filter.has_value());
  m.handle(Action::Confirm); // nothing under the cursor: stays
  EXPECT_EQ(m.page(), Page::Filter);
  for (const auto &r : m.view({}, nullptr, "").rows)
    EXPECT_FALSE(r.marked) << r.label;
}

TEST(FirstBoot, CursorPreviewsLiveAndBackRestores) {
  auto m = fresh();
  m.handle(Action::Down); // scaling? no: display page, onto Window
  EXPECT_EQ(m.live().windowMode, ps1::gpu::WindowMode::Fullscreen); // not previewed
  m.handle(Action::Up);
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Scaling);
  m.handle(Action::Down);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Fit);       // previewed
  EXPECT_EQ(m.chosen().scaling, ps1::gpu::Scaling::Integer); // not chosen
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Display);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Integer);
}

TEST(FirstBoot, CurvatureOnlyWithCrt) {
  auto m = fresh();
  m.handle(Action::Confirm);
  m.handle(Action::Confirm);
  const int without = m.pageCount();
  for (int i = 0; i < 4; ++i) // onto "CRT TV" (index 3)
    m.handle(Action::Down);
  EXPECT_EQ(m.live().filter, ScreenFilter::Crt);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.takeSaveRequest());
  EXPECT_EQ(m.chosen().filter, ScreenFilter::Crt);
  EXPECT_EQ(m.pageCount(), without + 1);
  EXPECT_EQ(m.page(), Page::Signal);
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Curvature);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.chosen().crtCurvature, 0.1f);
  m.handle(Action::Down);
  m.handle(Action::Confirm); // Continue
  EXPECT_EQ(m.page(), Page::Buttons);
}

TEST(FirstBoot, WalksToTheEndAndFinishes) {
  auto m = fresh();
  m.handle(Action::Confirm); // display
  m.handle(Action::Confirm); // scaling
  m.handle(Action::Down);    // filter: Sharp pixels
  m.handle(Action::Confirm);
  EXPECT_EQ(m.chosen().filter, ScreenFilter::None);
  m.handle(Action::Confirm); // signal: RGB (no curvature page)
  ASSERT_EQ(m.page(), Page::Buttons);
  EXPECT_EQ(m.cursor(), 0); // Modern preselected
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_FALSE(m.chosen().confirmModern);
  ASSERT_EQ(m.page(), Page::Chest);
  EXPECT_EQ(m.view({}, nullptr, "").footnote,
            "* A savegame using a Modern chest can't be exported to other versions of the game.");
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.chosen().chestModern);
  ASSERT_EQ(m.page(), Page::Calibration);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.live().brightness, 0.1f);
  m.handle(Action::Down);
  m.handle(Action::Left);
  EXPECT_FLOAT_EQ(m.chosen().gamma, 0.9f);
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Volume);
  m.handle(Action::Right);
  EXPECT_EQ(m.chosen().volumePercent, 60);
  EXPECT_TRUE(m.takeToneRequest());
  EXPECT_FALSE(m.takeToneRequest());
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Done);
  EXPECT_EQ(m.pageNumber(), m.pageCount());
  EXPECT_FALSE(m.finished());
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.finished());
}

TEST(FirstBoot, BackOnTheFirstPageStays) {
  auto m = fresh();
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Display);
  EXPECT_FALSE(m.finished());
}

TEST(FirstBoot, PromptsUseTheGivenIcons) {
  auto m = fresh();
  FirstBootIcons icons;
  icons.confirm = "face_bottom";
  icons.back = "face_right";
  icons.left = "dpad_left";
  icons.right = "dpad_right";
  const View first = m.view(icons, nullptr, "playstation");
  ASSERT_EQ(first.prompts.size(), 1u); // no Back on the first page
  EXPECT_EQ(first.prompts[0].icons[0], "face_bottom");
  m.handle(Action::Confirm);
  const View second = m.view(icons, nullptr, "playstation");
  ASSERT_EQ(second.prompts.size(), 2u);
  EXPECT_EQ(second.prompts[1].icons[0], "face_right");
}
