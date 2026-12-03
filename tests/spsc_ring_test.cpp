#include "engine/spsc_ring.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>

namespace engine {
namespace {

TEST(SpscRing, IsFirstInFirstOutAndReportsFullAndEmpty) {
  SpscRing<int, 4> ring;
  int value = 0;
  EXPECT_FALSE(ring.try_pop(value));

  // Several rounds, so the positions wrap around the end of the buffer.
  for (int round = 0; round < 5; ++round) {
    for (int i = 0; i < 4; ++i) EXPECT_TRUE(ring.try_push(round * 10 + i));
    EXPECT_FALSE(ring.try_push(99));
    for (int i = 0; i < 4; ++i) {
      ASSERT_TRUE(ring.try_pop(value));
      EXPECT_EQ(value, round * 10 + i);
    }
    EXPECT_FALSE(ring.try_pop(value));
  }
}

// A small ring is often full or empty, which is where mistakes would show.
TEST(SpscRing, TransfersEverythingInOrderBetweenThreads) {
  // Two fields, so a half-written item would be noticed.
  struct Item {
    std::uint64_t value;
    std::uint64_t inverted;
  };
  constexpr std::uint64_t kCount = 500'000;
  SpscRing<Item, 16> ring;

  std::thread producer([&] {
    for (std::uint64_t i = 0; i < kCount; ++i) ring.push({i, ~i});
  });
  std::uint64_t errors = 0;
  Item item{};
  for (std::uint64_t i = 0; i < kCount; ++i) {
    ring.pop(item);
    if (item.value != i || item.inverted != ~i) ++errors;
  }
  producer.join();

  EXPECT_EQ(errors, 0u);
  EXPECT_FALSE(ring.try_pop(item));
}

}  // namespace
}  // namespace engine
