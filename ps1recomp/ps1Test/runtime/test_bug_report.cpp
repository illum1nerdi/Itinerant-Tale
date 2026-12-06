// Gameplay bug reports (runtime/debug/bug_report.h): the pure parts and the
// folder a report writes.
#include <gtest/gtest.h>
#include <runtime/debug/bug_report.h>
#include <runtime/input/input.h>

#include <fmt/format.h>

#include <chrono>
#include <fstream>
#include <iterator>

using namespace ps1::debug;
namespace fs = std::filesystem;

namespace {

uint16_t held(uint16_t buttons) { return static_cast<uint16_t>(~buttons); }

std::string slurp(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

fs::path freshDir(const char *name) {
  const fs::path d = fs::temp_directory_path() /
                     fmt::format("ps1_bugreport_{}_{}", name,
                                 std::chrono::steady_clock::now().time_since_epoch().count());
  fs::remove_all(d);
  return d;
}

} // namespace

TEST(Ring, KeepsTheNewestItemsOldestFirst) {
  Ring<int> r(3);
  EXPECT_TRUE(r.empty());
  r.push(1);
  r.push(2);
  EXPECT_EQ(r.items(), (std::vector<int>{1, 2}));
  r.push(3);
  r.push(4);
  r.push(5);
  EXPECT_EQ(r.size(), 3u);
  EXPECT_EQ(r.items(), (std::vector<int>{3, 4, 5}));
  EXPECT_EQ(r.at(0), 3);
  EXPECT_EQ(r.at(2), 5);
  r.clear();
  EXPECT_TRUE(r.empty());
  r.push(6);
  EXPECT_EQ(r.items(), (std::vector<int>{6}));
}

TEST(Ring, ZeroCapacityHoldsNothing) {
  Ring<int> r(0);
  r.push(1);
  EXPECT_TRUE(r.empty());
}

TEST(PadLog, RecordsChangesOnly) {
  PadLog log;
  log.record(10, 0xFFFF, 0xFFFF);
  log.record(11, 0xFFFF, 0xFFFF);
  log.record(12, held(ps1::input::BTN_CROSS), 0xFFFF);
  log.record(13, held(ps1::input::BTN_CROSS), 0xFFFF);
  log.record(20, 0xFFFF, 0xFFFF);
  ASSERT_EQ(log.changes().size(), 3u);
  EXPECT_EQ(log.changes()[0].vblank, 10u);
  EXPECT_EQ(log.changes()[1].vblank, 12u);
  EXPECT_EQ(log.changes()[2].vblank, 20u);
}

TEST(PadLog, CsvNamesTheHeldButtons) {
  PadLog log;
  log.record(5, 0xFFFF, 0xFFFF);
  log.record(7, held(ps1::input::BTN_CROSS | ps1::input::BTN_UP), held(ps1::input::BTN_START));
  const std::string csv = PadLog::csv(log.changes());
  const std::string upCross =
      ps1::input::BTN_UP < ps1::input::BTN_CROSS ? "up+cross" : "cross+up";
  EXPECT_EQ(csv, "vblank,pad1,pad2,held1,held2\n"
                 "5,FFFF,FFFF,,\n" +
                     fmt::format("7,{:04X},{:04X},{},start\n",
                                 held(ps1::input::BTN_CROSS | ps1::input::BTN_UP),
                                 held(ps1::input::BTN_START), upCross));
}

TEST(BugReportNames, FolderIsTheLocalDateAndTime) {
  std::tm t{};
  t.tm_year = 2026 - 1900;
  t.tm_mon = 11;
  t.tm_mday = 6;
  t.tm_hour = 9;
  t.tm_min = 5;
  t.tm_sec = 7;
  EXPECT_EQ(reportFolderName(t), "2026-12-06_090507");
}

TEST(BugReportNames, ASecondReportInTheSameSecondGetsASuffix) {
  const fs::path root = freshDir("names");
  EXPECT_EQ(uniqueReportDir(root, "x"), root / "x");
  fs::create_directories(root / "x");
  EXPECT_EQ(uniqueReportDir(root, "x"), root / "x-2");
  fs::create_directories(root / "x-2");
  EXPECT_EQ(uniqueReportDir(root, "x"), root / "x-3");
  fs::remove_all(root);
}

TEST(BugReportJson, EscapesAndKeepsOrder) {
  JsonObject o;
  o.str("b", "say \"hi\"\n\\").num("a", 1.5).boolean("c", true).raw("d", "[1,2]");
  EXPECT_EQ(o.text(), "{\n"
                      "  \"b\": \"say \\\"hi\\\"\\n\\\\\",\n"
                      "  \"a\": 1.5,\n"
                      "  \"c\": true,\n"
                      "  \"d\": [1,2]\n"
                      "}\n");
  EXPECT_EQ(jsonEscape(std::string_view("\x01", 1)), "\\u0001");
}

TEST(BugReportPng, WritesAPngWithTheImageSize) {
  std::vector<uint8_t> rgb(320 * 240 * 3, 0x40);
  const auto png = encodePng(rgb.data(), 320, 240);
  ASSERT_GT(png.size(), 33u);
  EXPECT_LT(png.size(), rgb.size() / 10); // a flat picture compresses
  const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  EXPECT_TRUE(std::equal(sig, sig + 8, png.begin()));
  auto be32 = [&](size_t at) {
    return static_cast<uint32_t>(png[at] << 24 | png[at + 1] << 16 | png[at + 2] << 8 |
                                 png[at + 3]);
  };
  EXPECT_EQ(std::string(png.begin() + 12, png.begin() + 16), "IHDR");
  EXPECT_EQ(be32(16), 320u);
  EXPECT_EQ(be32(20), 240u);
  EXPECT_TRUE(encodePng(nullptr, 0, 0).empty());
}

TEST(BugReportWriter, WritesTheWholeFolder) {
  const fs::path root = freshDir("writer");
  BugReportCapture c;
  c.trigger = "script";
  c.vblank = 1234;
  c.wallTime = std::time(nullptr);
  c.info.str("trigger", c.trigger).num("vblank", c.vblank);
  PadLog log;
  log.record(1, 0xFFFF, 0xFFFF);
  log.record(2, held(ps1::input::BTN_START), 0xFFFF);
  c.inputs = log.changes();
  c.current = {1234, 4, 2, std::vector<uint8_t>(4 * 2 * 3, 0x80)};
  c.shots = {{1100, 4, 2, std::vector<uint8_t>(4 * 2 * 3, 0x10)},
             {1160, 4, 2, std::vector<uint8_t>(4 * 2 * 3, 0x20)}};
  c.blobs = {{"ram.bin", std::vector<uint8_t>(16, 0xAB)}};
  c.texts = {{"regs.json", "{}\n"}};

  BugReportWriter w;
  w.setRoot(root);
  bool done = false, okSeen = false;
  fs::path dirSeen;
  w.onDone = [&](bool ok, const fs::path &dir) {
    done = true;
    okSeen = ok;
    dirSeen = dir;
  };
  ASSERT_TRUE(w.submit(c));
  w.wait();
  ASSERT_TRUE(done);
  EXPECT_TRUE(okSeen);
  ASSERT_FALSE(dirSeen.empty());
  EXPECT_EQ(dirSeen.parent_path(), root);
  for (const char *f : {"report.json", "note.txt", "inputs.csv", "ram.bin", "regs.json",
                        "screen.png", "log_tail.txt", "shots/vblank_0001100.png",
                        "shots/vblank_0001160.png"})
    EXPECT_TRUE(fs::exists(dirSeen / f)) << f;
  EXPECT_NE(slurp(dirSeen / "report.json").find("\"vblank\": 1234"), std::string::npos);
  EXPECT_NE(slurp(dirSeen / "inputs.csv").find(",start,"), std::string::npos);
  EXPECT_NE(slurp(dirSeen / "note.txt").find("What happened"), std::string::npos);
  EXPECT_EQ(fs::file_size(dirSeen / "ram.bin"), 16u);
  EXPECT_FALSE(w.busy());

  // A second report in the same second lands beside the first.
  ASSERT_TRUE(w.submit(c));
  w.wait();
  EXPECT_NE(dirSeen, fs::path{});
  int folders = 0;
  for ([[maybe_unused]] const auto &e : fs::directory_iterator(root))
    ++folders;
  EXPECT_EQ(folders, 2);
  fs::remove_all(root);
}
