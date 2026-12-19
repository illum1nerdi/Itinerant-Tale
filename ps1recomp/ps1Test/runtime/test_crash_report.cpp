// Crash reports to GitHub (runtime/debug/crash_report.h): parsing a crash
// log, the signature, redaction, the report text and the issue link.
#include <gtest/gtest.h>
#include <runtime/debug/crash_report.h>

#include <fstream>

using namespace ps1::debug;
namespace fs = std::filesystem;

namespace {

const char *kWinLog =
    "=== last played log | crash: unhandled exception | unix_time=1 uptime=5s ===\n"
    "[boot] disc C:\\Users\\Bob Smith\\Games\\vs.bin\n"
    "[CDREAD] lba=1234 file=MAP/ZONE009.ZND\n"
    "[CRASH] unhandled exception 0xC0000005 (access violation) at 00007FF6ABCD1234 "
    "(address touched 0000000000000010) on thread 4242\n"
    "[CRASH] build abc1234567 windows-x64 stack: +1234 +5678 ?7FFB00001111 +9ABC +DEF0 +1111\n";

const char *kOldLog = "=== last played log | crash: signal ===\n"
                      "line one\n"
                      "[CRASH] fatal signal 11 on thread 99\n";

} // namespace

TEST(CrashReport, ParsesReasonBuildAndStack) {
  const CrashSummary c = parseCrashLog(kWinLog);
  ASSERT_TRUE(c.found);
  EXPECT_EQ(c.build, "abc1234567");
  EXPECT_EQ(c.platform, "windows-x64");
  ASSERT_EQ(c.frames.size(), 6u);
  EXPECT_EQ(c.frames[0], "+1234");
  EXPECT_EQ(c.frames[2], "?7FFB00001111");
  ASSERT_EQ(c.logTail.size(), 2u);
  EXPECT_EQ(c.logTail[1], "[CDREAD] lba=1234 file=MAP/ZONE009.ZND");
  EXPECT_EQ(crashKind(c), "unhandled exception 0xC0000005 (access violation)");
}

TEST(CrashReport, OldLogsWithoutStackStillParse) {
  const CrashSummary c = parseCrashLog(kOldLog);
  ASSERT_TRUE(c.found);
  EXPECT_TRUE(c.frames.empty());
  EXPECT_EQ(crashKind(c), "fatal signal 11");
  EXPECT_FALSE(parseCrashLog("no crash here\n").found);
}

TEST(CrashReport, SignatureIgnoresAddressesAndForeignFrames) {
  CrashSummary a = parseCrashLog(kWinLog);
  CrashSummary b = a;
  b.reason = "unhandled exception 0xC0000005 (access violation) at 00007FF7FFFF0000 "
             "(address touched 0) on thread 1";
  b.frames[2] = "?7FFC12345678"; // a system DLL moved
  EXPECT_EQ(crashSignature(a), crashSignature(b));
  b.frames[0] = "+4321";
  EXPECT_NE(crashSignature(a), crashSignature(b));
  EXPECT_EQ(crashSignature(a).size(), 8u);
}

TEST(CrashReport, RedactsHomeFoldersAndUserNames) {
  const std::string in = "C:\\Users\\Bob Smith\\Games\\vs.bin and c:/users/bob smith/x "
                         "and C:\\Users\\Alice\\y and /home/carol/z and C:\\Users\\Public\\w "
                         "and D:\\stuff\\bsmith\\save";
  const std::string out = redactPersonal(in, {"C:\\Users\\Bob Smith"}, "bsmith");
  EXPECT_EQ(out.find("Bob"), std::string::npos) << out;
  EXPECT_EQ(out.find("bob"), std::string::npos) << out;
  EXPECT_EQ(out.find("Alice"), std::string::npos) << out;
  EXPECT_EQ(out.find("carol"), std::string::npos) << out;
  EXPECT_EQ(out.find("bsmith"), std::string::npos) << out;
  EXPECT_NE(out.find("~\\Games\\vs.bin"), std::string::npos) << out;
  EXPECT_NE(out.find("Public"), std::string::npos) << out;
  // A longer name that starts with the home folder's is not cut in half.
  EXPECT_EQ(redactPersonal("/home/bobby/x", {"/home/bob"}, ""), "/home/<user>/x");
}

TEST(CrashReport, MarkdownHasTheSectionsAndNoBrokenFences) {
  CrashFiles f;
  f.log = kWinLog;
  f.stateCsv = "vblank,zone,room\n100,9,3\n101,9,4\n";
  f.eventsLog = "100 [warn] one\n101 [warn] ```two```\n";
  f.inputsTxt = "60:cross/2";
  const CrashSummary c = parseCrashLog(f.log);
  const std::string md = crashReportMarkdown(c, f);
  EXPECT_NE(md.find("**Build:** abc1234567 (windows-x64)"), std::string::npos) << md;
  EXPECT_NE(md.find("+1234 +5678"), std::string::npos);
  EXPECT_NE(md.find("101,9,4"), std::string::npos);
  EXPECT_EQ(md.find("100,9,3"), std::string::npos); // only the last row
  EXPECT_NE(md.find("60:cross/2"), std::string::npos);
  std::size_t fences = 0;
  for (std::size_t p = 0; (p = md.find("```", p)) != std::string::npos; p += 3)
    ++fences;
  EXPECT_EQ(fences % 2, 0u) << md;
}

TEST(CrashReport, IssueUrlFitsAndShrinks) {
  CrashFiles f;
  f.log = kWinLog;
  for (int i = 0; i < 400; ++i)
    f.eventsLog += "event line with some text " + std::to_string(i) + "\n";
  const CrashSummary c = parseCrashLog(f.log);
  bool trimmed = false;
  const std::string url = crashIssueUrl(c, f, kCrashIssueUrlMax, &trimmed);
  EXPECT_LE(url.size(), kCrashIssueUrlMax);
  EXPECT_EQ(url.rfind("https://github.com/illum1nerdi/Itinerant-Tale/issues/new?template=crash.yml&title=Crash", 0), 0u) << url;
  EXPECT_NE(url.find("&report="), std::string::npos);
  EXPECT_EQ(url.find(' '), std::string::npos);
  // Tiny limit: still a valid prefix, never a cut %XX.
  const std::string tiny = crashIssueUrl(c, f, 300, &trimmed);
  EXPECT_TRUE(trimmed);
  EXPECT_LE(tiny.size(), 300u);
  const std::size_t pct = tiny.rfind('%');
  if (pct != std::string::npos)
    EXPECT_LE(pct + 3, tiny.size());
  EXPECT_EQ(urlEncode("a b&c/~"), "a%20b%26c%2F~");
}

TEST(CrashReport, UnhandledLogsNewestFirstAndMarking) {
  const fs::path dir = fs::temp_directory_path() / "ps1_test_crash_report";
  fs::remove_all(dir);
  fs::create_directories(dir);
  for (const char *n : {"crash_20261201-100000.log", "crash_20261219-045012.log",
                        "crash_20261219-045012.state.csv", "crash_20261219-045012.events.log", "other.log"})
    std::ofstream(dir / n) << "x\n";
  auto logs = unhandledCrashLogs(dir);
  ASSERT_EQ(logs.size(), 2u);
  EXPECT_EQ(logs[0].filename(), "crash_20261219-045012.log");
  markCrashHandled(logs[0]);
  logs = unhandledCrashLogs(dir);
  ASSERT_EQ(logs.size(), 1u);
  EXPECT_EQ(logs[0].filename(), "crash_20261201-100000.log");
  fs::remove_all(dir);
}

#if !defined(_WIN32) && !defined(__ANDROID__)
#include <runtime/debug/log_ring.h>

#include <csignal>
#include <iterator>

// End to end on POSIX: a real SIGSEGV under the crash handler leaves a crash
// log whose stack line parses, with frames inside our own executable.
TEST(CrashReportDeathTest, RealCrashWritesAParsableStack) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const fs::path dir = fs::temp_directory_path() / "ps1_test_crash_stack";
  fs::remove_all(dir);
  fs::create_directories(dir);
  EXPECT_EXIT(
      {
        LogCaptureOptions o;
        o.dir = dir.string();
        o.forward = false;
        o.ringBytes = 1u << 20;
        startLogCapture(o);
        std::printf("before the crash\n");
        crashForTest("segv");
      },
      ::testing::KilledBySignal(SIGSEGV), "");
  const auto logs = unhandledCrashLogs(dir / "crashes");
  ASSERT_EQ(logs.size(), 1u);
  const CrashFiles f = readCrashFiles(logs[0]);
  const CrashSummary c = parseCrashLog(f.log);
  ASSERT_TRUE(c.found) << f.log;
  EXPECT_NE(c.reason.find("fatal signal 11 (segmentation fault)"), std::string::npos) << c.reason;
  EXPECT_EQ(c.platform, crashPlatformName());
  ASSERT_FALSE(c.frames.empty()) << f.log;
  // The handler's own frames are dropped: the stack starts at the crash site
  // (crashForTest, in our executable).
  EXPECT_EQ(c.frames[0][0], '+') << f.log;
  if (const char *keep = std::getenv("PS1_TEST_KEEP_CRASH"); keep && *keep)
    return;
  std::size_t ours = 0;
  for (const auto &fr : c.frames)
    ours += fr[0] == '+';
  EXPECT_GE(ours, 2u) << f.log;
  fs::remove_all(dir);
}
#endif
