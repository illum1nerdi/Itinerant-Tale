// LogRing: the in-RAM log behind last_played.log (runtime/debug/log_ring.h).
#include <gtest/gtest.h>

#include <runtime/debug/log_ring.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using ps1::debug::LogRing;

TEST(LogRing, KeepsEverythingBelowCapacity) {
  LogRing r(64);
  r.append("hello\n");
  r.append(std::string("world\n"));
  EXPECT_EQ(r.snapshot(), "hello\nworld\n");
  EXPECT_EQ(r.totalBytes(), 12u);
}

TEST(LogRing, WrapsAndKeepsTheNewestWholeLines) {
  LogRing r(16);
  for (int i = 0; i < 10; ++i)
    r.append("line" + std::to_string(i) + "\n"); // 6 bytes each
  const std::string s = r.snapshot();
  EXPECT_LE(s.size(), 16u);
  EXPECT_EQ(s.substr(s.size() - 6), "line9\n");
  EXPECT_EQ(s.rfind("line", 0), 0u) << "partial first line must be dropped: " << s;
  EXPECT_EQ(r.totalBytes(), 60u);
}

TEST(LogRing, OversizedAppendKeepsTheTail) {
  LogRing r(8);
  r.append("aaaa\nbbbb\ncccc\n");
  const auto seg = r.segments();
  EXPECT_EQ(std::string(seg.a, seg.na) + std::string(seg.b, seg.nb), "bb\ncccc\n");
  EXPECT_EQ(seg.dropped, 7u);
}

TEST(LogRing, SnapshotLimitReturnsTheEnd) {
  LogRing r(100);
  r.append("one\ntwo\nthree\n");
  EXPECT_EQ(r.snapshot(6), "three\n");
  EXPECT_EQ(r.snapshot(9), "three\n"); // "wo\nthree\n" starts mid-line: partial dropped
  EXPECT_EQ(r.snapshot(100), "one\ntwo\nthree\n");
}

TEST(LogRing, ConcurrentWritersLoseNothingBelowCapacity) {
  LogRing r(1u << 20);
  constexpr int kThreads = 6, kLines = 2000;
  std::vector<std::thread> ts;
  for (int t = 0; t < kThreads; ++t)
    ts.emplace_back([&r, t] {
      const std::string line = "T" + std::to_string(t) + " 0123456789\n";
      for (int i = 0; i < kLines; ++i)
        r.append(line);
    });
  for (auto &t : ts)
    t.join();
  const std::string s = r.snapshot();
  std::size_t lines = 0;
  for (std::size_t p = 0; (p = s.find('\n', p)) != std::string::npos; ++p)
    ++lines;
  EXPECT_EQ(lines, static_cast<std::size_t>(kThreads * kLines));
  // Each append is atomic: no line is torn.
  for (std::size_t p = 0; p < s.size();) {
    const std::size_t e = s.find('\n', p);
    const std::string l = s.substr(p, e - p);
    ASSERT_EQ(l.size(), 13u) << l;
    ASSERT_EQ(l.substr(2), " 0123456789") << l;
    p = e + 1;
  }
}

TEST(LogRing, SnapshotWhileWritingSeesWholeLines) {
  LogRing r(4096); // small, so it wraps constantly
  std::atomic<bool> stop{false};
  std::vector<std::thread> ts;
  for (int t = 0; t < 3; ++t)
    ts.emplace_back([&] {
      std::string line = "abcdefghij\n";
      while (!stop.load())
        r.append(line);
    });
  for (int i = 0; i < 300; ++i) {
    const std::string s = r.snapshot();
    ASSERT_EQ(s.size() % 11, 0u);
    for (std::size_t p = 0; p < s.size(); p += 11)
      ASSERT_EQ(s.compare(p, 11, "abcdefghij\n"), 0);
  }
  stop = true;
  for (auto &t : ts)
    t.join();
}
