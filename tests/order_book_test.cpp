#include "engine/fast_book.hpp"
#include "engine/simple_book.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <vector>

namespace engine {
namespace {

// A typed fixture: every TYPED_TEST runs once per book type, each time with its own
// fresh book and trade list. Inside a template, inherited members need `this->`.
template <typename Book>
class OrderBookTest : public ::testing::Test {
 protected:
  SubmitResult send(Side side, Price price, Quantity quantity, OrderType type = OrderType::Limit) {
    return book.submit({.price = price, .quantity = quantity, .side = side, .type = type}, trades);
  }

  Book book;
  std::vector<Trade> trades;
};

using BookTypes = ::testing::Types<SimpleBook, FastBook>;
TYPED_TEST_SUITE(OrderBookTest, BookTypes);

TYPED_TEST(OrderBookTest, StartsEmpty) {
  EXPECT_EQ(this->book.best_bid(), std::nullopt);
  EXPECT_EQ(this->book.best_ask(), std::nullopt);
  EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(OrderBookTest, NonCrossingOrdersRest) {
  this->send(Side::Buy, 999, 10);
  this->send(Side::Buy, 1000, 20);
  this->send(Side::Sell, 1003, 30);
  this->send(Side::Sell, 1002, 40);

  EXPECT_TRUE(this->trades.empty());
  EXPECT_EQ(this->book.best_bid(), 1000);
  EXPECT_EQ(this->book.best_ask(), 1002);
  EXPECT_EQ(this->book.order_count(), 4u);
}

TYPED_TEST(OrderBookTest, OlderOrderAtSamePriceTradesFirst) {
  const auto first = this->send(Side::Sell, 1002, 100);
  const auto second = this->send(Side::Sell, 1002, 50);
  const auto buy = this->send(Side::Buy, 1002, 120);

  const std::vector<Trade> expected{{first.id, buy.id, 1002, 100}, {second.id, buy.id, 1002, 20}};
  EXPECT_EQ(this->trades, expected);
  EXPECT_EQ(buy.filled, 120u);
  EXPECT_EQ(buy.resting, 0u);
  EXPECT_EQ(this->book.quantity_at(Side::Sell, 1002), 30u);
}

TYPED_TEST(OrderBookTest, PartlyFilledOrderKeepsOnlyItsRemainder) {
  const auto sell = this->send(Side::Sell, 1002, 100);
  const auto first = this->send(Side::Buy, 1002, 60);
  const auto second = this->send(Side::Buy, 1002, 60);

  const std::vector<Trade> expected{{sell.id, first.id, 1002, 60}, {sell.id, second.id, 1002, 40}};
  EXPECT_EQ(this->trades, expected);
  EXPECT_EQ(second.resting, 20u);
}

TYPED_TEST(OrderBookTest, BuyTakesLowestAskFirstAtMakerPrice) {
  const auto expensive = this->send(Side::Sell, 1003, 10);
  const auto cheap = this->send(Side::Sell, 1002, 10);
  const auto buy = this->send(Side::Buy, 1005, 20);

  const std::vector<Trade> expected{{cheap.id, buy.id, 1002, 10}, {expensive.id, buy.id, 1003, 10}};
  EXPECT_EQ(this->trades, expected);
}

TYPED_TEST(OrderBookTest, SellTakesHighestBidFirstAtMakerPrice) {
  const auto low = this->send(Side::Buy, 999, 10);
  const auto high = this->send(Side::Buy, 1000, 10);
  const auto sell = this->send(Side::Sell, 990, 20);

  const std::vector<Trade> expected{{high.id, sell.id, 1000, 10}, {low.id, sell.id, 999, 10}};
  EXPECT_EQ(this->trades, expected);
}

TYPED_TEST(OrderBookTest, LimitRemainderRests) {
  this->send(Side::Sell, 1002, 100);
  const auto buy = this->send(Side::Buy, 1002, 130);

  EXPECT_EQ(buy.filled, 100u);
  EXPECT_EQ(buy.resting, 30u);
  EXPECT_EQ(this->book.best_bid(), 1002);
  EXPECT_EQ(this->book.best_ask(), std::nullopt);
}

TYPED_TEST(OrderBookTest, MarketRemainderIsCancelled) {
  this->send(Side::Sell, 5000, 10);
  const auto buy = this->send(Side::Buy, 0, 25, OrderType::Market);

  EXPECT_EQ(buy.filled, 10u);
  EXPECT_EQ(buy.resting, 0u);
  EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(OrderBookTest, IocRespectsLimitAndNeverRests) {
  this->send(Side::Sell, 1002, 10);
  this->send(Side::Sell, 1003, 10);
  const auto buy = this->send(Side::Buy, 1002, 20, OrderType::Ioc);

  EXPECT_EQ(buy.filled, 10u);
  EXPECT_EQ(buy.resting, 0u);
  EXPECT_EQ(this->book.best_bid(), std::nullopt);
  EXPECT_EQ(this->book.quantity_at(Side::Sell, 1003), 10u);
}

TYPED_TEST(OrderBookTest, FokFillsCompletelyOrDoesNothing) {
  this->send(Side::Sell, 1002, 10);
  this->send(Side::Sell, 1003, 10);

  EXPECT_EQ(this->send(Side::Buy, 1002, 20, OrderType::Fok).filled, 0u);
  EXPECT_TRUE(this->trades.empty());
  EXPECT_EQ(this->book.order_count(), 2u);

  EXPECT_EQ(this->send(Side::Buy, 1003, 20, OrderType::Fok).filled, 20u);
  EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(OrderBookTest, CancelRemovesOnlyThatOrder) {
  const auto first = this->send(Side::Buy, 1000, 10);
  const auto second = this->send(Side::Buy, 1000, 20);

  EXPECT_TRUE(this->book.cancel(first.id));
  EXPECT_FALSE(this->book.cancel(first.id));
  EXPECT_EQ(this->book.quantity_at(Side::Buy, 1000), 20u);

  EXPECT_TRUE(this->book.cancel(second.id));
  EXPECT_EQ(this->book.best_bid(), std::nullopt);
}

TYPED_TEST(OrderBookTest, FilledOrderCannotBeCancelled) {
  const auto sell = this->send(Side::Sell, 1002, 10);
  this->send(Side::Buy, 1002, 10);

  EXPECT_FALSE(this->book.cancel(sell.id));
}

TYPED_TEST(OrderBookTest, ReducingQuantityKeepsPriority) {
  const auto first = this->send(Side::Sell, 1002, 100);
  this->send(Side::Sell, 1002, 50);
  this->book.modify(first.id, 1002, 40, this->trades);
  EXPECT_EQ(this->book.quantity_at(Side::Sell, 1002), 90u);

  this->send(Side::Buy, 1002, 10);
  ASSERT_EQ(this->trades.size(), 1u);
  EXPECT_EQ(this->trades[0].maker_id, first.id);
}

TYPED_TEST(OrderBookTest, IncreasingQuantityLosesPriority) {
  const auto first = this->send(Side::Sell, 1002, 100);
  const auto second = this->send(Side::Sell, 1002, 50);
  this->book.modify(first.id, 1002, 110, this->trades);

  this->send(Side::Buy, 1002, 10);
  ASSERT_EQ(this->trades.size(), 1u);
  EXPECT_EQ(this->trades[0].maker_id, second.id);
}

TYPED_TEST(OrderBookTest, ModifyToCrossingPriceTrades) {
  const auto sell = this->send(Side::Sell, 1002, 10);
  const auto buy = this->send(Side::Buy, 1000, 25);
  const auto result = this->book.modify(buy.id, 1002, 25, this->trades);

  EXPECT_EQ(result, (SubmitResult{.id = buy.id, .filled = 10, .resting = 15}));
  EXPECT_EQ(this->trades, (std::vector<Trade>{{sell.id, buy.id, 1002, 10}}));
  EXPECT_EQ(this->book.best_bid(), 1002);
}

TYPED_TEST(OrderBookTest, InvalidRequestsAreRejected) {
  EXPECT_EQ(this->send(Side::Buy, 1000, 0).id, kInvalidOrderId);
  EXPECT_FALSE(this->book.cancel(12345));
  EXPECT_EQ(this->book.modify(12345, 1000, 10, this->trades).id, kInvalidOrderId);

  const auto buy = this->send(Side::Buy, 1000, 10);
  EXPECT_EQ(this->book.modify(buy.id, 1000, 0, this->trades).id, kInvalidOrderId);
  EXPECT_EQ(this->book.quantity_at(Side::Buy, 1000), 10u);
}

TYPED_TEST(OrderBookTest, CancelFromMiddleKeepsQueueOrder) {
  const auto first = this->send(Side::Buy, 1000, 10);
  const auto middle = this->send(Side::Buy, 1000, 20);
  const auto last = this->send(Side::Buy, 1000, 30);
  EXPECT_TRUE(this->book.cancel(middle.id));

  const auto sell = this->send(Side::Sell, 1000, 40);
  const std::vector<Trade> expected{{first.id, sell.id, 1000, 10}, {last.id, sell.id, 1000, 30}};
  EXPECT_EQ(this->trades, expected);
  EXPECT_EQ(this->book.order_count(), 0u);
}

TYPED_TEST(OrderBookTest, SellFokChecksSeveralBidLevels) {
  this->send(Side::Buy, 1000, 10);
  this->send(Side::Buy, 900, 10);

  EXPECT_EQ(this->send(Side::Sell, 901, 20, OrderType::Fok).filled, 0u);
  EXPECT_EQ(this->send(Side::Sell, 900, 20, OrderType::Fok).filled, 20u);
}

}  // namespace
}  // namespace engine
