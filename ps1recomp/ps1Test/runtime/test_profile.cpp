#include "runtime/profile.h"

#include <chrono>
#include <gtest/gtest.h>
#include <thread>

using namespace ps1::prof;

TEST(Profile, OffScopeCostsNothing) {
  g_on = false;
  const uint64_t before = g_ns[Mdec].load();
  {
    Scope s(Mdec);
  }
  EXPECT_EQ(g_ns[Mdec].load(), before);
  EXPECT_EQ(t_depth[Mdec], 0);
}

TEST(Profile, ScopeAccumulatesAndNestedCountsOnce) {
  g_on = true;
  const uint64_t before = g_ns[Idle].load();
  {
    Scope outer(Idle);
    Scope inner(Idle);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const uint64_t d = g_ns[Idle].load() - before;
  EXPECT_GE(d, 4'000'000u);
  EXPECT_LT(d, 40'000'000u); // not doubled by the inner scope
  EXPECT_EQ(t_depth[Idle], 0);
  g_on = false;
}

TEST(Profile, OnVBlankIsHarmlessWhenOff) {
  g_on = false;
  onVBlank(1, 0, 1);
  onVBlank(2, 0, 1);
}
