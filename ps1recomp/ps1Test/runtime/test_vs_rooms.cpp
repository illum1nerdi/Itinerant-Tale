// Vagrant Story room data parsers (debug warp): synthetic files only.
#include <gtest/gtest.h>
#include <runtime/debug/vs_rooms.h>

#include <cstring>

namespace vs = ps1::debug::vs;

namespace {
void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
  if (d.size() < at + 4)
    d.resize(at + 4);
  for (int i = 0; i < 4; ++i)
    d[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(std::vector<uint8_t> &d, size_t at, uint16_t v) {
  if (d.size() < at + 2)
    d.resize(at + 2);
  d[at] = static_cast<uint8_t>(v);
  d[at + 1] = static_cast<uint8_t>(v >> 8);
}
} // namespace

TEST(VsRooms, ParsesWarpList) {
  std::vector<vs::WarpSpec> w;
  ASSERT_TRUE(vs::parseWarpList("48:3,0x30:0:12:7", w));
  ASSERT_EQ(w.size(), 2u);
  EXPECT_EQ(w[0].zone, 48);
  EXPECT_EQ(w[0].map, 3);
  EXPECT_EQ(w[0].x, -1);
  EXPECT_EQ(w[1].zone, 48);
  EXPECT_EQ(w[1].x, 12);
  EXPECT_EQ(w[1].z, 7);
  std::vector<vs::WarpSpec> bad;
  EXPECT_FALSE(vs::parseWarpList("48", bad));
  EXPECT_FALSE(vs::parseWarpList("48:1:2", bad));
  EXPECT_FALSE(vs::parseWarpList("48:x", bad));
  EXPECT_FALSE(vs::parseWarpList("48:1:40:0", bad)); // tiles are 0..31
  EXPECT_FALSE(vs::parseWarpList("300:0", bad));
}

TEST(VsRooms, ReadsZndMpdList) {
  std::vector<uint8_t> znd(0x40);
  put32(znd, 0, 0x20); // mpdOffset
  put32(znd, 4, 16);   // two vs_CdFile
  put32(znd, 0x20, 1000);
  put32(znd, 0x24, 5000);
  put32(znd, 0x28, 1003);
  put32(znd, 0x2C, 7000);
  const auto files = vs::zndMpdFiles(znd);
  ASSERT_EQ(files.size(), 2u);
  EXPECT_EQ(files[1].first, 1003u);
  EXPECT_EQ(files[1].second, 7000u);
  put32(znd, 4, 0x1000); // runs past the file: nothing
  EXPECT_TRUE(vs::zndMpdFiles(znd).empty());
}

TEST(VsRooms, ReadsMpdDoorSection) {
  std::vector<uint8_t> mpd(0x20);
  const uint32_t room = 0x20;
  put32(mpd, 0, room);
  put32(mpd, room + 0, 8);   // geometry
  put32(mpd, room + 4, 4);   // collision map
  put32(mpd, room + 8, 4);   // tile map
  put32(mpd, room + 12, 24); // two doors
  mpd.resize(room + 0x60 + 16 + 24);
  const size_t door = room + 0x60 + 16;
  mpd[door + 0] = 48;                                   // zndId
  mpd[door + 1] = 5;                                    // mpdId
  put16(mpd, door + 2, static_cast<uint16_t>(9 | (21 << 5))); // tile 9,21
  put16(mpd, door + 4, static_cast<uint16_t>(3 | (9 << 8)));  // unlockValue 3
  put16(mpd, door + 6, static_cast<uint16_t>(0x123 | (21 << 10)));
  mpd[door + 8] = 2;
  mpd[door + 12] = 49;
  const auto doors = vs::mpdDoors(mpd);
  ASSERT_EQ(doors.size(), 2u);
  EXPECT_EQ(doors[0].zone, 48);
  EXPECT_EQ(doors[0].map, 5);
  EXPECT_EQ(doors[0].x, 9);
  EXPECT_EQ(doors[0].z, 21);
  EXPECT_EQ(doors[0].unlockValue, 3);
  EXPECT_EQ(doors[0].unlockFlag, 0x123);
  EXPECT_EQ(doors[0].doorId, 2);
  EXPECT_EQ(doors[1].zone, 49);
  EXPECT_EQ(doors[0].raw[1], 5);
}

TEST(VsRooms, ReadsSceneRoomsAndNames) {
  std::vector<uint8_t> arm;
  put32(arm, 0, 2);
  put32(arm, 4 + 4, 8); // room 0: 8 bytes of outline
  put16(arm, 4 + 8, 48);
  put16(arm, 4 + 10, 0);
  put32(arm, 16 + 4, 4); // room 1: 4 bytes
  put16(arm, 16 + 8, 48);
  put16(arm, 16 + 10, 1);
  const size_t names = 4 + 24 + 12;
  arm.resize(names + 72, 0);
  // "Ab 1." then the terminator; a two-byte control code first.
  const uint8_t n0[] = {0xFA, 0x06, 10, 37, 0x8F, 1, 0xA0, 0xE7};
  std::memcpy(arm.data() + names, n0, sizeof n0);
  const uint8_t n1[] = {35, 0xE7};
  std::memcpy(arm.data() + names + 36, n1, sizeof n1);
  const auto rooms = vs::sceneRooms(arm, 27);
  ASSERT_EQ(rooms.size(), 2u);
  EXPECT_EQ(rooms[0].scene, 27);
  EXPECT_EQ(rooms[0].zone, 48);
  EXPECT_EQ(rooms[1].map, 1);
  EXPECT_EQ(rooms[0].name, "Ab 1.");
  EXPECT_EQ(rooms[1].name, "Z");
}

TEST(VsRooms, ReadsExitTileAndTileGridSize) {
  std::vector<uint8_t> mpd(0x20);
  const uint32_t room = 0x20;
  put32(mpd, 0, room);
  put32(mpd, room + 0, 8);   // geometry
  put32(mpd, room + 4, 4);   // collision map: u16 width, height
  put32(mpd, room + 8, 4);   // tile map
  put32(mpd, room + 12, 12); // one door
  mpd.resize(room + 0x60 + 16 + 12);
  put16(mpd, room + 0x60 + 8, 16);
  put16(mpd, room + 0x60 + 10, 15);
  const size_t door = room + 0x60 + 16;
  put16(mpd, door + 4, static_cast<uint16_t>(9 << 8));   // exit tile x 9
  put16(mpd, door + 6, static_cast<uint16_t>(13 << 10)); // exit tile z 13
  const auto doors = vs::mpdDoors(mpd);
  ASSERT_EQ(doors.size(), 1u);
  EXPECT_EQ(doors[0].srcX, 9);
  EXPECT_EQ(doors[0].srcZ, 13);
  EXPECT_EQ(vs::mpdTileSize(mpd), std::make_pair(16, 15));
  EXPECT_EQ(vs::mpdTileSize({}), std::make_pair(0, 0));
}

TEST(VsRooms, ExitEdgesRunOppositeToTheTileGrid) {
  // A doorway two tiles wide runs along its edge; low tiles are the scene's +.
  EXPECT_EQ(vs::tileEdge(8, 13, 9, 13, 16, 15), vs::Edge::MinusZ);
  EXPECT_EQ(vs::tileEdge(10, 2, 11, 2, 11, 17), vs::Edge::PlusZ);
  EXPECT_EQ(vs::tileEdge(1, 8, 1, 7, 16, 15), vs::Edge::PlusX);
  EXPECT_EQ(vs::tileEdge(16, 9, 16, 8, 16, 15), vs::Edge::MinusX);
  // One tile: the nearest edge.
  EXPECT_EQ(vs::tileEdge(15, 7, 15, 7, 16, 15), vs::Edge::MinusX);
  EXPECT_EQ(vs::tileEdge(8, 0, 8, 0, 16, 15), vs::Edge::PlusZ);
}

TEST(VsRooms, GroupsDoorRecordsIntoDoorways) {
  auto rec = [](int zone, int map, int sx, int sz, int ax, int az) {
    vs::Door d;
    d.zone = zone, d.map = map, d.srcX = sx, d.srcZ = sz, d.x = ax, d.z = az;
    return d;
  };
  // Snowfly Forest 40:1: four two-tile exits; then a one-tile one.
  const std::vector<vs::Door> doors = {
      rec(40, 0, 7, 1, 8, 14),  rec(40, 0, 8, 1, 9, 14),  rec(40, 2, 16, 9, 0, 8),
      rec(40, 2, 16, 8, 0, 7),  rec(40, 3, 1, 8, 15, 8),  rec(40, 3, 1, 7, 15, 7),
      rec(40, 5, 8, 13, 7, 1),  rec(40, 5, 9, 13, 8, 1),  rec(48, 6, 3, 2, 13, 12)};
  const auto ways = vs::doorways(doors, 16, 15);
  ASSERT_EQ(ways.size(), 5u);
  EXPECT_EQ(ways[0].map, 0);
  EXPECT_EQ(ways[0].edge, vs::Edge::PlusZ);
  EXPECT_DOUBLE_EQ(ways[0].tx, 7.5);
  EXPECT_EQ(ways[1].edge, vs::Edge::MinusX);
  EXPECT_EQ(ways[2].edge, vs::Edge::PlusX);
  EXPECT_EQ(ways[3].edge, vs::Edge::MinusZ);
  EXPECT_EQ(ways[3].arrive[0], 7);
  EXPECT_EQ(ways[3].arrive[2], 8);
  EXPECT_EQ(ways[4].zone, 48);
  EXPECT_EQ(ways[4].arrive[0], 13);
  EXPECT_EQ(ways[4].arrive[2], 13);
}
