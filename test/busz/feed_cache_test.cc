#include "gtest/gtest.h"

#include "motis/busz/feed_cache.h"

using namespace std::chrono_literals;

TEST(busz, feed_cache) {
  auto const t0 = motis::busz::feed_cache::clock::time_point{};
  auto c = motis::busz::feed_cache{.interval_ = 30s};
  EXPECT_TRUE(c.due(t0, 10s));
  EXPECT_FALSE(c.fallback(t0).has_value());

  c.store(t0, "body");
  EXPECT_FALSE(c.due(t0 + 10s, 10s));
  EXPECT_FALSE(c.due(t0 + 20s, 10s));
  EXPECT_TRUE(c.due(t0 + 29s, 10s));  // the third round, a little early
  EXPECT_EQ("body", c.fallback(t0 + 60s));
  EXPECT_FALSE(c.fallback(t0 + 90s).has_value());

  auto every = motis::busz::feed_cache{.interval_ = 10s};
  every.store(t0, "body");
  EXPECT_TRUE(every.due(t0 + 10s, 10s));

  // 15 s in 10 s rounds is every other round, never sooner.
  auto uneven = motis::busz::feed_cache{.interval_ = 15s};
  uneven.store(t0, "body");
  EXPECT_FALSE(uneven.due(t0 + 10s, 10s));
  EXPECT_TRUE(uneven.due(t0 + 20s, 10s));
}
