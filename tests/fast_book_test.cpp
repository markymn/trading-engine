#include "engine/fast_book.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>
#include <vector>

namespace engine {
namespace {

// Behavior specific to FastBook. Shared matching rules are in order_book_test.cpp.

TEST(FastBook, StaleIdDoesNotAffectOrderReusingItsSlot) {
  FastBook book(0, 1);  // One slot, so the second order must reuse it.
  std::vector<Trade> trades;
  const auto old_order = book.submit({.price = 10, .quantity = 5}, trades);
  ASSERT_TRUE(book.cancel(old_order.id));
  const auto new_order = book.submit({.price = 10, .quantity = 7}, trades);

  EXPECT_NE(old_order.id, new_order.id);
  EXPECT_FALSE(book.cancel(old_order.id));
  EXPECT_EQ(book.modify(old_order.id, 10, 1, trades).id, kInvalidOrderId);
  EXPECT_EQ(book.quantity_at(Side::Buy, 10), 7u);
}

TEST(FastBook, RejectsOrdersWhenFullAndRecovers) {
  FastBook book(0, 2);
  std::vector<Trade> trades;
  const auto first = book.submit({.price = 10, .quantity = 1}, trades);
  book.submit({.price = 11, .quantity = 1}, trades);

  EXPECT_EQ(book.submit({.price = 12, .quantity = 1}, trades).id, kInvalidOrderId);
  EXPECT_TRUE(book.cancel(first.id));
  EXPECT_NE(book.submit({.price = 12, .quantity = 1}, trades).id, kInvalidOrderId);
}

TEST(FastBook, AcceptsOnlyPricesInRange) {
  constexpr Price kMin = -100;
  constexpr Price kMax = kMin + static_cast<Price>(FastBook::kPriceLevels) - 1;
  FastBook book(kMin, 16);
  std::vector<Trade> trades;

  EXPECT_EQ(book.submit({.price = kMin - 1, .quantity = 1}, trades).id, kInvalidOrderId);
  EXPECT_EQ(book.submit({.price = kMax + 1, .quantity = 1}, trades).id, kInvalidOrderId);

  const auto bid = book.submit({.price = kMin, .quantity = 1}, trades);
  book.submit({.price = kMax, .quantity = 1, .side = Side::Sell}, trades);
  EXPECT_EQ(book.best_bid(), kMin);
  EXPECT_EQ(book.best_ask(), kMax);

  // A rejected modify leaves the order unchanged.
  EXPECT_EQ(book.modify(bid.id, kMax + 1, 1, trades).id, kInvalidOrderId);
  EXPECT_EQ(book.quantity_at(Side::Buy, kMin), 1u);
}

TEST(FastBook, ConstructorRejectsInvalidLimits) {
  EXPECT_THROW(FastBook(0, 0), std::invalid_argument);
  EXPECT_THROW(FastBook(0, FastBook::kMaxOrders + 1), std::invalid_argument);
  EXPECT_THROW(FastBook(std::numeric_limits<Price>::max(), 1), std::invalid_argument);
}

}  // namespace
}  // namespace engine
