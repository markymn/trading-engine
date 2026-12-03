#include "engine/price_bitmap.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <iterator>
#include <memory>
#include <random>
#include <set>

namespace engine {
namespace {

TEST(PriceBitmap, EmptyHasNoLevels) {
  const auto bitmap = std::make_unique<PriceBitmap>();
  EXPECT_EQ(bitmap->lowest(), PriceBitmap::kNone);
  EXPECT_EQ(bitmap->highest(), PriceBitmap::kNone);
  EXPECT_EQ(bitmap->next_higher(0), PriceBitmap::kNone);
  EXPECT_EQ(bitmap->next_lower(PriceBitmap::kSize - 1), PriceBitmap::kNone);
}

// Compare against std::set, including levels on both sides of word boundaries.
TEST(PriceBitmap, MatchesStdSet) {
  const auto bitmap = std::make_unique<PriceBitmap>();
  std::set<std::uint32_t> expected;
  std::mt19937 random(7);
  const std::uint32_t edges[] = {0, 1, 63, 64, 4095, 4096, 262'079, 262'080, 262'143};

  for (int step = 0; step < 50'000; ++step) {
    const std::uint32_t level = random() % 4 == 0 ? edges[random() % std::size(edges)]
                                                  : random() % PriceBitmap::kSize;
    // Alternate between filling and draining, so it is often sparse or empty.
    const bool draining = (step / 100) % 2 == 1;
    if (draining && !expected.empty()) {
      const auto victim = random() % 2 == 0 ? expected.begin() : std::prev(expected.end());
      bitmap->clear(*victim);
      expected.erase(victim);
    } else {
      bitmap->set(level);
      expected.insert(level);
    }

    const auto none = PriceBitmap::kNone;
    ASSERT_EQ(bitmap->test(level), expected.contains(level));
    ASSERT_EQ(bitmap->lowest(), expected.empty() ? none : *expected.begin());
    ASSERT_EQ(bitmap->highest(), expected.empty() ? none : *expected.rbegin());
    const auto higher = expected.upper_bound(level);
    ASSERT_EQ(bitmap->next_higher(level), higher == expected.end() ? none : *higher);
    const auto lower = expected.lower_bound(level);
    ASSERT_EQ(bitmap->next_lower(level), lower == expected.begin() ? none : *std::prev(lower));
  }
}

}  // namespace
}  // namespace engine
