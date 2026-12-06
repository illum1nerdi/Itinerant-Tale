// Log levels: parsing, per-tag overrides, filtering, line classification.
#include <gtest/gtest.h>

#include <runtime/debug/log_level.h>

using namespace ps1::log;

TEST(LogLevel, ParsesNamesInAnyCase) {
  Level l;
  ASSERT_TRUE(parseLevel("TRACE", l));
  EXPECT_EQ(l, Trace);
  ASSERT_TRUE(parseLevel(" Warning ", l));
  EXPECT_EQ(l, Warn);
  ASSERT_TRUE(parseLevel("error", l));
  EXPECT_EQ(l, Error);
  EXPECT_FALSE(parseLevel("loud", l));
}

TEST(LogLevel, DefaultIsInfoConsoleDebugRing) {
  Filter f;
  EXPECT_FALSE(f.allowsConsole(Debug, "cd"));
  EXPECT_TRUE(f.allowsConsole(Info, "cd"));
  EXPECT_TRUE(f.allowsRing(Debug, "cd"));
  EXPECT_FALSE(f.allowsRing(Trace, "cd"));
  EXPECT_EQ(f.floor(), Debug);
}

TEST(LogLevel, BareLevelSetsTheConsole) {
  Filter f;
  ASSERT_TRUE(f.parse("warn"));
  EXPECT_FALSE(f.allowsConsole(Info, ""));
  EXPECT_TRUE(f.allowsConsole(Warn, ""));
  EXPECT_TRUE(f.allowsRing(Debug, "")) << "the ring keeps DEBUG for bug reports";
  Filter t;
  ASSERT_TRUE(t.parse("trace"));
  EXPECT_TRUE(t.allowsRing(Trace, ""));
}

TEST(LogLevel, TagOverridesMatchByPrefix) {
  Filter f;
  ASSERT_TRUE(f.parse("info,dma=trace,cd=debug"));
  EXPECT_TRUE(f.allowsConsole(Trace, "dma"));
  EXPECT_TRUE(f.allowsConsole(Debug, "cd-trace"));
  EXPECT_FALSE(f.allowsConsole(Trace, "cd-trace"));
  EXPECT_FALSE(f.allowsConsole(Debug, "script"));
  EXPECT_TRUE(f.allowsRing(Trace, "dma"));
  EXPECT_EQ(f.floor(), Trace);
}

TEST(LogLevel, BadSpecReportsAndKeepsEarlierTokens) {
  Filter f;
  std::string err;
  EXPECT_FALSE(f.parse("error,dma=loud", &err));
  EXPECT_FALSE(err.empty());
  EXPECT_EQ(f.console, Error);
  EXPECT_FALSE(f.parse("nonsense"));
}

TEST(LogLevel, TagOfLine) {
  EXPECT_EQ(tagOf("[DMA] Ch6 transfer"), "dma");
  EXPECT_EQ(tagOf("[Frame 300] I_STAT"), "frame");
  EXPECT_EQ(tagOf("[CD-TRACE] #1"), "cd-trace");
  EXPECT_EQ(tagOf("plain text"), "");
}

TEST(LogLevel, ClassifiesTheOlderPrints) {
  EXPECT_EQ(classifyLine("[DMA] Ch6 transfer: sync=1"), Trace);
  EXPECT_EQ(classifyLine("[Frame 300] I_STAT=0x0"), Trace);
  EXPECT_EQ(classifyLine("[CD-TRACE] #3 t=10 cmd 0x02"), Debug);
  EXPECT_EQ(classifyLine("[script] vsync=10 down cross"), Debug);
  EXPECT_EQ(classifyLine("[EVT-DISABLE] id=3"), Debug);
  EXPECT_EQ(classifyLine("[Overlay] loaded 12 at 0x80100000"), Info);
  EXPECT_EQ(classifyLine("WARN: function 'x' missing HLE"), Warn);
  EXPECT_EQ(classifyLine("VSync: timeout"), Warn);
  EXPECT_EQ(classifyLine("[DISPATCH] Unknown target 0x80012345"), Error);
  EXPECT_EQ(classifyLine("[Game] Exception: boom"), Error);
}

TEST(LogLevel, FastPathSkipsDisabledLevels) {
  Filter f; // console info, ring debug
  setFilter(f);
  EXPECT_FALSE(enabled(Trace, "dma"));
  EXPECT_TRUE(enabled(Debug, "cd-trace"));
  Filter g;
  ASSERT_TRUE(g.parse("info,dma=trace"));
  setFilter(g);
  EXPECT_TRUE(enabled(Trace, "dma"));
  EXPECT_FALSE(enabled(Trace, "frame")) << "no override for this tag";
  setFilter(Filter{});
}
