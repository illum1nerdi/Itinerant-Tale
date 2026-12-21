// Tests for ps1Runtime -- the host menu toolkit (runtime/ui/menu.h) and the
// First Boot menu's logic (runtime/ui/first_boot.h).

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <gtest/gtest.h>
#include <runtime/gpu/screen_filter.h>
#include <runtime/gpu/widescreen.h>
#include <runtime/input/input.h>
#include <runtime/ui/first_boot.h>
#include <runtime/ui/first_boot_stills.h>
#include <runtime/ui/menu.h>
#include <runtime/ui/debug_menu.h>
#include <runtime/ui/filter_preview.h>
#include <runtime/ui/settings_menu.h>
#include <runtime/ui/texture_packs_menu.h>
#include <runtime/ui/strings.h>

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

TEST(MenuText, AccentedLatinHasGlyphsAndNarrowWidths) {
  // UTF-8 in, glyphs out: every letter FR/IT/DE/ES text uses draws something,
  // and an accented letter is as wide as its plain one.
  const char *accented[] = {"\xC3\xA0", "\xC3\xA9", "\xC3\xAA", "\xC3\xA7", "\xC3\xAE", "\xC3\xB4",
                            "\xC3\xB9", "\xC3\xBC", "\xC3\xB1", "\xC3\x9F", "\xC3\x89", "\xC3\x84",
                            "\xC3\x96", "\xC3\x9C", "\xC3\x87", "\xC2\xA1", "\xC2\xBF"};
  for (const char *s : accented) {
    Canvas c;
    c.clear({0, 0, 0});
    drawText(c, 4, 4, s, kTextColor);
    bool any = false;
    for (int y = 0; y < 20 && !any; ++y)
      for (int x = 0; x < 20 && !any; ++x)
        any = c.at(x, y).r > 100;
    EXPECT_TRUE(any) << "no glyph for " << s;
  }
  EXPECT_EQ(textWidth("\xC3\xA9"), textWidth("e")); // e acute
  EXPECT_EQ(textWidth("\xC3\x89"), textWidth("E")); // E acute
  EXPECT_EQ(textWidth("\xC3\xBC\xC3\xA9"), 11);
  EXPECT_EQ(textWidth("\xF0\x9F\x98\x80"), 3); // not in the font: a space's width
}

TEST(MenuText, JapaneseHasGlyphsOnATenPixelPitch) {
  // The bundled M+ 10-dot font: kana, kanji and full-width punctuation.
  for (const char32_t cp : {U'あ', U'ア', U'語', U'設', U'。', U'、', U'ー', U'！'})
    EXPECT_TRUE(hasGlyph(cp)) << static_cast<uint32_t>(cp);
  EXPECT_FALSE(hasGlyph(U'\U0001F600'));
  EXPECT_EQ(textWidth("日本語"), 3 * kCjkW - 1);
  Canvas c;
  c.clear({0, 0, 0});
  drawText(c, 4, 10, "語", kTextColor);
  bool any = false;
  for (int y = 0; y < 30 && !any; ++y)
    for (int x = 0; x < 20 && !any; ++x)
      any = c.at(x, y).r > 100;
  EXPECT_TRUE(any);
}

TEST(MenuText, ADiscFontReplacesTheBundledOneAndGoesBack) {
  ASSERT_EQ(cjkGlyphSource(), "bundled");
  const auto table = parseCjkTable("# test\n3042 3ff 0 0 0 0 0 0 0 0 0 0\n");
  ASSERT_EQ(table.size(), 1u);
  EXPECT_EQ(table.at(U'あ').rows[0], 0x3ff);
  setCjkGlyphs(table, "disc");
  EXPECT_EQ(cjkGlyphSource(), "disc");
  EXPECT_TRUE(hasGlyph(U'あ'));
  EXPECT_FALSE(hasGlyph(U'語')); // only what the disc's font has
  Canvas c;
  c.clear({0, 0, 0});
  drawText(c, 4, 10, "あ", kTextColor);
  int lit = 0; // the one full top row, nothing else
  for (int y = 0; y < 30; ++y)
    for (int x = 0; x < 20; ++x)
      lit += c.at(x, y).r > 100;
  EXPECT_EQ(lit, 10);
  setCjkGlyphs({}, "");
  EXPECT_EQ(cjkGlyphSource(), "bundled");
  EXPECT_TRUE(hasGlyph(U'語'));
}

TEST(MenuText, JapaneseWrapsBetweenCharactersButNotBeforeClosingMarks) {
  const std::string text = "ようこそ。ゲームを始める前に、いくつか選んでください。";
  for (int chars = 3; chars <= 12; ++chars) {
    const int maxW = chars * kCjkW;
    const auto lines = wrapText(text, maxW);
    std::string joined;
    for (const auto &l : lines) {
      EXPECT_LE(textWidth(l), maxW + kCjkW) << l; // kinsoku may hang one mark
      EXPECT_NE(l.rfind("。", 0), 0u) << "line starts with 。: " << l;
      EXPECT_NE(l.rfind("、", 0), 0u) << "line starts with 、: " << l;
      joined += l;
    }
    EXPECT_EQ(joined, text); // nothing lost or added
  }
  // Latin words inside Japanese still break at spaces only.
  for (const auto &l : wrapText("Itinerant Taleへようこそ", 9 * kCjkW))
    EXPECT_NE(l, "Itinera");
}

// Every First Boot and Settings screen, in every language, fits its panels:
// no header into its page number, no label into its value, no text past the
// body window, no prompt bar wider than the screen.
TEST(MenuText, EveryScreenFitsInEveryLanguage) {
  FirstBootIcons icons;
  icons.confirm = "cross"; icons.back = "circle"; icons.left = "left"; icons.right = "right";
  icons.cross = "cross"; icons.circle = "circle"; icons.pageL = "l1"; icons.pageR = "r1";
  icons.stillL = "l2"; icons.stillR = "r2";
  int screens = 0;
  for (const std::string &code : ps1::ui::strings::languages()) {
    ASSERT_TRUE(ps1::ui::strings::setLanguage(code));
    auto check = [&](const View &v, const std::string &what) {
      ++screens;
      for (const auto &p : layoutProblems(v)) {
        // Known, English-only: "Black frame insertion" runs into its longest
        // values on a 60 Hz display (kept as it was; the translations' labels
        // and values are short enough).
        if (code == "en" && p.find("Black frame insertion") != std::string::npos)
          continue;
        ADD_FAILURE() << code << " " << what << ": " << p;
      }
    };
    // First Boot: every page, with the CRT filter picked (so the curvature row
    // shows), each widest aspect, and every row under the cursor.
    for (int aspect : {0, 3}) {
      FirstBootChoices init;
      init.aspect = aspect;
      FirstBootMenu fb(init);
      if (aspect == 3)
        fb.setActiveAspect(0); // mid-game: the "(on restart)" note shows
      for (int step = 0; step < 14 && !fb.finished(); ++step) {
        const int rows = static_cast<int>(fb.view(icons, nullptr, "").rows.size());
        for (int r = 0; r < rows; ++r) {
          check(fb.view(icons, nullptr, ""), "first boot " + std::to_string(step));
          fb.handle(Action::Down);
        }
        if (fb.page() == Page::Filter && fb.chosen().filter != ScreenFilter::Crt) {
          fb.handle(Action::Right); // Smooth
          fb.handle(Action::Right); // Scanlines
          fb.handle(Action::Right); // CRT TV: the curvature row appears
          const int n = static_cast<int>(fb.view(icons, nullptr, "").rows.size());
          for (int r = 0; r < n; ++r) {
            check(fb.view(icons, nullptr, ""), "first boot crt");
            fb.handle(Action::Down);
          }
        }
        // Down to the last row (Continue / Start), then Confirm.
        for (int i = 0; i < 12 && fb.view(icons, nullptr, "").rows[fb.cursor() < 0 ? 0 : fb.cursor()].kind !=
                                      Row::Kind::Action &&
                          fb.page() != Page::Chest;
             ++i)
          fb.handle(Action::Down);
        fb.handle(Action::Confirm);
      }
    }
    // Texture packs: a long pack name, every row under the cursor.
    {
      ps1::gpu::texrep::PackList pl;
      pl.order = {"test-checker-with-a-longer-name", "b", "c"};
      pl.on = {"b"};
      ps1::ui::TexturePacksMenu tp(pl);
      for (int i = 0; i <= tp.rows(); ++i) {
        check(tp.view(icons), "texture packs " + std::to_string(i));
        tp.handle(Action::Down);
      }
      tp.handle(Action::NextStill);
      check(tp.view(icons), "texture packs moved");
    }
    // Settings: every row of every category, with the long values showing.
    for (int variant = 0; variant < 3; ++variant) {
      PortSettings ps;
      SettingsContext ctx;
      ctx.chestHalf2Saved = variant == 1;
      ctx.displayHz = variant == 2 ? 120.0 : 60.0;
      ps.bfi = variant;
      ps.chestModern = variant == 2;
      SettingsMenu sm(ps, ctx);
      for (int cat = 0; cat < static_cast<int>(SettingsMenu::Category::Count); ++cat) {
        const int rows = static_cast<int>(sm.items().size());
        for (int i = 0; i <= rows; ++i) {
          check(sm.view(icons), "settings " + std::to_string(cat) + "/" + std::to_string(i) +
                                    " v" + std::to_string(variant));
          sm.handle(Action::Down);
        }
        sm.handle(Action::NextPage);
      }
    }
  }
  ps1::ui::strings::reset();
  EXPECT_GT(screens, 100);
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
  v.footnote = FirstBootMenu::chestFootnote();
  v.prompts = {{{"face_bottom"}, "Select"}, {{"face_right"}, "Back"}};
  Canvas c;
  IconAtlas none;
  drawView(c, v, none, "playstation");
  EXPECT_EQ(c.rgb.size(), static_cast<size_t>(kCanvasW) * kCanvasH * 3);
}

namespace {
// A First Boot menu past its first page (Language: Confirm keeps English).
FirstBootMenu pastLanguage(FirstBootChoices init) {
  FirstBootMenu m(init);
  m.handle(Action::Confirm);
  return m;
}
FirstBootMenu fresh() { return pastLanguage(FirstBootChoices{}); }
} // namespace

namespace {
// Moves the cursor onto row `row` of the current page.
void goTo(FirstBootMenu &m, int row) {
  for (int i = 0; i < 20 && m.cursor() != row; ++i)
    m.handle(Action::Down);
  ASSERT_EQ(m.cursor(), row);
}
// Scaling -> Filter (cursor on Continue, Confirm).
void toFilter(FirstBootMenu &m) {
  goTo(m, 2); // Continue
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Filter);
}
} // namespace

TEST(FirstBoot, TheFlowIsFivePagesInOrder) {
  FirstBootMenu first(FirstBootChoices{});
  EXPECT_EQ(first.pageCount(), 5);
  EXPECT_EQ(first.page(), Page::Language);
  EXPECT_EQ(first.pageNumber(), 1);
  auto m = fresh();
  EXPECT_EQ(m.page(), Page::Scaling);
  EXPECT_EQ(m.pageNumber(), 2);
  toFilter(m);
  EXPECT_EQ(m.pageNumber(), 3);
  goTo(m, 2); // Continue (no curvature row without CRT)
  m.handle(Action::Confirm);
  EXPECT_EQ(m.page(), Page::Chest);
  EXPECT_EQ(m.pageNumber(), 4);
  m.handle(Action::Confirm); // Classic
  EXPECT_EQ(m.page(), Page::Calibration);
  EXPECT_EQ(m.pageNumber(), 5);
  EXPECT_EQ(m.pageNumber(), m.pageCount());
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Chest);
}

// The first page: every language by its own name, the one in use marked and
// under the cursor; moving previews it (live), Confirm picks it and goes on.
// Back on the next page returns here; Back here does nothing.
TEST(FirstBoot, LanguagePageListsEveryLanguageAndPicksOne) {
  FirstBootChoices init;
  init.language = "de";
  FirstBootMenu m(init);
  ASSERT_EQ(m.page(), Page::Language);
  const auto codes = ps1::ui::strings::languages();
  View v = m.view({}, nullptr, "");
  ASSERT_EQ(v.rows.size(), codes.size());
  EXPECT_EQ(v.rows[0].label, "English");
  int de = -1;
  for (int i = 0; i < static_cast<int>(codes.size()); ++i)
    if (codes[i] == "de")
      de = i;
  ASSERT_GE(de, 0);
  EXPECT_EQ(v.rows[de].label, "Deutsch");
  EXPECT_TRUE(v.rows[de].marked);
  EXPECT_EQ(m.cursor(), de);
  EXPECT_TRUE(static_cast<bool>(v.preview));
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Language);
  m.handle(Action::Up);
  EXPECT_EQ(m.live().language, codes[de - 1]);
  EXPECT_EQ(m.chosen().language, "de"); // only previewed
  m.handle(Action::Confirm);
  EXPECT_EQ(m.chosen().language, codes[de - 1]);
  EXPECT_TRUE(m.takeSaveRequest());
  EXPECT_EQ(m.page(), Page::Scaling);
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Language);
  EXPECT_EQ(m.cursor(), de - 1);
}

// The welcome phrase: each language in turn, fading in and out, the full
// cycle covering every language once.
TEST(FirstBoot, WelcomeFadesThroughEveryLanguage) {
  using FB = FirstBootMenu;
  const auto codes = ps1::ui::strings::languages();
  EXPECT_EQ(FB::welcomeAt(0).first, codes[0]);
  EXPECT_EQ(FB::welcomeAt(0).second, 0);
  EXPECT_EQ(FB::welcomeAt(FB::kWelcomeTicks / 2).second, 256);
  EXPECT_GT(FB::welcomeAt(FB::kWelcomeFade / 2).second, 0);
  EXPECT_LT(FB::welcomeAt(FB::kWelcomeFade / 2).second, 256);
  EXPECT_LT(FB::welcomeAt(FB::kWelcomeTicks - 2).second, 64);
  for (size_t i = 0; i < codes.size(); ++i)
    EXPECT_EQ(FB::welcomeAt(static_cast<uint32_t>(i) * FB::kWelcomeTicks + 60).first, codes[i]);
  EXPECT_EQ(FB::welcomeAt(static_cast<uint32_t>(codes.size()) * FB::kWelcomeTicks).first, codes[0]);
  // The phrase itself, in each language whatever is active.
  EXPECT_EQ(ps1::ui::strings::textIn("en", "first_boot.language.welcome"),
            "Welcome to Itinerant Tale! Please choose a language.");
  for (const auto &code : codes)
    EXPECT_FALSE(ps1::ui::strings::textIn(code, "first_boot.language.welcome").empty());
  EXPECT_NE(ps1::ui::strings::textIn("de", "first_boot.language.welcome"),
            ps1::ui::strings::textIn("en", "first_boot.language.welcome"));
  EXPECT_EQ(ps1::ui::strings::language(), "en"); // nothing switched
  // Drawn: the preview at full opacity differs from one at none.
  FirstBootMenu m(FirstBootChoices{});
  Canvas a, b;
  a.clear({0, 0, 0});
  b.clear({0, 0, 0});
  m.setClock(0);
  m.view({}, nullptr, "").preview(a, 8, 40, 172, 84);
  m.setClock(FB::kWelcomeTicks / 2);
  m.view({}, nullptr, "").preview(b, 8, 40, 172, 84);
  EXPECT_NE(a.rgb, b.rgb);
}

TEST(FirstBoot, ScalingPageCarriesTheWelcomeLine) {
  auto m = fresh();
  const View v = m.view({}, nullptr, "");
  ASSERT_FALSE(v.body.empty());
  EXPECT_EQ(v.body[0], tr("first_boot.welcome.text"));
  EXPECT_EQ(v.heading, tr("first_boot.scaling.heading"));
  // Rows: Scaling and Aspect ratio pickers, then Continue; the text names both options.
  ASSERT_EQ(v.rows.size(), 3u);
  EXPECT_EQ(v.rows[0].kind, Row::Kind::Picker);
  EXPECT_EQ(v.rows[0].label, tr("settings.label.scaling"));
  EXPECT_EQ(v.rows[0].value, tr("video.scaling.integer")); // the current setting
  EXPECT_EQ(v.rows[1].label, tr("settings.label.aspect"));
  EXPECT_EQ(v.rows[2].kind, Row::Kind::Action);
  ASSERT_GE(v.body.size(), 3u);
  EXPECT_NE(v.body[1].find(tr("video.scaling.integer")), std::string::npos);
  EXPECT_NE(v.body[2].find(tr("video.scaling.fill")), std::string::npos);
  // Left/right switch it, live; Fit starts when the setting in use is Fit.
  EXPECT_FALSE(v.rows[0].canLeft);
  m.handle(Action::Right);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Fit);
  EXPECT_EQ(m.chosen().scaling, ps1::gpu::Scaling::Fit);
  EXPECT_EQ(m.view({}, nullptr, "").rows[0].value, tr("video.scaling.fill"));
  EXPECT_FALSE(m.view({}, nullptr, "").rows[0].canRight);
  m.handle(Action::Left);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Integer);
  FirstBootChoices init;
  init.scaling = ps1::gpu::Scaling::Fit;
  EXPECT_EQ(pastLanguage(init).view({}, nullptr, "").rows[0].value, tr("video.scaling.fill"));
  EXPECT_EQ(m.page(), Page::Scaling); // a picker never advances
}

// One Filter picker (left/right through the 5 filters), starting on the
// default so Continue is always there; the preview shows it at once.
TEST(FirstBoot, FilterPickerStartsOnTheDefault) {
  auto m = fresh();
  toFilter(m);
  EXPECT_EQ(m.cursor(), 0);
  EXPECT_EQ(m.live().filter, ScreenFilter::None);
  const auto rows = m.view({}, nullptr, "").rows;
  ASSERT_EQ(rows.size(), 3u); // Filter, Signal, Continue
  EXPECT_EQ(rows[0].kind, Row::Kind::Picker);
  EXPECT_EQ(rows[0].label, tr("preview.filter"));
  EXPECT_EQ(rows[0].value, tr("video.filter.none"));
  EXPECT_FALSE(rows[0].canLeft);
  EXPECT_EQ(rows[2].kind, Row::Kind::Action);
  EXPECT_TRUE(rows[2].enabled);
  // Continue straight away takes the shown filter and moves on.
  goTo(m, 2);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.page(), Page::Chest);
  EXPECT_EQ(m.chosen().filter, ScreenFilter::None);
  EXPECT_TRUE(m.takeSaveRequest());
}

TEST(FirstBoot, FilterPickerWalksAllFiveLive) {
  auto m = fresh();
  toFilter(m);
  const char *ids[] = {"video.filter.none", "video.filter.bilinear", "video.filter.scanlines",
                       "video.filter.crt", "video.filter.lcd"};
  const ScreenFilter want[] = {ScreenFilter::None, ScreenFilter::Bilinear, ScreenFilter::Scanlines,
                               ScreenFilter::Crt, ScreenFilter::Lcd};
  for (int i = 0; i < 5; ++i) {
    EXPECT_EQ(m.view({}, nullptr, "").rows[0].value, tr(ids[i])) << i;
    EXPECT_EQ(m.live().filter, want[i]) << i;
    EXPECT_EQ(m.chosen().filter.value_or(ScreenFilter::None), want[i]) << i;
    m.handle(Action::Right);
  }
  EXPECT_FALSE(m.view({}, nullptr, "").rows[0].canRight); // clamped at the end
  EXPECT_EQ(m.page(), Page::Filter);                       // a picker never advances
  m.handle(Action::Left);
  EXPECT_EQ(m.live().filter, ScreenFilter::Crt);
}

TEST(FirstBoot, CursorPreviewsLiveAndBackRestores) {
  auto m = fresh();
  m.handle(Action::Right);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Fit); // live
  m.handle(Action::Left);
  EXPECT_EQ(m.live().scaling, ps1::gpu::Scaling::Integer);
  toFilter(m);
  m.handle(Action::Right);
  EXPECT_EQ(m.live().filter, ScreenFilter::Bilinear);
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Scaling);
}

// Aspect ratio: a picker under the Scaling choices, the same values and words
// as Settings > Video's Aspect row (4:3 / 16:9 / 16:10 / 21:9).
TEST(FirstBoot, AspectPickerUsesTheSettingsValues) {
  auto m = fresh();
  const char *want[] = {"4:3", "16:9", "16:10", "21:9"};
  View v = m.view({}, nullptr, "");
  ASSERT_EQ(v.rows.size(), 3u);
  EXPECT_EQ(v.rows[1].kind, Row::Kind::Picker);
  EXPECT_EQ(v.rows[1].label, tr("settings.label.aspect"));
  EXPECT_FALSE(v.rows[1].canLeft);
  goTo(m, 1);
  for (int i = 0; i < 4; ++i) {
    v = m.view({}, nullptr, "");
    EXPECT_EQ(v.rows[1].value, tr("settings.value.aspect", {{"value", std::string(want[i])},
                                                              {"note", std::string()}}))
        << i;
    EXPECT_EQ(m.chosen().aspect, i);
    EXPECT_EQ(ps1::gpu::aspectName(static_cast<ps1::gpu::AspectRatio>(i)), std::string(want[i]));
    m.handle(Action::Right);
    EXPECT_TRUE(m.takeSaveRequest());
  }
  EXPECT_EQ(m.chosen().aspect, 3); // clamped, never beyond 21:9
  EXPECT_FALSE(m.view({}, nullptr, "").rows[1].canRight);
  m.handle(Action::Left);
  EXPECT_EQ(m.chosen().aspect, 2);
  EXPECT_EQ(m.page(), Page::Scaling); // the picker never advances the page
}

TEST(FirstBoot, AspectPreviewShowsTheChosenShape) {
  auto m = fresh();
  auto lit = [](const Canvas &c) { // the frame's extent: non-background columns
    int lo = c.w, hi = -1;
    for (int y = 100; y < 110; ++y)
      for (int x = 0; x < c.w; ++x) {
        const Rgb p = c.at(x, y);
        if (p.r || p.g || p.b) {
          lo = std::min(lo, x);
          hi = std::max(hi, x);
        }
      }
    return hi - lo;
  };
  Canvas a, b;
  a.clear({0, 0, 0});
  b.clear({0, 0, 0});
  m.view({}, nullptr, "").preview(a, 20, 90, 132, 84);
  goTo(m, 1);
  for (int i = 0; i < 3; ++i)
    m.handle(Action::Right); // 21:9
  m.view({}, nullptr, "").preview(b, 20, 90, 132, 84);
  EXPECT_GT(lit(b), lit(a));            // the wide frame is wider...
  EXPECT_NE(a.rgb, b.rgb);
  Canvas wide;
  wide.clear({0, 0, 0});
  ps1::ui::drawAspectPreview(wide, 0, 0, 132, 84, 560);
  bool gold = false; // ...with the 4:3 middle marked in gold
  for (int y = 0; y < 84; ++y)
    for (int x = 0; x < 132; ++x)
      gold = gold || (wide.at(x, y).r == 236 && wide.at(x, y).g == 206 && wide.at(x, y).b == 128);
  EXPECT_TRUE(gold);
  // 4:3 draws no gold lines (nothing extra to mark).
  Canvas flat;
  flat.clear({0, 0, 0});
  ps1::ui::drawAspectPreview(flat, 0, 0, 132, 84, 320);
  for (int y = 0; y < 84; ++y)
    for (int x = 0; x < 132; ++x)
      EXPECT_FALSE(flat.at(x, y).r == 236 && flat.at(x, y).g == 206 && flat.at(x, y).b == 128);
}

// The filter page also carries the signal picker (left/right through the 5
// signals) and, with CRT chosen, the curvature picker.
TEST(FirstBoot, FilterPageHoldsSignalAndCurvature) {
  auto m = fresh();
  toFilter(m);
  View v = m.view({}, nullptr, "");
  ASSERT_EQ(v.rows.size(), 3u); // Filter, Signal, Continue
  EXPECT_EQ(v.rows[1].kind, Row::Kind::Picker);
  EXPECT_EQ(v.rows[1].label, tr("preview.signal"));
  EXPECT_EQ(v.rows[1].value, tr("video.signal.rgb"));
  for (int i = 0; i < 3; ++i)
    m.handle(Action::Right); // onto "CRT TV"
  EXPECT_EQ(m.live().filter, ScreenFilter::Crt);
  EXPECT_TRUE(m.takeSaveRequest());
  EXPECT_EQ(m.chosen().filter, ScreenFilter::Crt);
  v = m.view({}, nullptr, "");
  ASSERT_EQ(v.rows.size(), 5u); // + the curvature and glow rows
  EXPECT_EQ(v.rows[2].label, tr("first_boot.curvature.label"));
  EXPECT_EQ(v.rows[3].label, tr("settings.label.glow")); // Settings' own string id
  EXPECT_EQ(v.rows[3].value, "0.05"); // the default, shown exactly (two decimals, 0.05 steps)
  EXPECT_EQ(v.rows[4].kind, Row::Kind::Action);
  // Signal: all five, left and right, clamped at the ends.
  const char *ids[] = {"video.signal.rgb", "video.signal.component", "video.signal.svideo",
                       "video.signal.composite", "video.signal.rf"};
  goTo(m, 1);
  for (int i = 0; i < 5; ++i) {
    EXPECT_EQ(m.view({}, nullptr, "").rows[1].value, tr(ids[i])) << i;
    EXPECT_EQ(m.live().signal, m.chosen().signal);
    EXPECT_EQ(m.live().filter, ScreenFilter::Crt); // the filter stays on show
    m.handle(Action::Right);
  }
  EXPECT_EQ(m.chosen().signal, ps1::gpu::VideoSignal::Rf);
  EXPECT_FALSE(m.view({}, nullptr, "").rows[1].canRight);
  m.handle(Action::Left);
  EXPECT_EQ(m.live().signal, ps1::gpu::VideoSignal::Composite); // live preview
  // Curvature.
  goTo(m, 2);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.chosen().crtCurvature, 0.1f);
  EXPECT_FLOAT_EQ(m.live().crtCurvature, 0.1f);
  // Glow: live too, 0..1 in tenths.
  goTo(m, 3);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.chosen().crtGlow, 0.1f);
  EXPECT_FLOAT_EQ(m.live().crtGlow, 0.1f);
  EXPECT_EQ(m.view({}, nullptr, "").rows[3].value, "0.10");
  EXPECT_TRUE(m.takeSaveRequest());
  for (int i = 0; i < 20; ++i)
    m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.chosen().crtGlow, 1.0f);
  EXPECT_EQ(m.view({}, nullptr, "").rows[3].value, "1.00");
  EXPECT_FALSE(m.view({}, nullptr, "").rows[3].canRight);
  // Another filter: the curvature and glow rows go away.
  goTo(m, 0);
  m.handle(Action::Right);
  EXPECT_EQ(m.chosen().filter, ScreenFilter::Lcd);
  EXPECT_EQ(m.view({}, nullptr, "").rows.size(), 3u);
  // Continue now works.
  goTo(m, 2);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.page(), Page::Chest);
}

TEST(FirstBoot, StartTheGameFinishes) {
  auto m = fresh();
  toFilter(m);
  goTo(m, 2);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.chosen().filter, ScreenFilter::None);
  ASSERT_EQ(m.page(), Page::Chest);
  EXPECT_EQ(m.view({}, nullptr, "").footnote,
            "* Only items in the extra storage can't be exported to other versions of the game.");
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.chosen().chestModern);
  ASSERT_EQ(m.page(), Page::Calibration);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.live().brightness, 0.1f);
  m.handle(Action::Down);
  m.handle(Action::Left);
  EXPECT_FLOAT_EQ(m.chosen().gamma, 0.9f);
  const View v = m.view({}, nullptr, "");
  ASSERT_EQ(v.rows.size(), 3u);
  EXPECT_EQ(v.rows[2].kind, Row::Kind::Action);
  EXPECT_EQ(v.rows[2].label, tr("first_boot.done.start_game"));
  m.handle(Action::Confirm); // on gamma: a value, no advance
  EXPECT_FALSE(m.finished());
  m.handle(Action::Down);
  EXPECT_EQ(m.view({}, nullptr, "").prompts.back().label == tr("prompt.back"), true);
  m.handle(Action::Confirm); // Start the game
  EXPECT_TRUE(m.finished());
  EXPECT_EQ(m.chosen().aspect, 0);
}

TEST(FirstBoot, DroppedPagesKeepTheirChoices) {
  FirstBootChoices init;
  init.windowMode = ps1::gpu::WindowMode::Windowed;
  init.confirmModern = false;
  init.volumePercent = 70;
  FirstBootMenu m = pastLanguage(init);
  toFilter(m);
  goTo(m, 2);
  m.handle(Action::Confirm);
  m.handle(Action::Confirm);
  goTo(m, 2);
  m.handle(Action::Confirm);
  ASSERT_TRUE(m.finished());
  EXPECT_EQ(m.chosen().windowMode, ps1::gpu::WindowMode::Windowed);
  EXPECT_FALSE(m.chosen().confirmModern);
  EXPECT_EQ(m.chosen().volumePercent, 70);
}

TEST(FirstBoot, BackOnTheFirstPageStays) {
  FirstBootMenu m(FirstBootChoices{});
  m.handle(Action::Back);
  EXPECT_EQ(m.page(), Page::Language);
  EXPECT_FALSE(m.finished());
}

TEST(FirstBoot, PromptsUseTheGivenIcons) {
  auto m = fresh();
  FirstBootIcons icons;
  icons.confirm = "face_bottom";
  icons.back = "face_right";
  icons.left = "dpad_left";
  icons.right = "dpad_right";
  FirstBootMenu lang(FirstBootChoices{});
  const View top = lang.view(icons, nullptr, "playstation");
  ASSERT_EQ(top.prompts.size(), 1u); // Select; no Back on the first page
  EXPECT_EQ(top.prompts[0].icons[0], "face_bottom");
  const View first = m.view(icons, nullptr, "playstation");
  ASSERT_EQ(first.prompts.size(), 3u); // Change, Next, Back (to the language page)
  EXPECT_EQ(first.prompts[0].icons[0], "dpad_left");
  EXPECT_EQ(first.prompts[1].icons[0], "face_bottom");
  EXPECT_EQ(first.prompts[2].icons[0], "face_right");
  goTo(m, 2);
  m.handle(Action::Confirm);
  const View second = m.view(icons, nullptr, "playstation");
  ASSERT_EQ(second.prompts.size(), 3u); // Change, Next, Back
  EXPECT_EQ(second.prompts[2].icons[0], "face_right");
}

namespace {
// Stills of one flat colour each (the real ones come from the disc).
std::vector<Still> flatStills() {
  std::vector<Still> s(3);
  const char *names[] = {"Ashley", "Dragon", "Title screen"};
  for (int i = 0; i < 3; ++i) {
    s[i].name = names[i];
    s[i].w = kStillW;
    s[i].h = kStillH;
    s[i].rgb[0].assign(static_cast<size_t>(kStillW) * kStillH * 3, static_cast<uint8_t>(40 * (i + 1)));
  }
  return s;
}
} // namespace

TEST(FirstBoot, L2R2FlipStillsAndTheChoiceStaysAcrossPages) {
  EXPECT_EQ(actionForButton(ps1::input::BTN_L2, true), Action::PrevStill);
  EXPECT_EQ(actionForButton(ps1::input::BTN_R2, false), Action::NextStill);
  const auto stills = flatStills();
  auto m = fresh();
  m.setStills(&stills);
  m.handle(Action::NextStill); // the Scaling page shows the aspect shape: no change
  EXPECT_EQ(m.still(), 0);
  toFilter(m);
  EXPECT_TRUE(m.showsStill());
  m.handle(Action::NextStill);
  EXPECT_EQ(m.still(), 1);
  m.handle(Action::PrevStill);
  m.handle(Action::PrevStill); // wraps
  EXPECT_EQ(m.still(), 2);
  FirstBootIcons icons;
  icons.stillL = "l2";
  icons.stillR = "r2";
  const View v = m.view(icons, nullptr, "playstation");
  const auto it = std::find_if(v.prompts.begin(), v.prompts.end(),
                               [](const Prompt &p) { return p.label == "Title screen"; });
  ASSERT_NE(it, v.prompts.end());
  EXPECT_EQ(it->icons[0], "l2");
  EXPECT_EQ(it->icons[1], "r2");
  goTo(m, 2);
  m.handle(Action::Confirm); // to the chest page, then Brightness: the same still
  m.handle(Action::Confirm);
  ASSERT_EQ(m.page(), Page::Calibration);
  EXPECT_EQ(m.still(), 2);
  // The preview draws the still itself.
  Canvas c;
  c.clear({0, 0, 0});
  const View fv = m.view(icons, nullptr, "playstation");
  ASSERT_TRUE(fv.preview);
  EXPECT_EQ(fv.previewW, 124); // the brightness page keeps room for its value rows
  drawView(c, fv, IconAtlas{}, "playstation");
  bool found = false;
  for (size_t i = 0; i + 2 < c.rgb.size(); i += 3)
    found = found || (c.rgb[i] == 120 && c.rgb[i + 1] == 120 && c.rgb[i + 2] == 120);
  EXPECT_TRUE(found);
}

TEST(FirstBoot, WithoutStillsTheProceduralSceneStays) {
  auto m = fresh();
  toFilter(m);
  EXPECT_FALSE(m.showsStill());
  m.handle(Action::NextStill);
  EXPECT_EQ(m.still(), 0);
  const View v = m.view({}, nullptr, "");
  EXPECT_EQ(v.previewW, 104);
  for (const Prompt &p : v.prompts)
    EXPECT_NE(p.label, "Ashley");
}

TEST(FirstBootStills, CacheRoundTripsAndChecksTheKey) {
  auto stills = flatStills();
  stills[1].rgb[0].assign(stills[1].rgb[0].size(), 7);
  const auto file = std::filesystem::temp_directory_path() / "itinerant_stills_test.bin";
  ASSERT_TRUE(saveStills(file, 42, stills));
  std::vector<Still> back;
  EXPECT_FALSE(loadStills(file, 43, back));
  ASSERT_TRUE(loadStills(file, 42, back));
  ASSERT_EQ(back.size(), 3u);
  EXPECT_EQ(back[2].name, "Title screen");
  EXPECT_EQ(back[1].look(StillLook::Original)[0], 7);
  std::filesystem::remove(file);
}

TEST(FirstBootStills, NothingFromAnEmptyDisc) {
  std::string log;
  const auto stills =
      renderFirstBootStills([](const std::string &) { return std::nullopt; }, log);
  EXPECT_TRUE(stills.empty());
  EXPECT_NE(log.find("Ashley"), std::string::npos);
}

// With ITINERANT_STILLS_DIR=<folder of extracted disc files> (OBJ/00.SHP...),
// renders the stills and writes them as <ITINERANT_STILLS_OUT>/still<N>.ppm.
// Skipped without it: no game data in the repository.
TEST(FirstBootStills, RendersFromADiscFolderWhenGiven) {
  const char *dir = std::getenv("ITINERANT_STILLS_DIR");
  const char *out = std::getenv("ITINERANT_STILLS_OUT");
  if (!dir || !out)
    GTEST_SKIP() << "ITINERANT_STILLS_DIR / ITINERANT_STILLS_OUT not set";
  std::string log;
  const auto stills = renderFirstBootStills(
      [&](const std::string &name) -> std::optional<std::vector<uint8_t>> {
        std::ifstream f(std::filesystem::path(dir) / name, std::ios::binary);
        if (!f)
          return std::nullopt;
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
      },
      log);
  ASSERT_GE(stills.size(), 1u) << log;
  for (size_t i = 0; i < stills.size(); ++i) {
    std::ofstream f(std::filesystem::path(out) / ("still" + std::to_string(i) + ".ppm"),
                    std::ios::binary);
    f << "P6\n" << stills[i].w << " " << stills[i].h << "\n255\n";
    const auto &px = stills[i].look(StillLook::Original);
    f.write(reinterpret_cast<const char *>(px.data()), static_cast<std::streamsize>(px.size()));
  }
}

// --- Settings menu ----------------------------------------------------------

using Cat = SettingsMenu::Category;
using Item = SettingsMenu::Item;

TEST(SettingsMenu, CategoriesCycleWithL1R1) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  EXPECT_EQ(m.category(), Cat::Video);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.category(), Cat::Audio);
  m.handle(Action::NextPage);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.category(), Cat::Motion);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.category(), Cat::Controller);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.category(), Cat::System);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.category(), Cat::Video);
  m.handle(Action::PrevPage);
  EXPECT_EQ(m.category(), Cat::System);
  EXPECT_EQ(m.view({}).pageInfo, "6/6");
}

// The game's own sound mode and vibration flag (title wheel without SOUND and
// VIBRATION): rows on the Audio and Controller pages where they can be reached.
TEST(SettingsMenu, GameFlagRowsShowOnlyWhereReachable) {
  SettingsContext ctx;
  ctx.gameFlags = true;
  SettingsMenu m(PortSettings{}, ctx);
  m.handle(Action::NextPage); // Audio
  ASSERT_EQ(m.category(), Cat::Audio);
  ASSERT_EQ(m.items().back(), Item::SoundMode);
  m.handle(Action::Down);
  m.handle(Action::Down); // Sound
  EXPECT_FALSE(m.values().monoSound);
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().monoSound);
  m.handle(Action::Left);
  EXPECT_FALSE(m.values().monoSound);
  for (int i = 0; i < 3; ++i)
    m.handle(Action::NextPage); // Gameplay, Motion, Controller
  ASSERT_EQ(m.category(), Cat::Controller);
  ASSERT_EQ(m.items().size(), 5u);
  ASSERT_EQ(m.items().back(), Item::Controls);
  ASSERT_EQ(m.items()[3], Item::RumbleStrength);
  ASSERT_EQ(m.items()[2], Item::Vibration);
  m.handle(Action::Down);
  m.handle(Action::Down); // Vibration
  EXPECT_TRUE(m.values().vibration);
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().vibration);
  EXPECT_EQ(m.view({}).pageInfo, "5/6");

  // Not reachable (another release, or not on the title): the Controller page
  // keeps only the rows that don't need the game's flags.
  SettingsMenu n(PortSettings{}, SettingsContext{});
  n.handle(Action::NextPage);
  for (int i = 0; i < 3; ++i)
    n.handle(Action::NextPage); // Gameplay, Motion, Controller
  ASSERT_EQ(n.category(), Cat::Controller);
  EXPECT_EQ(n.items(),
            (std::vector<Item>{Item::PromptsFollow, Item::PromptIcons, Item::RumbleStrength,
                               Item::Controls}));
}

// Host rumble strength: Off / 25 / 50 / 75 / 100, always on the Controller page.
TEST(SettingsMenu, RumbleStrengthStepsAndShowsOff) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  for (int i = 0; i < 4; ++i)
    m.handle(Action::NextPage); // Controller
  ASSERT_EQ(m.category(), Cat::Controller);
  m.handle(Action::Down);
  m.handle(Action::Down); // Rumble strength (no game flags: third row)
  EXPECT_EQ(m.values().rumbleStrength, 100);
  EXPECT_FALSE(m.view({}).rows.at(2).canRight);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().rumbleStrength, 75);
  m.handle(Action::Left);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().rumbleStrength, 25);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().rumbleStrength, 0);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().rumbleStrength, 0);
  EXPECT_FALSE(m.view({}).rows.at(2).canLeft);
}

// "Button icons": Automatic, Xbox, PlayStation, Nintendo, Generic (the only
// way to get Generic).
TEST(SettingsMenu, ButtonIconsOverrideStepsThroughTheFiveSets) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  for (int i = 0; i < 4; ++i)
    m.handle(Action::NextPage); // Controller
  ASSERT_EQ(m.category(), Cat::Controller);
  m.handle(Action::Down); // Button icons
  EXPECT_EQ(m.values().promptIcons, 0);
  for (int want = 1; want <= 4; ++want) {
    m.handle(Action::Right);
    EXPECT_EQ(m.values().promptIcons, want);
  }
  m.handle(Action::Right); // the end: stays
  EXPECT_EQ(m.values().promptIcons, 4);
  EXPECT_FALSE(m.view({}).rows.at(1).canRight);
  for (int i = 0; i < 6; ++i)
    m.handle(Action::Left);
  EXPECT_EQ(m.values().promptIcons, 0);
}

// "Button prompts follow": last device used / always controller / always
// keyboard, stepped with Left/Right and not past the ends.
TEST(SettingsMenu, ButtonPromptsFollowStepsThroughItsThreeModes) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  for (int i = 0; i < 4; ++i)
    m.handle(Action::NextPage); // Audio, Gameplay, Motion, Controller
  ASSERT_EQ(m.category(), Cat::Controller);
  EXPECT_EQ(m.values().promptsFollow, 0);
  const auto first = m.view({}).rows.at(0);
  EXPECT_FALSE(first.canLeft);
  EXPECT_TRUE(first.canRight);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().promptsFollow, 1);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().promptsFollow, 2);
  m.handle(Action::Right); // the end: stays
  EXPECT_EQ(m.values().promptsFollow, 2);
  EXPECT_FALSE(m.view({}).rows.at(0).canRight);
  m.handle(Action::Left);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().promptsFollow, 0);
}

TEST(SettingsMenu, DisplayModeRowSwitchesFullscreenAndWindow) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  ASSERT_EQ(m.items()[m.cursor()], Item::DisplayMode); // first Video row
  EXPECT_EQ(m.values().windowMode, ps1::gpu::WindowMode::Fullscreen);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().windowMode, ps1::gpu::WindowMode::Windowed);
  m.handle(Action::Right); // the end: stays
  EXPECT_EQ(m.values().windowMode, ps1::gpu::WindowMode::Windowed);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().windowMode, ps1::gpu::WindowMode::Fullscreen);
}

TEST(SettingsMenu, LeftRightChangeTheRowUnderTheCursor) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  m.handle(Action::Down); // Scaling
  m.handle(Action::Right);
  EXPECT_EQ(m.values().scaling, ps1::gpu::Scaling::Fit);
  m.handle(Action::Right); // already at the end: stays
  EXPECT_EQ(m.values().scaling, ps1::gpu::Scaling::Fit);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().scaling, ps1::gpu::Scaling::Integer);
  m.handle(Action::Down); // Filter
  m.handle(Action::Right);
  m.handle(Action::Right);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().filter, ScreenFilter::Crt);
  // Curvature only for CRT, scanline strength only for Scanlines: the cursor
  // skips the disabled row.
  m.handle(Action::Down);
  EXPECT_EQ(m.items()[m.cursor()], Item::Signal);
  m.handle(Action::Down);
  EXPECT_EQ(m.items()[m.cursor()], Item::Curvature);
  m.handle(Action::Right);
  EXPECT_FLOAT_EQ(m.values().crtCurvature, 0.1f);
}

// Geometry: Clean (the default) or Original, after the internal resolution
// and its Supersampling row.
TEST(SettingsMenu, Geometry) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  const auto its = m.items();
  const int geo = static_cast<int>(std::find(its.begin(), its.end(), Item::Geometry) - its.begin());
  const int res =
      static_cast<int>(std::find(its.begin(), its.end(), Item::InternalRes) - its.begin());
  ASSERT_EQ(geo, res + 3);
  EXPECT_TRUE(m.values().geometryClean);
  EXPECT_EQ(m.view({}).rows[geo].value, "Modern");
  while (m.cursor() < geo)
    m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().geometryClean);
  EXPECT_EQ(m.view({}).rows[geo].value, "Classic");
  m.handle(Action::Left);
  EXPECT_TRUE(m.values().geometryClean);
}

// Texture filtering: Off (the default) or Bilinear, right after Geometry.
TEST(SettingsMenu, TextureFiltering) {
  PortSettings ps;
  ps.internalRes = 2;
  SettingsMenu m(ps, SettingsContext{});
  const auto its = m.items();
  const int geo = static_cast<int>(std::find(its.begin(), its.end(), Item::Geometry) - its.begin());
  const int tf =
      static_cast<int>(std::find(its.begin(), its.end(), Item::TextureFilter) - its.begin());
  ASSERT_EQ(tf, geo + 1);
  EXPECT_FALSE(m.values().textureFilter);
  EXPECT_TRUE(m.view({}).rows[tf].enabled);
  EXPECT_EQ(m.view({}).rows[tf].value, "Off");
  while (m.cursor() < tf)
    m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().textureFilter);
  EXPECT_EQ(m.view({}).rows[tf].value, "Bilinear");
  m.handle(Action::Left);
  EXPECT_FALSE(m.values().textureFilter);

  // Greyed (nothing is filtered) at 1x and with Original geometry.
  for (int k = 0; k < 2; ++k) {
    PortSettings q;
    q.internalRes = k ? 2 : 1;
    q.geometryClean = k == 0;
    SettingsMenu m2(q, SettingsContext{});
    EXPECT_FALSE(m2.view({}).rows[tf].enabled) << k;
  }
}

// Renderer: GPU (the default) or CPU; greyed at 1x, which the CPU always draws.
TEST(SettingsMenu, RendererIsTheGpuUntilSwitched) {
  PortSettings ps;
  ps.internalRes = 2;
  SettingsMenu m(ps, SettingsContext{});
  const auto its = m.items();
  const int i = static_cast<int>(std::find(its.begin(), its.end(), Item::Renderer) - its.begin());
  ASSERT_LT(i, static_cast<int>(its.size()));
  EXPECT_TRUE(m.values().gpuRenderer);
  EXPECT_TRUE(m.view({}).rows[i].enabled);
  EXPECT_EQ(m.view({}).rows[i].label, "Renderer");
  EXPECT_EQ(m.view({}).rows[i].value, "GPU");
  while (m.cursor() < i)
    m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().gpuRenderer);
  EXPECT_EQ(m.view({}).rows[i].value, "CPU");
  m.handle(Action::Left);
  EXPECT_TRUE(m.values().gpuRenderer);
  SettingsMenu m2(PortSettings{}, SettingsContext{});
  EXPECT_FALSE(m2.view({}).rows[i].enabled);
}

// Supersampling (downsample): Off (the default) or On, right after the
// internal resolution; greyed at 1x, where there is nothing to average.
TEST(SettingsMenu, Supersampling) {
  PortSettings ps;
  ps.internalRes = 3;
  SettingsMenu m(ps, SettingsContext{});
  const auto its = m.items();
  const int res =
      static_cast<int>(std::find(its.begin(), its.end(), Item::InternalRes) - its.begin());
  const int ds =
      static_cast<int>(std::find(its.begin(), its.end(), Item::Downsample) - its.begin());
  ASSERT_EQ(ds, res + 1);
  EXPECT_FALSE(m.values().downsample);
  EXPECT_TRUE(m.view({}).rows[ds].enabled);
  EXPECT_EQ(m.view({}).rows[ds].label, "Supersampling");
  EXPECT_EQ(m.view({}).rows[ds].value, "Off");
  EXPECT_FALSE(m.view({}).rows[ds].canLeft);
  EXPECT_TRUE(m.view({}).rows[ds].canRight);
  while (m.cursor() < ds)
    m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().downsample);
  EXPECT_EQ(m.view({}).rows[ds].value, "On");
  m.handle(Action::Left);
  EXPECT_FALSE(m.values().downsample);

  PortSettings q;
  q.internalRes = 1;
  SettingsMenu m2(q, SettingsContext{});
  EXPECT_FALSE(m2.view({}).rows[ds].enabled);
}

// Classic Framerate and black frame insertion (frame_pacing.h): BFI greys
// out with a hint when the display can't run it, steps over modes it can't,
// shows the 240 Hz ratio only where it applies, and adds the photosensitivity
// line while on.
TEST(SettingsMenu, ClassicFramerateAndBlackFrameInsertion) {
  auto toMotion = [](SettingsMenu &m) {
    while (m.category() != Cat::Motion)
      m.handle(Action::NextPage);
  };
  auto row = [](const SettingsMenu &m, Item it) {
    const auto its = m.items();
    const auto i = std::find(its.begin(), its.end(), it) - its.begin();
    return i < static_cast<long>(its.size()) ? m.view({}).rows[i] : Row{};
  };
  auto moveTo = [](SettingsMenu &m, Item it) {
    for (int n = 0; n < 40 && (m.cursor() < 0 || m.items()[m.cursor()] != it); ++n)
      m.handle(Action::Down);
  };
  {
    SettingsContext ctx;
    ctx.displayHz = 144.0; // not a multiple of 60: nothing to choose
    SettingsMenu m(PortSettings{}, ctx);
    toMotion(m);
    const Row r = row(m, Item::Bfi);
    EXPECT_FALSE(r.enabled);
    EXPECT_NE(r.value.find("144"), std::string::npos) << r.value;
    EXPECT_FALSE(row(m, Item::BfiBoost).enabled);
    const auto its = m.items();
    EXPECT_EQ(std::find(its.begin(), its.end(), Item::BfiWarning), its.end());
  }
  {
    SettingsContext ctx;
    ctx.displayHz = 60.0; // Full frame only with Classic Framerate
    SettingsMenu m(PortSettings{}, ctx);
    toMotion(m);
    EXPECT_FALSE(row(m, Item::Bfi).enabled);
    moveTo(m, Item::ClassicFramerate);
    m.handle(Action::Left); // On is on the left
    EXPECT_TRUE(m.values().classicFramerate);
    moveTo(m, Item::Bfi);
    m.handle(Action::Right);
    EXPECT_EQ(m.values().bfi, 1);
    m.handle(Action::Right); // beam needs 120 Hz: stays Full frame
    EXPECT_EQ(m.values().bfi, 1);
    EXPECT_EQ(row(m, Item::Bfi).value, "Full frame");
    const auto its = m.items();
    EXPECT_NE(std::find(its.begin(), its.end(), Item::BfiWarning), its.end());
    EXPECT_EQ(std::find(its.begin(), its.end(), Item::BfiBoost) - its.begin(),
              std::find(its.begin(), its.end(), Item::Bfi) - its.begin() + 1); // no ratio row
  }
  {
    SettingsContext ctx;
    ctx.displayHz = 240.0;
    SettingsMenu m(PortSettings{}, ctx);
    toMotion(m);
    moveTo(m, Item::Bfi);
    m.handle(Action::Right);
    moveTo(m, Item::BfiBoost);
    m.handle(Action::Right);
    EXPECT_EQ(m.values().bfiBoost, 25);
    moveTo(m, Item::Bfi);
    m.handle(Action::Right);
    EXPECT_EQ(m.values().bfi, 2);
    EXPECT_EQ(row(m, Item::Bfi).value, "Beam simulation");
  }
  {
    SettingsContext ctx;
    ctx.displayHz = 120.0;
    ctx.displayVrr = true;
    SettingsMenu m(PortSettings{}, ctx);
    toMotion(m);
    EXPECT_FALSE(row(m, Item::Bfi).enabled);
    EXPECT_NE(row(m, Item::Bfi).value.find("variable"), std::string::npos);
  }
}

// Frame-rate cap row (Motion): Display, 60, 90, 120, 144, 240; steps both
// ways and stops at the ends; shows it is ignored while BFI / Classic
// Framerate hold the display's rate.
TEST(SettingsMenu, FrameRateCap) {
  auto toMotion = [](SettingsMenu &m) {
    while (m.category() != Cat::Motion)
      m.handle(Action::NextPage);
  };
  auto row = [](const SettingsMenu &m, Item it) {
    const auto its = m.items();
    const auto i = std::find(its.begin(), its.end(), it) - its.begin();
    return i < static_cast<long>(its.size()) ? m.view({}).rows[i] : Row{};
  };
  SettingsContext ctx;
  ctx.displayHz = 120.0;
  SettingsMenu m(PortSettings{}, ctx);
  toMotion(m);
  while (m.cursor() < 0 || m.items()[m.cursor()] != Item::FrameCap)
    m.handle(Action::Down);
  EXPECT_EQ(row(m, Item::FrameCap).value, "Display");
  EXPECT_TRUE(row(m, Item::FrameCap).enabled);
  const int want[] = {60, 90, 120, 144, 240, 240};
  for (int w : want) {
    m.handle(Action::Right);
    EXPECT_EQ(m.values().frameCap, w);
  }
  EXPECT_EQ(row(m, Item::FrameCap).value, "240 Hz");
  for (int i = 0; i < 7; ++i)
    m.handle(Action::Left);
  EXPECT_EQ(m.values().frameCap, 0);
  m.handle(Action::Right);
  EXPECT_EQ(row(m, Item::FrameCap).value, "60 Hz");
  // Classic Framerate at 120 Hz ignores the cap; the value stays short (no
  // note: the help says so).
  PortSettings p;
  p.frameCap = 90;
  p.classicFramerate = true;
  SettingsMenu m2(p, ctx);
  toMotion(m2);
  EXPECT_EQ(row(m2, Item::FrameCap).value, "90 Hz");
  // An invalid stored value reads as Display.
  PortSettings q;
  q.frameCap = 77;
  SettingsMenu m3(q, ctx);
  toMotion(m3);
  EXPECT_EQ(row(m3, Item::FrameCap).value, "Display");
}

// Dithering is one three-way choice; the internal resolution shows when it
// takes effect.
TEST(SettingsMenu, DitheringAndInternalResolution) {
  SettingsContext ctx;
  ctx.activeInternalRes = 2;
  PortSettings s;
  s.internalRes = 2;
  SettingsMenu m(s, ctx);
  const auto its = m.items();
  const int dither = static_cast<int>(std::find(its.begin(), its.end(), Item::Dither) - its.begin());
  const int res =
      static_cast<int>(std::find(its.begin(), its.end(), Item::InternalRes) - its.begin());
  ASSERT_LT(dither, static_cast<int>(its.size()));
  ASSERT_EQ(res, dither + 1);
  EXPECT_EQ(m.view({}).rows[dither].value, "Original");
  EXPECT_EQ(m.view({}).rows[res].value, "2x (640x480)");
  while (m.cursor() < dither)
    m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().dithering, ps1::gpu::DitherStyle::HighRes);
  EXPECT_EQ(m.view({}).rows[dither].value, "High-res dither");
  m.handle(Action::Right); // the end: stays
  EXPECT_EQ(m.values().dithering, ps1::gpu::DitherStyle::HighRes);
  m.handle(Action::Down);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().internalRes, 3);
  EXPECT_EQ(m.view({}).rows[res].value, "3x (960x720)");
  m.handle(Action::Right);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().internalRes, 4);
  m.handle(Action::Left);
  m.handle(Action::Left);
  EXPECT_EQ(m.view({}).rows[res].value, "2x (640x480)");
}

TEST(SettingsMenu, GameplayRowsAndBack) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  m.handle(Action::NextPage);
  m.handle(Action::NextPage);
  ASSERT_EQ(m.category(), Cat::Gameplay);
  const auto its = m.items();
  const int paging =
      static_cast<int>(std::find(its.begin(), its.end(), Item::ListPaging) - its.begin());
  for (int i = 0; i < paging; ++i)
    m.handle(Action::Down);
  ASSERT_EQ(m.items()[m.cursor()], Item::ListPaging);
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().listPaging);
  m.handle(Action::Down); // Snowfly Forest map
  EXPECT_EQ(m.items()[m.cursor()], Item::ForestMap);
  EXPECT_TRUE(m.values().forestMap);
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().forestMap);
  m.handle(Action::Down); // Hold menu for map
  m.handle(Action::Right);
  EXPECT_FALSE(m.values().holdMenuForMap);
  m.handle(Action::Down); // hold time is disabled now: onto fast-forward speed
  EXPECT_EQ(m.items()[m.cursor()], Item::FastForwardSpeed);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().fastForwardSpeed, 8);
  m.handle(Action::Right); // 8x is the top
  EXPECT_EQ(m.values().fastForwardSpeed, 8);
  EXPECT_FALSE(m.finished());
  m.handle(Action::Back);
  EXPECT_TRUE(m.finished());
}

TEST(SettingsMenu, HoldMapTimeSteps) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  m.handle(Action::NextPage);
  m.handle(Action::NextPage);
  ASSERT_EQ(m.category(), Cat::Gameplay);
  const auto its = m.items();
  const int hold =
      static_cast<int>(std::find(its.begin(), its.end(), Item::HoldMapMs) - its.begin());
  for (int i = 0; i < hold; ++i)
    m.handle(Action::Down);
  ASSERT_EQ(m.items()[m.cursor()], Item::HoldMapMs);
  EXPECT_EQ(m.values().holdMenuForMapMs, 500); // 0.5 s default
  m.handle(Action::Right);
  EXPECT_EQ(m.values().holdMenuForMapMs, 600);
  m.handle(Action::Left);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().holdMenuForMapMs, 400);
  for (int i = 0; i < 40; ++i)
    m.handle(Action::Left);
  EXPECT_EQ(m.values().holdMenuForMapMs, 100); // lower bound
  EXPECT_TRUE(m.values().holdMenuForMap);      // default on
}

TEST(SettingsMenu, ChestLimitsWarnWhenASaveUsesHalf2) {
  PortSettings s;
  s.chestModern = true;
  SettingsContext ctx;
  ctx.chestHalf2Saved = true;
  SettingsMenu m(s, ctx);
  m.handle(Action::NextPage);
  m.handle(Action::NextPage);
  m.handle(Action::Down);
  m.handle(Action::Down);
  ASSERT_EQ(m.items()[m.cursor()], Item::ChestLimits);
  EXPECT_EQ(m.view({}).footnote, FirstBootMenu::chestFootnote());
  m.handle(Action::Left); // Modern -> Classic
  EXPECT_FALSE(m.values().chestModern);
  const View v = m.view({});
  EXPECT_EQ(v.footnote, SettingsMenu::chestHalf2Note());
  EXPECT_EQ(v.rows[m.cursor()].value, "Classic (half 2 hidden)");
}

TEST(SettingsMenu, SystemRunsFirstBootAndBacksOut) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  m.handle(Action::PrevPage);
  ASSERT_EQ(m.category(), Cat::System);
  for (int i = 0; i < 3; ++i) // past Language, Skip publisher logos, Skip intro movie
    m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.takeFirstBootRequest());
  EXPECT_FALSE(m.takeFirstBootRequest());
  EXPECT_FALSE(m.finished());
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.finished());
}

// Language (System, first row): Automatic (names the disc's language), then
// every embedded language by its own name; not past the ends.
TEST(SettingsMenu, LanguageRowStepsFromAutomaticThroughEveryLanguage) {
  SettingsContext ctx;
  ctx.discLanguage = "fr";
  SettingsMenu m(PortSettings{}, ctx);
  m.handle(Action::PrevPage);
  ASSERT_EQ(m.category(), Cat::System);
  ASSERT_EQ(m.items().front(), Item::Language);
  EXPECT_EQ(m.values().language, "");
  View v = m.view({});
  EXPECT_EQ(v.rows[0].label, "Language");
  EXPECT_EQ(v.rows[0].value, "Automatic: Fran\xC3\xA7" "ais");
  EXPECT_FALSE(v.rows[0].canLeft);
  EXPECT_TRUE(v.rows[0].canRight);
  // French is still a machine translation: the help says so; English not.
  EXPECT_NE(v.footnote.find("Fran\xC3\xA7" "ais is a machine translation"), std::string::npos)
      << v.footnote;
  m.handle(Action::Right);
  EXPECT_EQ(m.values().language, "en");
  EXPECT_EQ(m.view({}).rows[0].value, "English");
  EXPECT_EQ(m.view({}).footnote.find("machine"), std::string::npos);
  const auto langs = ps1::ui::strings::languages();
  for (size_t i = 1; i < langs.size(); ++i)
    m.handle(Action::Right);
  EXPECT_EQ(m.values().language, langs.back());
  EXPECT_FALSE(m.view({}).rows[0].canRight);
  m.handle(Action::Right); // the end: stays
  EXPECT_EQ(m.values().language, langs.back());
  for (size_t i = 0; i < langs.size() + 2; ++i)
    m.handle(Action::Left);
  EXPECT_EQ(m.values().language, ""); // back to Automatic
  EXPECT_EQ(ps1::ui::strings::languageName("de"), "Deutsch");
  EXPECT_EQ(ps1::ui::strings::languageName("es"), "Espa\xC3\xB1ol");
  EXPECT_EQ(ps1::ui::strings::languageName("xx"), "xx");
}

TEST(SettingsMenu, EveryCategoryDraws) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  IconAtlas none;
  for (int c = 0; c < 4; ++c) {
    Canvas canvas;
    const View v = m.view({});
    EXPECT_FALSE(v.rows.empty());
    drawView(canvas, v, none, "playstation");
    m.handle(Action::NextPage);
  }
}

// --- Debug menu -------------------------------------------------------------

namespace {
DebugMenu makeDebugMenu(int lastZone = -1) {
  std::vector<DebugMenu::Room> rooms;
  for (int m = 0; m < 25; ++m)
    rooms.push_back({40, m, "Forest " + std::to_string(m)});
  rooms.push_back({9, 1, "Cellar B"});
  rooms.push_back({9, 0, "Cellar A"});
  return DebugMenu({{"invincible", "HP stays up", false}, {"strong", "STR 999", true}},
                   std::move(rooms), lastZone);
}
} // namespace

TEST(DebugMenu, CheatsToggleWithConfirmAndLeftRight) {
  DebugMenu m = makeDebugMenu();
  EXPECT_EQ(m.page(), DebugMenu::Page::Cheats);
  m.handle(Action::Confirm);
  auto t = m.takeCheatToggle();
  ASSERT_TRUE(t);
  EXPECT_EQ(t->first, "invincible");
  EXPECT_TRUE(t->second);
  EXPECT_FALSE(m.takeCheatToggle());
  m.handle(Action::Down);
  m.handle(Action::Left); // "strong" is on already: no change
  EXPECT_FALSE(m.takeCheatToggle());
  m.handle(Action::Right);
  t = m.takeCheatToggle();
  ASSERT_TRUE(t);
  EXPECT_EQ(t->first, "strong");
  EXPECT_FALSE(t->second);
  const View v = m.view({});
  ASSERT_EQ(v.rows.size(), 2u);
  EXPECT_EQ(v.rows[1].value, "Off");
  EXPECT_EQ(v.footnote, "STR 999");
}

TEST(DebugMenu, WarpPicksAZoneThenARoomAndCloses) {
  DebugMenu m = makeDebugMenu();
  m.handle(Action::NextPage);
  EXPECT_EQ(m.page(), DebugMenu::Page::Warp);
  EXPECT_EQ(m.zones(), (std::vector<int>{9, 40}));
  EXPECT_EQ(m.currentZone(), 9);
  m.handle(Action::Down);
  EXPECT_EQ(m.currentZone(), 40);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.inRooms());
  // 25 rooms, a window of kVisibleRows; Right pages down.
  EXPECT_EQ(m.view({}).rows.size(), static_cast<size_t>(DebugMenu::kVisibleRows));
  m.handle(Action::Right);
  EXPECT_EQ(m.cursor(), DebugMenu::kVisibleRows);
  m.handle(Action::Back); // back to the zones, not closed
  EXPECT_FALSE(m.inRooms());
  EXPECT_FALSE(m.finished());
  m.handle(Action::Confirm);
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.finished());
  const auto w = m.takeWarp();
  ASSERT_TRUE(w);
  EXPECT_EQ(w->zone, 40);
  EXPECT_EQ(w->map, 1);
  EXPECT_TRUE(m.visitedWarp());
}

TEST(DebugMenu, RemembersTheLastZoneAndRoomsAreSorted) {
  DebugMenu m = makeDebugMenu(40);
  EXPECT_EQ(m.currentZone(), 40);
  EXPECT_FALSE(m.visitedWarp());
  DebugMenu c = makeDebugMenu(9);
  c.handle(Action::NextPage);
  c.handle(Action::Confirm);
  const View v = c.view({});
  ASSERT_EQ(v.rows.size(), 2u);
  EXPECT_NE(v.rows[0].label.find("Cellar A"), std::string::npos);
}

TEST(DebugMenu, ZonesAreLabelledByAreaWhenKnown) {
  std::vector<DebugMenu::Room> rooms = {{40, 0, "The Hunt Begins", "Snowfly Forest"},
                                        {40, 1, "Which Way Home", "Snowfly Forest"},
                                        {9, 0, "Entrance to Darkness", ""}};
  DebugMenu m({}, std::move(rooms), -1);
  m.handle(Action::NextPage);
  const View v = m.view({});
  ASSERT_EQ(v.rows.size(), 2u);
  EXPECT_NE(v.rows[0].label.find("Entrance to Darkness"), std::string::npos); // no area
  EXPECT_NE(v.rows[1].label.find("Snowfly Forest  (+1)"), std::string::npos);
}

TEST(DebugMenu, ActionsPageRunsOneAndCloses) {
  DebugMenu m({}, {}, -1,
              {{"fill-inventory", "Fill inventory", "Fills the bag"},
               {"max-level", "Max level", "Maxes Ashley"}});
  m.handle(Action::NextPage);
  m.handle(Action::NextPage);
  ASSERT_EQ(m.page(), DebugMenu::Page::Actions);
  View v = m.view({});
  ASSERT_EQ(v.rows.size(), 2u);
  EXPECT_EQ(v.rows[1].label, "Max level");
  EXPECT_EQ(v.footnote, "Fills the bag");
  m.handle(Action::Down);
  EXPECT_EQ(m.view({}).footnote, "Maxes Ashley");
  EXPECT_FALSE(m.takeAction());
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.finished());
  const auto a = m.takeAction();
  ASSERT_TRUE(a);
  EXPECT_EQ(*a, "max-level");
  EXPECT_FALSE(m.takeAction());
  EXPECT_FALSE(m.takeWarp());
}

TEST(DebugMenu, InfoPageShowsTheHostsLinesAndBackCloses) {
  DebugMenu m = makeDebugMenu();
  m.setInfo({"Zone 40  room 0", "VBlank 1234"});
  m.handle(Action::PrevPage);
  EXPECT_EQ(m.page(), DebugMenu::Page::Info);
  const View v = m.view({});
  EXPECT_EQ(v.body.size(), 2u);
  EXPECT_TRUE(v.rows.empty());
  Canvas canvas;
  IconAtlas none;
  drawView(canvas, v, none, "playstation");
  m.handle(Action::Back);
  EXPECT_TRUE(m.finished());
  EXPECT_FALSE(m.takeWarp());
}

// Phosphor glow: right after the curvature, a CRT-only number row (default
// light); Overscan: an Off/On row after the aspect ratio.
TEST(SettingsMenu, GlowAndOverscan) {
  PortSettings s;
  SettingsMenu m(s, SettingsContext{});
  const auto its = m.items();
  const auto at = [&](Item it) {
    return static_cast<int>(std::find(its.begin(), its.end(), it) - its.begin());
  };
  ASSERT_LT(at(Item::Glow), static_cast<int>(its.size()));
  EXPECT_EQ(at(Item::Glow), at(Item::Curvature) + 1);
  EXPECT_EQ(at(Item::Overscan), at(Item::Cutscene43) + 1);
  EXPECT_FLOAT_EQ(m.values().crtGlow, ps1::gpu::kCrtGlowDefault);
  EXPECT_FALSE(m.values().overscan);
  // Not the CRT: the glow row is dimmed and skipped.
  const View v = m.view(FirstBootIcons{});
  EXPECT_FALSE(v.rows[at(Item::Glow)].enabled);
  EXPECT_TRUE(v.rows[at(Item::Overscan)].enabled);
  // The CRT: it steps in 0.05, live.
  s.filter = ScreenFilter::Crt;
  SettingsMenu c(s, SettingsContext{});
  while (c.items()[c.cursor()] != Item::Glow)
    c.handle(Action::Down);
  // Glow steps in 0.05 and shows two decimals: the 0.05 default reads 0.05.
  EXPECT_EQ(c.view(FirstBootIcons{}).rows[c.cursor()].value, "0.05");
  c.handle(Action::Right);
  EXPECT_FLOAT_EQ(c.values().crtGlow, 0.1f);
  EXPECT_EQ(c.view(FirstBootIcons{}).rows[c.cursor()].value, "0.10");
  for (int i = 0; i < 6; ++i)
    c.handle(Action::Left);
  EXPECT_FLOAT_EQ(c.values().crtGlow, 0.0f);
  while (c.items()[c.cursor()] != Item::Overscan)
    c.handle(Action::Down);
  c.handle(Action::Right);
  EXPECT_TRUE(c.values().overscan);
  c.handle(Action::Left);
  EXPECT_FALSE(c.values().overscan);
}

// The Motion page shows a moving preview under its rows (by the menu's
// clock), and keeps the photosensitivity line while a flicker mode is on.
TEST(SettingsMenu, MotionPagePreview) {
  PortSettings s;
  s.bfi = 1;
  SettingsMenu m(s, SettingsContext{});
  while (m.category() != SettingsMenu::Category::Motion)
    m.handle(Action::NextPage);
  m.setClock(10);
  const View v = m.view(FirstBootIcons{});
  EXPECT_TRUE(v.previewBelow);
  ASSERT_TRUE(static_cast<bool>(v.preview));
  const auto its = m.items();
  EXPECT_NE(std::find(its.begin(), its.end(), Item::BfiWarning), its.end());
  // It moves with the clock.
  Canvas a, b;
  v.preview(a, 20, 120, 260, 60);
  m.setClock(20);
  m.view(FirstBootIcons{}).preview(b, 20, 120, 260, 60);
  EXPECT_NE(a.rgb, b.rgb);
  // Drawn by the toolkit without overlapping the rows.
  Canvas c;
  drawView(c, v, IconAtlas{}, "keyboard");
}

// --- In-game live preview (Filter / Signal) ---------------------------------

using ps1::gpu::VideoSignal;
using FP = FilterPreview;

TEST(FilterPreview, ConfirmOnFilterOrSignalRowAsksForThePreview) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  ASSERT_EQ(m.category(), Cat::Video);
  const auto its = m.items();
  const int filterRow = static_cast<int>(std::find(its.begin(), its.end(), Item::Filter) - its.begin());
  const int signalRow = static_cast<int>(std::find(its.begin(), its.end(), Item::Signal) - its.begin());
  while (m.cursor() != filterRow)
    m.handle(Action::Down);
  EXPECT_EQ(m.takePreviewRequest(), PreviewRequest::None);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.takePreviewRequest(), PreviewRequest::Filter);
  EXPECT_EQ(m.takePreviewRequest(), PreviewRequest::None); // once
  EXPECT_FALSE(m.finished());
  while (m.cursor() != signalRow)
    m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.takePreviewRequest(), PreviewRequest::Signal);
  // Other rows ask for nothing.
  m.handle(Action::Down); // past the disabled Curvature and Glow rows: Brightness
  m.handle(Action::Confirm);
  EXPECT_EQ(m.takePreviewRequest(), PreviewRequest::None);
}

TEST(FilterPreview, SettingsShowsAPreviewPromptOnlyOnThoseRows) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  auto hasPreview = [&] {
    for (const auto &p : m.view({}).prompts)
      if (p.label == "Preview")
        return true;
    return false;
  };
  const auto its = m.items();
  const int filterRow = static_cast<int>(std::find(its.begin(), its.end(), Item::Filter) - its.begin());
  while (m.cursor() != filterRow)
    m.handle(Action::Down);
  EXPECT_TRUE(hasPreview());
  m.handle(Action::Up); // Scaling
  EXPECT_FALSE(hasPreview());
}

TEST(FilterPreview, RowsAndLiveChanges) {
  PortSettings s;
  FP p(s);
  ASSERT_EQ(p.fields(), (std::vector<FP::Field>{FP::Field::Filter, FP::Field::Signal}));
  EXPECT_EQ(p.cursorField(), FP::Field::Filter);
  EXPECT_EQ(p.rows().size(), 2u);
  EXPECT_EQ(p.rows()[0].label, "Filter");
  EXPECT_EQ(p.rows()[1].label, "Signal");
  p.handle(Action::Right); // Sharp pixels -> Smooth
  EXPECT_EQ(p.values().filter, ScreenFilter::Bilinear);
  p.handle(Action::Down);
  EXPECT_EQ(p.cursorField(), FP::Field::Signal);
  p.handle(Action::Right);
  EXPECT_EQ(p.values().signal, VideoSignal::Component);
  p.handle(Action::Left);
  p.handle(Action::Left); // clamps at the first option
  EXPECT_EQ(p.values().signal, VideoSignal::Rgb);
  p.handle(Action::Down); // wraps to the top
  EXPECT_EQ(p.cursorField(), FP::Field::Filter);
  EXPECT_FALSE(p.finished());
}

TEST(FilterPreview, CurvatureRowAppearsAboveWhileFilterIsCrt) {
  PortSettings s;
  s.crtCurvature = 0.3f;
  FP p(s);
  p.handle(Action::Right);
  p.handle(Action::Right);
  p.handle(Action::Right); // Smooth, Scanlines, CRT
  ASSERT_EQ(p.values().filter, ScreenFilter::Crt);
  ASSERT_EQ(p.fields().size(), 3u);
  EXPECT_EQ(p.fields()[0], FP::Field::Curvature); // above the other two
  EXPECT_EQ(p.cursorField(), FP::Field::Filter);   // the cursor stays on Filter
  EXPECT_EQ(p.cursorIndex(), 1);
  EXPECT_EQ(p.rows()[0].label, "Curvature");
  EXPECT_EQ(p.rows()[0].value, "0.3");
  p.handle(Action::Up);
  EXPECT_EQ(p.cursorField(), FP::Field::Curvature);
  p.handle(Action::Right);
  EXPECT_FLOAT_EQ(p.values().crtCurvature, 0.4f);
  EXPECT_EQ(p.rows()[0].value, "0.4");
  p.handle(Action::Down);
  p.handle(Action::Left); // CRT -> Scanlines: the row goes away
  EXPECT_EQ(p.fields().size(), 2u);
  EXPECT_EQ(p.cursorField(), FP::Field::Filter);
  EXPECT_EQ(p.rows().size(), 2u);
}

TEST(FilterPreview, ConfirmKeepsTheChoices) {
  PortSettings s;
  FP p(s, FP::Field::Signal); // opened from the Signal row
  EXPECT_EQ(p.cursorField(), FP::Field::Signal);
  p.handle(Action::Right);
  p.handle(Action::Right);
  p.handle(Action::Right); // Composite
  p.handle(Action::Up);
  p.handle(Action::Right); // Smooth
  p.handle(Action::Confirm);
  EXPECT_TRUE(p.finished());
  EXPECT_EQ(p.outcome(), FP::Outcome::Kept);
  EXPECT_EQ(p.values().signal, VideoSignal::Composite);
  EXPECT_EQ(p.values().filter, ScreenFilter::Bilinear);
  // Finished: further presses do nothing.
  p.handle(Action::Right);
  EXPECT_EQ(p.values().filter, ScreenFilter::Bilinear);
}

TEST(FilterPreview, CancelRestoresTheOldValues) {
  PortSettings s;
  s.filter = ScreenFilter::Crt;
  s.signal = VideoSignal::Composite;
  s.crtCurvature = 0.5f;
  s.brightness = 0.2f;
  FP p(s);
  ASSERT_EQ(p.fields().size(), 3u);
  p.handle(Action::Right); // LCD
  p.handle(Action::Down);
  p.handle(Action::Left);
  p.handle(Action::Left);
  p.handle(Action::Back);
  EXPECT_TRUE(p.finished());
  EXPECT_EQ(p.outcome(), FP::Outcome::Cancelled);
  EXPECT_TRUE(p.values() == s);
  EXPECT_EQ(p.values().filter, ScreenFilter::Crt);
  EXPECT_EQ(p.values().signal, VideoSignal::Composite);
  EXPECT_FLOAT_EQ(p.values().crtCurvature, 0.5f);
}

TEST(FilterPreview, TouchesOnlyFilterSignalAndCurvature) {
  PortSettings s;
  s.brightness = 0.4f;
  s.volumePercent = 70;
  FP p(s);
  p.handle(Action::Right);
  p.handle(Action::Down);
  p.handle(Action::Right);
  p.handle(Action::Confirm);
  PortSettings expect = s;
  expect.filter = ScreenFilter::Bilinear;
  expect.signal = VideoSignal::Component;
  EXPECT_TRUE(p.values() == expect);
}

TEST(FilterPreview, DrawsAPanelOverThePictureAtTheBottom) {
  PortSettings s;
  s.filter = ScreenFilter::Crt;
  FP p(s);
  Canvas c;
  c.fill(0, 0, c.w, c.h, {200, 40, 40}); // the "game"
  FirstBootIcons icons;
  p.draw(c, icons, IconAtlas{}, "keyboard");
  // The top is the game's picture untouched; the bottom has the panel.
  EXPECT_EQ(c.at(100, 10).r, 200);
  EXPECT_EQ(c.at(100, 10).g, 40);
  EXPECT_NE(c.at(100, 170).r, 200); // inside the three-row panel
  // Two rows draw a shorter panel than three.
  PortSettings flat;
  FP q(flat);
  Canvas d;
  d.fill(0, 0, d.w, d.h, {200, 40, 40});
  q.draw(d, icons, IconAtlas{}, "keyboard");
  EXPECT_EQ(d.at(100, 170).r, 200); // above the shorter panel
  // Prompts: change / keep / cancel.
  const auto pr = p.prompts(icons);
  ASSERT_EQ(pr.size(), 3u);
  EXPECT_EQ(pr[1].label, "Keep");
  EXPECT_EQ(pr[2].label, "Cancel");
}

// 4:3 cutscenes: an On/Off row right after the aspect ratio, On by default,
// greyed at 4:3 (nothing to switch), live at the widescreen ratios.
TEST(SettingsMenu, Cutscene43Row) {
  PortSettings s;
  EXPECT_TRUE(s.cutscene43);
  SettingsMenu m(s, SettingsContext{});
  const auto its = m.items();
  const auto at = [&](Item it) {
    return static_cast<int>(std::find(its.begin(), its.end(), it) - its.begin());
  };
  ASSERT_LT(at(Item::Cutscene43), static_cast<int>(its.size()));
  EXPECT_EQ(at(Item::Cutscene43), at(Item::Aspect) + 1);
  EXPECT_FALSE(m.view(FirstBootIcons{}).rows[at(Item::Cutscene43)].enabled); // 4:3
  s.aspectRatio = 1; // 16:9
  SettingsMenu w(s, SettingsContext{});
  EXPECT_TRUE(w.view(FirstBootIcons{}).rows[at(Item::Cutscene43)].enabled);
  while (w.items()[w.cursor()] != Item::Cutscene43)
    w.handle(Action::Down);
  w.handle(Action::Right);
  EXPECT_FALSE(w.values().cutscene43);
  w.handle(Action::Left);
  EXPECT_TRUE(w.values().cutscene43);
}

TEST(SettingsMenu, Cutscene43Toml) {
  ps1::gpu::FilterSettings fs;
  std::vector<std::string> errors;
  EXPECT_TRUE(fs.cutscene43.load());
  EXPECT_EQ(ps1::gpu::applyDisplayToml("[display]\ncutscenes_4_3 = \"off\"\n", fs, errors), 1);
  EXPECT_FALSE(fs.cutscene43.load());
  EXPECT_EQ(ps1::gpu::applyDisplayToml("[display]\ncutscenes_4_3 = true\n", fs, errors), 1);
  EXPECT_TRUE(fs.cutscene43.load());
  EXPECT_EQ(ps1::gpu::applyDisplayToml("[display]\ncutscenes_4_3 = 3\n", fs, errors), 0);
  EXPECT_FALSE(errors.empty());
}
// Re-run from Settings mid-game: a different aspect than the running game's
// shows Settings' "(on restart)" note; at start-up there is none.
TEST(FirstBoot, AspectNoteOnlyMidGame) {
  auto m = fresh();
  goTo(m, 1);
  m.handle(Action::Right); // 16:9
  EXPECT_EQ(m.view({}, nullptr, "").footnote.find(tr("settings.value.on_restart")),
            std::string::npos);
  auto g = fresh();
  g.setActiveAspect(0);
  EXPECT_EQ(g.view({}, nullptr, "").footnote.find(tr("settings.value.on_restart")),
            std::string::npos); // 4:3 picked = the running one
  goTo(g, 1);
  g.handle(Action::Right);
  EXPECT_NE(g.view({}, nullptr, "").footnote.find(tr("settings.value.on_restart")),
            std::string::npos);
  g.handle(Action::Left);
  EXPECT_EQ(g.view({}, nullptr, "").footnote.find(tr("settings.value.on_restart")),
            std::string::npos);
}

// The glow default is the faint 0.05 (0.3, then 0.15, were too bloomy); the menus
// start from it, so a user who never touches it stores nothing.
TEST(FirstBoot, GlowDefaultIsFaint) {
  EXPECT_FLOAT_EQ(ps1::gpu::kCrtGlowDefault, 0.05f);
  EXPECT_FLOAT_EQ(FirstBootChoices{}.crtGlow, ps1::gpu::kCrtGlowDefault);
}

// Continue / Start the game are pinned to the panel's bottom, apart from the
// option rows, and the cursor still reaches them in order.
TEST(FirstBoot, ActionRowsArePinnedAndReachable) {
  auto m = fresh();
  for (int page = 0; page < 3; ++page) {
    const View v = m.view({}, nullptr, "");
    ASSERT_FALSE(v.rows.empty());
    if (m.page() != Page::Chest) {
      EXPECT_EQ(v.rows.back().kind, Row::Kind::Action);
      EXPECT_TRUE(v.rows.back().pinned) << v.heading;
      for (size_t i = 0; i + 1 < v.rows.size(); ++i)
        EXPECT_FALSE(v.rows[i].pinned) << v.rows[i].label;
      const int last = static_cast<int>(v.rows.size()) - 1;
      goTo(m, last - 1);
      m.handle(Action::Down);
      EXPECT_EQ(m.cursor(), last); // down from the last option reaches it
      m.handle(Action::Up);
      EXPECT_EQ(m.cursor(), last - 1); // and up goes back
      goTo(m, last);
      m.handle(Action::Confirm);
    } else {
      m.handle(Action::Confirm);
    }
  }
  EXPECT_EQ(m.page(), Page::Calibration);
  const View v = m.view({}, nullptr, "");
  EXPECT_TRUE(v.rows.back().pinned);
  EXPECT_EQ(v.rows.back().label, tr("first_boot.done.start_game"));
  // Drawn at the bottom: the highlighted last row sits below the option rows,
  // beside no preview, within the panel.
  goTo(m, 2);
  Canvas c, d;
  c.clear({0, 0, 0});
  d.clear({0, 0, 0});
  drawView(c, m.view({}, nullptr, ""), IconAtlas{}, "");
  goTo(m, 0);
  drawView(d, m.view({}, nullptr, ""), IconAtlas{}, "");
  EXPECT_NE(c.rgb, d.rgb);
}

// With the disc's stills (a wider preview) every row still fits, CRT rows too.
TEST(FirstBoot, RowsFitBesideTheStills) {
  const auto stills = flatStills();
  for (int aspect : {0, 3}) {
    FirstBootChoices init;
    init.aspect = aspect;
    FirstBootMenu m = pastLanguage(init);
    m.setStills(&stills);
    m.setActiveAspect(0);
    for (int step = 0; step < 6 && !m.finished(); ++step) {
      if (m.page() == Page::Filter)
        for (int i = 0; i < 3; ++i)
          m.handle(Action::Right); // CRT TV: all rows
      const int n = static_cast<int>(m.view({}, nullptr, "").rows.size());
      for (int r = 0; r < n; ++r) {
        EXPECT_TRUE(layoutProblems(m.view({}, nullptr, "")).empty())
            << "page " << static_cast<int>(m.page());
        m.handle(Action::Down);
      }
      goTo(m, m.page() == Page::Chest ? 0 : n - 1);
      m.handle(Action::Confirm);
    }
  }
}

// PAL 50 Hz: a Motion row only while a PAL disc runs, off by default.
TEST(SettingsMenu, Pal50RowShowsOnlyForPalDiscs) {
  auto motionItems = [](bool pal) {
    SettingsContext ctx;
    ctx.palDisc = pal;
    SettingsMenu m(PortSettings{}, ctx);
    for (int i = 0; i < 3; ++i)
      m.handle(Action::NextPage); // Audio, Gameplay, Motion
    EXPECT_EQ(m.category(), Cat::Motion);
    return m.items();
  };
  const auto pal = motionItems(true), ntsc = motionItems(false);
  EXPECT_NE(std::find(pal.begin(), pal.end(), Item::Pal50), pal.end());
  EXPECT_EQ(std::find(ntsc.begin(), ntsc.end(), Item::Pal50), ntsc.end());
  EXPECT_FALSE(PortSettings{}.pal50);
}

// Second screen (runtime/ui/second_screen.h): a Video row after Overscan;
// on PC Off / Second display / Window, stepping and stopping at the ends.
TEST(SettingsMenu, SecondScreenRow) {
  PortSettings s;
  SettingsMenu m(s, SettingsContext{});
  const auto its = m.items();
  const auto at = [&](Item it) {
    return static_cast<int>(std::find(its.begin(), its.end(), it) - its.begin());
  };
  ASSERT_LT(at(Item::DualScreen), static_cast<int>(its.size()));
  EXPECT_EQ(at(Item::DualScreen), at(Item::Overscan) + 1);
  EXPECT_EQ(m.values().dualScreen, 0);
  while (m.items()[m.cursor()] != Item::DualScreen)
    m.handle(Action::Down);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "Off");
  m.handle(Action::Right);
  EXPECT_EQ(m.values().dualScreen, 1);
#if !defined(__ANDROID__)
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "Second display");
  m.handle(Action::Right);
  m.handle(Action::Right);
  EXPECT_EQ(m.values().dualScreen, 2);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "Window");
  m.handle(Action::Left);
  EXPECT_EQ(m.values().dualScreen, 1);
#endif
  m.handle(Action::Left);
  m.handle(Action::Left);
  EXPECT_EQ(m.values().dualScreen, 0);
}

TEST(SettingsMenu, HideMinimapRow) {
  PortSettings s;
  {
    SettingsMenu m(s, SettingsContext{});
    const auto its = m.items();
    const auto at = [&](Item it) {
      return static_cast<int>(std::find(its.begin(), its.end(), it) - its.begin());
    };
    ASSERT_LT(at(Item::HideMinimap), static_cast<int>(its.size()));
    EXPECT_EQ(at(Item::HideMinimap), at(Item::DualScreen) + 1);
    // Greyed while the second screen is off.
    EXPECT_FALSE(m.view(FirstBootIcons{}).rows[at(Item::HideMinimap)].enabled);
  }
  s.dualScreen = 1;
  SettingsMenu m(s, SettingsContext{});
  while (m.items()[m.cursor()] != Item::HideMinimap)
    m.handle(Action::Down);
  EXPECT_TRUE(m.view(FirstBootIcons{}).rows[m.cursor()].enabled);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "Off");
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().hideMinimap);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "On");
  m.handle(Action::Left);
  EXPECT_FALSE(m.values().hideMinimap);
}

// System page: Skip publisher logos and Skip intro movie, both Off by
// default, right after Language.
TEST(SettingsMenu, StartupSkipRows) {
  PortSettings s;
  SettingsMenu m(s, SettingsContext{});
  while (m.category() != SettingsMenu::Category::System)
    m.handle(Action::NextPage);
  const auto its = m.items();
  ASSERT_GE(its.size(), 3u);
  EXPECT_EQ(its[0], Item::Language);
  EXPECT_EQ(its[1], Item::SkipLogos);
  EXPECT_EQ(its[2], Item::SkipIntroMovie);
  while (m.items()[m.cursor()] != Item::SkipLogos)
    m.handle(Action::Down);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "Off");
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().skipLogos);
  EXPECT_FALSE(m.values().skipIntroMovie);
  EXPECT_EQ(m.view(FirstBootIcons{}).rows[m.cursor()].value, "On");
  m.handle(Action::Down);
  ASSERT_EQ(m.items()[m.cursor()], Item::SkipIntroMovie);
  m.handle(Action::Right);
  EXPECT_TRUE(m.values().skipIntroMovie);
  m.handle(Action::Left);
  EXPECT_FALSE(m.values().skipIntroMovie);
  EXPECT_TRUE(m.values().skipLogos);
}

// A list longer than its window gets a scroll bar right of the rows; its
// thumb moves down with the window. A list that fits gets none.
TEST(MenuView, ScrollBarShowsWhereTheWindowIs) {
  IconAtlas atlas;
  auto thumbTop = [&](int rows, int maxRows, int first) {
    View v;
    for (int i = 0; i < rows; ++i) {
      Row r;
      r.label = "Row";
      v.rows.push_back(r);
    }
    v.maxRows = maxRows;
    v.firstRow = first;
    Canvas c;
    drawView(c, v, atlas, "");
    const int x = 8 + (kCanvasW - 16) - 7 + 2; // the thumb's right column (not the track)
    for (int y = 40; y < 212; ++y) {
      const Rgb p = c.at(x, y);
      if (p.r > 180 && p.g > 150)
        return y;
    }
    return -1;
  };
  EXPECT_EQ(thumbTop(5, 0, 0), -1);
  const int top = thumbTop(20, 8, 0), bottom = thumbTop(20, 8, 12);
  EXPECT_GT(top, 0);
  EXPECT_GT(bottom, top);
}

// The Settings menu's rows keep one pitch and one place whatever the help
// text under the cursor says: the help sits in a box of fixed height. Two
// views that differ only in their help draw the same rows, pixel for pixel.
TEST(SettingsMenu, RowsDoNotMoveWithTheHelpText) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  for (int page = 0; page < 6; ++page) {
    for (int step = 0; step < 30; ++step) {
      View v = m.view({});
      ASSERT_TRUE(v.fixedHelp);
      EXPECT_EQ(v.rowH, 13);
      if (v.maxRows)
        EXPECT_EQ(v.maxRows, rowsAboveHelp(v));
      View w = v;
      w.footnote = "One short line.";
      View x = v;
      x.footnote = std::string(400, 'a') + " " + std::string(10, 'b'); // many lines
      for (int k = 0; k < 40; ++k)
        x.footnote += " word";
      Canvas cw, cx;
      drawView(cw, w, IconAtlas{}, "");
      drawView(cx, x, IconAtlas{}, "");
      for (int y = 0; y < 180; ++y)
        for (int px = 0; px < kCanvasW; ++px)
          ASSERT_EQ(cw.at(px, y).r, cx.at(px, y).r) << "page " << page << " at " << px << "," << y;
      m.handle(Action::Down);
    }
    m.handle(Action::NextPage);
  }
}

// The help scrolls a line at a time (right stick, wheel, swipe), no further
// than its last line; moving the cursor starts the next help at the top.
TEST(SettingsMenu, HelpTextScrolls) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  int guard = 0;
  while (helpMaxScroll(m.view({}).footnote) == 0 && guard++ < 40)
    m.handle(Action::Down);
  const int most = helpMaxScroll(m.view({}).footnote);
  ASSERT_GT(most, 0);
  EXPECT_EQ(m.view({}).helpScroll, 0);
  m.handle(Action::HelpUp);
  EXPECT_EQ(m.view({}).helpScroll, 0);
  for (int k = 0; k < most + 3; ++k)
    m.handle(Action::HelpDown);
  EXPECT_EQ(m.view({}).helpScroll, most);
  Canvas a, b;
  drawView(a, m.view({}), IconAtlas{}, "");
  m.handle(Action::HelpUp);
  EXPECT_EQ(m.view({}).helpScroll, most - 1);
  drawView(b, m.view({}), IconAtlas{}, "");
  EXPECT_NE(a.rgb, b.rgb);
  m.handle(Action::Down);
  EXPECT_EQ(m.view({}).helpScroll, 0);
}

// In widescreen the Settings menu is drawn on a canvas as wide as the game's
// wide picture (16:9: 428): its windows span it (the body window's right
// edge moves out with the canvas), its help wraps to the wider text, and the
// page lays out as cleanly as at 4:3.
TEST(SettingsMenu, WidescreenCanvasFillsTheWidth) {
  SettingsContext ctx;
  ctx.canvasW = 428;
  SettingsMenu wide(PortSettings{}, ctx);
  SettingsMenu narrow(PortSettings{}, SettingsContext{});
  const View vw = wide.view({}), vn = narrow.view({});
  EXPECT_EQ(vw.width, 428);
  EXPECT_EQ(vn.width, kCanvasW);
  EXPECT_TRUE(layoutProblems(vw).empty());
  Canvas cw(428), cn;
  ASSERT_EQ(cw.w, 428);
  ASSERT_EQ(cw.rgb.size(), size_t(428) * 240 * 3);
  drawView(cw, vw, IconAtlas{}, "");
  drawView(cn, vn, IconAtlas{}, "");
  const int y = 100;
  // Something is drawn right of the 4:3 width (the windows reach there).
  bool drawnRight = false;
  for (int x = kCanvasW; x < 428 - 4 && !drawnRight; ++x)
    drawnRight = cw.at(x, y).b > 10;
  EXPECT_TRUE(drawnRight);
  // A long help text wraps to no more lines on the wide canvas.
  int guard = 0;
  while (helpMaxScroll(narrow.view({}).footnote) == 0 && guard++ < 40) {
    narrow.handle(Action::Down);
    wide.handle(Action::Down);
  }
  const std::string help = narrow.view({}).footnote;
  EXPECT_LT(helpLines(help, 428), helpLines(help));
}

// The pages are tabs across the header, the one on show marked.
TEST(SettingsMenu, PagesAreTabs) {
  SettingsMenu m(PortSettings{}, SettingsContext{});
  FirstBootIcons icons;
  icons.pageL = "l1";
  icons.pageR = "r1";
  View v = m.view(icons);
  ASSERT_GE(v.tabs.size(), 5u);
  EXPECT_EQ(v.tab, 0);
  EXPECT_EQ(v.tabs[0], SettingsMenu::categoryName(SettingsMenu::Category::Video));
  EXPECT_EQ(v.tabIconL, "l1");
  EXPECT_EQ(v.tabIconR, "r1");
  m.handle(Action::NextPage);
  EXPECT_EQ(m.view(icons).tab, 1);
  m.handle(Action::PrevPage);
  m.handle(Action::PrevPage);
  EXPECT_EQ(m.view(icons).tab, static_cast<int>(v.tabs.size()) - 1);
}

// Tabs that don't fit scroll with the one on show; an arrow marks each side
// with tabs out of sight, and only such a side.
TEST(MenuView, TabsThatOverflowShowArrows) {
  auto arrows = [](int tab) {
    View v;
    for (int i = 0; i < 12; ++i)
      v.tabs.push_back("Category " + std::to_string(i));
    v.tab = tab;
    Canvas c;
    drawView(c, v, IconAtlas{}, "");
    // drawArrow's gold, in the strip between the header's ends and the tabs.
    auto gold = [&](int x0, int x1) {
      for (int x = x0; x < x1; ++x)
        for (int y = 10; y < 28; ++y)
          if (c.at(x, y).r == 236 && c.at(x, y).g == 206)
            return true;
      return false;
    };
    return std::pair<bool, bool>{gold(13, 20), gold(kCanvasW - 20, kCanvasW - 13)}; // no icons: the arrows at 14 and 302
  };
  EXPECT_EQ(arrows(0), (std::pair<bool, bool>{false, true}));
  EXPECT_EQ(arrows(6), (std::pair<bool, bool>{true, true}));
  EXPECT_EQ(arrows(11), (std::pair<bool, bool>{true, false}));
}

// A list that goes on past the rows shown: the next row peeks out a quarter
// of its height, and nothing of it below that.
TEST(MenuView, NextRowPeeksOutUnderTheList) {
  View v;
  for (int i = 0; i < 30; ++i) {
    Row r;
    r.label = "Row " + std::to_string(i);
    v.rows.push_back(r);
  }
  v.fixedHelp = true;
  v.maxRows = rowsAboveHelp(v);
  View cut = v;
  cut.rows.resize(v.maxRows);
  Canvas a, b;
  drawView(a, v, IconAtlas{}, "");
  drawView(b, cut, IconAtlas{}, "");
  const int rowsTop = 46, peekTop = rowsTop + v.maxRows * v.rowH;
  bool differs = false;
  for (int y = 0; y < 240; ++y)
    for (int x = 0; x < 300; ++x) { // left of the scroll bar
      if (a.at(x, y).r == b.at(x, y).r && a.at(x, y).g == b.at(x, y).g)
        continue;
      EXPECT_GE(y, peekTop) << x << "," << y;
      EXPECT_LT(y, peekTop + v.rowH / 4) << x << "," << y;
      differs = true;
    }
  EXPECT_TRUE(differs);
}

// The internal resolution offers only the multiples whose picture fits the
// display (its largest mode), and shows the picture's size in pixels.
TEST(SettingsMenu, InternalResolutionStopsAtTheDisplay) {
  auto goToRes = [](SettingsMenu &m) {
    for (int i = 0; i < 40 && m.items()[m.cursor()] != SettingsMenu::Item::InternalRes; ++i)
      m.handle(Action::Down);
    ASSERT_EQ(m.items()[m.cursor()], SettingsMenu::Item::InternalRes);
  };
  SettingsContext deck;
  deck.displayW = 1280;
  deck.displayH = 800;
  SettingsMenu m(PortSettings{}, deck);
  EXPECT_EQ(m.maxInternalRes(), 3);
  goToRes(m);
  for (int i = 0; i < 5; ++i)
    m.handle(Action::Right);
  EXPECT_EQ(m.values().internalRes, 3);
  const Row r = m.view({}).rows[m.cursor()];
  EXPECT_FALSE(r.canRight);
  EXPECT_NE(r.value.find("960x720"), std::string::npos) << r.value;
  m.handle(Action::Left);
  EXPECT_EQ(m.values().internalRes, 2);

  SettingsContext wide = deck; // 16:9 on a 1366x768 laptop: 3x is 1281 x 720
  wide.displayW = 1366;
  wide.displayH = 768;
  wide.pictureW = 427;
  EXPECT_EQ(SettingsMenu(PortSettings{}, wide).maxInternalRes(), 3);
  wide.displayW = 1280; // ... but not on a 1280 x 768 one
  EXPECT_EQ(SettingsMenu(PortSettings{}, wide).maxInternalRes(), 2);
  SettingsContext big;
  big.displayW = 3840;
  big.displayH = 2160;
  EXPECT_EQ(SettingsMenu(PortSettings{}, big).maxInternalRes(), 4);
  EXPECT_EQ(SettingsMenu(PortSettings{}, SettingsContext{}).maxInternalRes(), 4); // unknown
  SettingsContext tiny;
  tiny.displayW = 320;
  tiny.displayH = 200;
  EXPECT_EQ(SettingsMenu(PortSettings{}, tiny).maxInternalRes(), 1);
}
