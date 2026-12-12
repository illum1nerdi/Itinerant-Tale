// The second screen (runtime/ui/second_screen.h): ARM parsing, the mode
// setting, tab hit-testing and drawing. PS1_SECOND_SCREEN_SHOT=<dir> also
// writes the drawn pages as PNGs (made-up rooms and weapon, no game data),
// for looking at the layout without a disc.

#include "runtime/debug/bug_report.h"
#include "runtime/ui/second_screen.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace ps1::ui;

namespace {

void put16(std::vector<uint8_t> &d, int v) {
  d.push_back(static_cast<uint8_t>(v & 0xFF));
  d.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}
void put32(std::vector<uint8_t> &d, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    d.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

// A box room from (x0, z0) to (x1, z1): 4 vertices, one quad, 4 lines.
std::vector<uint8_t> boxRoom(int x0, int z0, int x1, int z1, int y = 0) {
  std::vector<uint8_t> d;
  put32(d, 4);
  const int xs[4] = {x0, x1, x0, x1}, zs[4] = {z0, z0, z1, z1};
  for (int i = 0; i < 4; ++i) {
    put16(d, xs[i]);
    put16(d, y);
    put16(d, zs[i]);
    put16(d, 0);
  }
  put32(d, 0); // triangles
  put32(d, 1); // one quad, corners round the edge (as the ARM files store them)
  d.insert(d.end(), {0, 1, 3, 2});
  put32(d, 4); // lines
  for (auto [a, b] : {std::pair{0, 1}, {1, 3}, {3, 2}, {2, 0}})
    d.insert(d.end(), {static_cast<uint8_t>(a), static_cast<uint8_t>(b), 0, 0});
  return d;
}

struct TestRoom {
  int zone, map, x0, z0, x1, z1;
};

std::vector<uint8_t> makeArm(const std::vector<TestRoom> &rooms) {
  std::vector<std::vector<uint8_t>> data;
  for (const auto &r : rooms)
    data.push_back(boxRoom(r.x0, r.z0, r.x1, r.z1));
  std::vector<uint8_t> d;
  put32(d, static_cast<uint32_t>(rooms.size()));
  for (size_t i = 0; i < rooms.size(); ++i) {
    put32(d, 0);
    put32(d, static_cast<uint32_t>(data[i].size()));
    put16(d, rooms[i].zone);
    put16(d, rooms[i].map);
  }
  for (const auto &b : data)
    d.insert(d.end(), b.begin(), b.end());
  for (size_t i = 0; i < rooms.size(); ++i) {
    // Name "Ab" in game text (A = 10, b = 37), then the terminator.
    std::vector<uint8_t> name(32, 0);
    name[0] = 10, name[1] = 37, name[2] = 0xE7;
    d.insert(d.end(), name.begin(), name.end());
    put16(d, -1);
    put16(d, -1);
  }
  return d;
}

const std::vector<TestRoom> kRooms = {
    {9, 1, -40, -20, 0, 20}, {9, 2, 0, -8, 30, 8}, {9, 3, 30, -30, 60, 30}, {9, 4, 60, -6, 80, 6}};

SecondScreenState sampleState() {
  SecondScreenState s;
  s.inGame = true;
  s.hp = 214, s.hpMax = 260, s.mp = 58, s.mpMax = 90, s.risk = 37;
  s.zone = 9, s.map = 2;
  s.areaName = "Test Area";
  s.roomName = "The Second Room";
  s.visited = {true, true, true, false};
  auto &w = s.weapon;
  w.valid = true;
  w.name = "Hunter's Blade";
  w.category = 2, w.damageType = 2, w.risk = 2;
  w.dp = 41, w.dpMax = 50, w.pp = 12, w.ppMax = 50;
  w.str = 14, w.intel = -2, w.agl = 0;
  w.classes = {18, 6, -9, 0, 3, -4};
  w.affinities = {12, 0, 25, -10, 0, 4, -20};
  return s;
}

void maybeShoot(const Canvas &c, const std::string &name) {
  const char *dir = std::getenv("PS1_SECOND_SCREEN_SHOT");
  if (!dir || !*dir)
    return;
  const auto png = ps1::debug::encodePng(c.rgb.data(), c.w, c.h);
  std::ofstream(std::string(dir) + "/" + name + ".png", std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
}

bool anyColor(const Canvas &c, int x, int y, int w, int h, Rgb col) {
  for (int yy = y; yy < y + h; ++yy)
    for (int xx = x; xx < x + w; ++xx) {
      const Rgb p = c.at(xx, yy);
      if (p.r == col.r && p.g == col.g && p.b == col.b)
        return true;
    }
  return false;
}

// A pixel of another room's floor: Gouraud blue (0, 64, 128) fogged, drawn
// opaque (red stays 0; the window behind has some red).
bool anyBlueFloor(const Canvas &c) {
  for (int y = 80; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) {
      const Rgb p = c.at(x, y);
      if (p.r == 0 && p.b >= 40 && p.b + 4 >= 2 * p.g)
        return true;
    }
  return false;
}

} // namespace

TEST(SecondScreen, ModeNames) {
  DualScreenMode m{};
  EXPECT_TRUE(parseDualScreenMode("WINDOW", m));
  EXPECT_EQ(m, DualScreenMode::Window);
  EXPECT_TRUE(parseDualScreenMode("on", m));
  EXPECT_EQ(m, DualScreenMode::Auto);
  EXPECT_TRUE(parseDualScreenMode("0", m));
  EXPECT_EQ(m, DualScreenMode::Off);
  EXPECT_FALSE(parseDualScreenMode("sideways", m));
  for (int i = 0; i < static_cast<int>(DualScreenMode::Count); ++i) {
    DualScreenMode back{};
    ASSERT_TRUE(parseDualScreenMode(dualScreenModeName(static_cast<DualScreenMode>(i)), back));
    EXPECT_EQ(static_cast<int>(back), i);
  }
}

TEST(SecondScreen, ParsesArmRooms) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  EXPECT_EQ(map.scene, 7);
  ASSERT_EQ(map.rooms.size(), 4u);
  EXPECT_EQ(map.rooms[1].zone, 9);
  EXPECT_EQ(map.rooms[1].map, 2);
  EXPECT_EQ(map.rooms[1].verts.size(), 4u);
  EXPECT_EQ(map.rooms[1].quads.size(), 1u);
  EXPECT_EQ(map.rooms[1].lines.size(), 4u);
  EXPECT_EQ(map.rooms[1].verts[3][0], 30);
  EXPECT_EQ(map.rooms[1].verts[3][2], 8);
  EXPECT_EQ(map.rooms[0].name, "Ab");
  EXPECT_EQ(map.rooms[1].quads[0], (std::array<uint8_t, 4>{0, 1, 3, 2}));
}

TEST(SecondScreen, RejectsBadArm) {
  AreaMap map;
  EXPECT_FALSE(parseArmScene({}, 1, map));
  auto arm = makeArm(kRooms);
  arm.resize(30); // the room data is cut off
  EXPECT_FALSE(parseArmScene(arm, 1, map));
  EXPECT_TRUE(map.rooms.empty());
  // A vertex index past the room's vertices is dropped, not read.
  auto bad = makeArm({{1, 1, 0, 0, 10, 10}});
  const size_t quad = 4 + 12 + 4 + 4 * 8 + 4 + 4;
  bad[quad + 2] = 9;
  ASSERT_TRUE(parseArmScene(bad, 1, map));
  EXPECT_TRUE(map.rooms[0].quads.empty());
}

TEST(SecondScreen, CanvasSizeFollowsTheDisplay) {
  EXPECT_EQ(secondScreenCanvasSize(1240, 1080), (std::array<int, 2>{320, 279}));
  EXPECT_EQ(secondScreenCanvasSize(1920, 1080), (std::array<int, 2>{320, 200}));
  EXPECT_EQ(secondScreenCanvasSize(640, 480), (std::array<int, 2>{320, 240}));
  EXPECT_EQ(secondScreenCanvasSize(0, 0), (std::array<int, 2>{320, 240}));
}

TEST(SecondScreen, TabsSwapPages) {
  EXPECT_EQ(nextSecondScreenPage(SecondScreenPage::Map), SecondScreenPage::Weapon);
  EXPECT_EQ(nextSecondScreenPage(SecondScreenPage::Weapon), SecondScreenPage::Bestiary);
  EXPECT_EQ(nextSecondScreenPage(SecondScreenPage::Bestiary), SecondScreenPage::Map);
  // Three square tabs, 34 px, 6 apart, centred along the top (y 4..37):
  // Map at x 103..136, Weapon at 143..176, Bestiary at 183..216.
  EXPECT_EQ(secondScreenTabAt(320, 240, 110, 20), SecondScreenPage::Map);
  EXPECT_EQ(secondScreenTabAt(320, 240, 136, 37), SecondScreenPage::Map);
  EXPECT_EQ(secondScreenTabAt(320, 240, 150, 10), SecondScreenPage::Weapon);
  EXPECT_EQ(secondScreenTabAt(320, 240, 200, 20), SecondScreenPage::Bestiary);
  EXPECT_EQ(secondScreenTabAt(320, 240, 140, 20), SecondScreenPage::Count); // the gap
  EXPECT_EQ(secondScreenTabAt(320, 240, 110, 3), SecondScreenPage::Count);
  EXPECT_EQ(secondScreenTabAt(320, 240, 110, 38), SecondScreenPage::Count);
  EXPECT_EQ(secondScreenTabAt(320, 240, 40, 20), SecondScreenPage::Count);
}

TEST(SecondScreen, DrawsMapWithCurrentRoom) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  const auto s = sampleState();
  for (auto [w, h] : {std::pair{320, 240}, {320, 279}, {320, 200}}) {
    Canvas c;
    c.w = w, c.h = h;
    c.rgb.assign(static_cast<size_t>(w) * h * 3, 0);
    drawSecondScreen(c, s, &map, SecondScreenPage::Map);
    // The current room's outline and another room's floor are both drawn.
    EXPECT_TRUE(anyColor(c, 0, 80, w, h - 80, {0, 255, 128})) << w << "x" << h;
    EXPECT_TRUE(anyBlueFloor(c)) << w << "x" << h;
    maybeShoot(c, "second_screen_map_" + std::to_string(h));
  }
}

TEST(SecondScreen, UnvisitedRoomsStayHidden) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  auto s = sampleState();
  s.visited = {false, false, false, false};
  Canvas c;
  drawSecondScreen(c, s, &map, SecondScreenPage::Map);
  EXPECT_TRUE(anyColor(c, 0, 80, c.w, c.h - 80, {0, 255, 128})); // the current room
  // Nothing else: the same picture as a scene holding only the current room.
  AreaMap only = map;
  only.rooms.erase(std::remove_if(only.rooms.begin(), only.rooms.end(),
                                  [&](const MapRoom &r) {
                                    return !(r.zone == s.zone && r.map == s.map);
                                  }),
                   only.rooms.end());
  ASSERT_EQ(only.rooms.size(), 1u);
  auto s1 = s;
  s1.visited = {false};
  Canvas ref;
  drawSecondScreen(ref, s1, &only, SecondScreenPage::Map);
  EXPECT_EQ(c.rgb, ref.rgb);
}

TEST(SecondScreen, DrawsWeaponPage) {
  const auto s = sampleState();
  Canvas c;
  drawSecondScreen(c, s, nullptr, SecondScreenPage::Weapon);
  // Plus and minus values are drawn in their colours.
  EXPECT_TRUE(anyColor(c, 0, 120, c.w, c.h - 120, {48, 224, 208}));
  EXPECT_TRUE(anyColor(c, 0, 120, c.w, c.h - 120, {220, 120, 159}));
  maybeShoot(c, "second_screen_weapon_240");
  Canvas tall;
  tall.h = 279;
  tall.rgb.assign(static_cast<size_t>(tall.w) * tall.h * 3, 0);
  drawSecondScreen(tall, s, nullptr, SecondScreenPage::Weapon);
  maybeShoot(tall, "second_screen_weapon_279");
}

// Two kinds of enemy in the room: one Analyzed, one not.
SecondScreenState roomWithEnemies() {
  auto s = sampleState();
  RoomEnemy a;
  a.name = "Test Goblin";
  a.entry = 4;
  a.revealed = true;
  a.enemyClass = 1;
  a.hp = 40, a.hpMax = 96, a.mp = 0, a.mpMax = 0, a.str = 51, a.intel = 30, a.agl = 44;
  a.description = "A made-up creature that lives only in this unit test.";
  RoomEnemy b;
  b.name = "Test Wraith";
  b.entry = 9;
  b.revealed = false;
  b.enemyClass = 3;
  b.hp = 120, b.hpMax = 120, b.mp = 30, b.mpMax = 30, b.str = 66, b.intel = 70, b.agl = 50;
  s.enemies = {a, b};
  return s;
}

TEST(SecondScreen, BestiaryPageShowsTheRoomsEnemies) {
  const auto s = roomWithEnemies();
  Canvas c;
  drawSecondScreen(c, s, nullptr, SecondScreenPage::Bestiary, nullptr, 0);
  EXPECT_TRUE(anyColor(c, 0, 80, c.w, c.h - 80, {64, 200, 112})) << "HP bar of an Analyzed kind";
  maybeShoot(c, "second_screen_bestiary_revealed");
  Canvas hidden;
  drawSecondScreen(hidden, s, nullptr, SecondScreenPage::Bestiary, nullptr, 1);
  EXPECT_FALSE(anyColor(hidden, 0, 80, hidden.w, hidden.h - 80, {64, 200, 112}))
      << "no stats until Analyzed";
  maybeShoot(hidden, "second_screen_bestiary_hidden");
  // Index past the end wraps.
  Canvas wrapped;
  drawSecondScreen(wrapped, s, nullptr, SecondScreenPage::Bestiary, nullptr, 2);
  EXPECT_EQ(wrapped.rgb, c.rgb);
}

TEST(SecondScreen, BestiaryArrowsStepAndWrap) {
  EXPECT_EQ(secondScreenArrowAt(320, 240, 10, 70), -1);
  EXPECT_EQ(secondScreenArrowAt(320, 240, 310, 70), 1);
  EXPECT_EQ(secondScreenArrowAt(320, 240, 160, 70), 0);
  EXPECT_EQ(secondScreenArrowAt(320, 240, 10, 200), 0);
  EXPECT_EQ(secondScreenArrowAt(320, 240, 10, 20), 0); // that's the tabs row
  EXPECT_EQ(stepRoomEnemy(0, 1, 3), 1);
  EXPECT_EQ(stepRoomEnemy(2, 1, 3), 0);
  EXPECT_EQ(stepRoomEnemy(0, -1, 3), 2);
  EXPECT_EQ(stepRoomEnemy(5, 0, 0), 0);
}

// No HP / MP / RISK on the second screen (the HUD has them): the status
// colours never appear, on either page.
TEST(SecondScreen, NoStatusBars) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  const auto s = sampleState();
  for (auto page : {SecondScreenPage::Map, SecondScreenPage::Weapon}) {
    Canvas c;
    drawSecondScreen(c, s, &map, page);
    for (int y = 0; y < c.h; ++y)
      for (int x = 0; x < c.w; ++x) {
        const Rgb p = c.at(x, y);
        ASSERT_FALSE(p.r == 64 && p.g == 200 && p.b == 112) << x << "," << y; // HP bar
      }
  }
}

TEST(SecondScreen, NotInGame) {
  SecondScreenState s;
  Canvas c;
  drawSecondScreen(c, s, nullptr, SecondScreenPage::Map);
  drawSecondScreen(c, s, nullptr, SecondScreenPage::Weapon);
  drawSecondScreen(c, s, nullptr, SecondScreenPage::Bestiary);
  maybeShoot(c, "second_screen_idle");
}

// A quad room is filled all over (a wrong split leaves a triangle unfilled).
TEST(SecondScreen, QuadRoomHasNoHole) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm({{1, 1, 0, 0, 40, 30}}), 1, map));
  SecondScreenState s;
  s.inGame = true;
  s.hpMax = 1;
  s.zone = 1, s.map = 1;
  Canvas c;
  drawSecondScreen(c, s, &map, SecondScreenPage::Map);
  // The solid outline's bounding box; inside it (a few pixels in, past the
  // glow) every pixel is the room's green floor.
  int x0 = c.w, x1 = -1, y0 = c.h, y1 = -1;
  for (int y = 80; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) {
      const Rgb p = c.at(x, y);
      if (p.r == 0 && p.g > 200 && p.b > 60 && p.b < 140)
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
  ASSERT_LT(x0 + 20, x1);
  ASSERT_LT(y0 + 20, y1);
  // The room is a trapezoid in this view: test the middle third of each row.
  for (int y = y0 + (y1 - y0) / 3; y < y1 - (y1 - y0) / 3; ++y)
    for (int x = x0 + (x1 - x0) / 3; x < x1 - (x1 - x0) / 3; ++x) {
      const Rgb p = c.at(x, y);
      ASSERT_TRUE(p.r == 0 && p.g > p.b && p.g > 40) << x << "," << y;
    }
  maybeShoot(c, "second_screen_quad");
}

// The map turns with the field camera: a half turn mirrors it left-right.
TEST(SecondScreen, MapFollowsTheCamera) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  auto s = sampleState();
  Canvas a, b;
  s.cameraYaw = 0;
  drawSecondScreen(a, s, &map, SecondScreenPage::Map);
  s.cameraYaw = 1024;
  drawSecondScreen(b, s, &map, SecondScreenPage::Map);
  EXPECT_NE(a.rgb, b.rgb);
  maybeShoot(b, "second_screen_map_turned");
}

TEST(SecondScreen, AshleyMarkerOnTheCurrentRoom) {
  AreaMap map;
  ASSERT_TRUE(parseArmScene(makeArm(kRooms), 7, map));
  auto s = sampleState();
  s.hasPos = true;
  s.posX = s.posZ = 4 * 128; // the middle of an 8 x 8 tile room
  Canvas none;
  drawSecondScreen(none, s, &map, SecondScreenPage::Map);
  EXPECT_FALSE(anyColor(none, 0, 0, none.w, none.h, {255, 224, 80})); // grid unknown
  s.tilesW = s.tilesH = 8;
  Canvas c;
  drawSecondScreen(c, s, &map, SecondScreenPage::Map);
  EXPECT_TRUE(anyColor(c, 0, 0, c.w, c.h, {255, 224, 80}));
  maybeShoot(c, "second_screen_map_ashley");
}
