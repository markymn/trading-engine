#include "engine/types.hpp"

#include <gtest/gtest.h>

namespace engine {
namespace {

TEST(Types, OppositeFlipsSide) {
  EXPECT_EQ(opposite(Side::Buy), Side::Sell);
  EXPECT_EQ(opposite(Side::Sell), Side::Buy);
}

TEST(Types, BuyCrossesAtLimitOrLower) {
  EXPECT_TRUE(crosses(Side::Buy, 1002, 1001));
  EXPECT_TRUE(crosses(Side::Buy, 1002, 1002));
  EXPECT_FALSE(crosses(Side::Buy, 1002, 1003));
}

TEST(Types, SellCrossesAtLimitOrHigher) {
  EXPECT_TRUE(crosses(Side::Sell, 1002, 1003));
  EXPECT_TRUE(crosses(Side::Sell, 1002, 1002));
  EXPECT_FALSE(crosses(Side::Sell, 1002, 1001));
}

TEST(Types, TradesCompareByValue) {
  const Trade a{.maker_id = 1, .taker_id = 2, .price = 1002, .quantity = 100};
  Trade b = a;  // A copy, not a reference to the same object.
  EXPECT_EQ(a, b);

  b.quantity = 50;
  EXPECT_NE(a, b);
}

}  // namespace
}  // namespace engine
