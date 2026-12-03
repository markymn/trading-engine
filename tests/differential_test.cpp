// Sends the same random operations to SimpleBook and FastBook and requires
// identical behavior. A failure prints the seed and step needed to reproduce it.

#include "engine/fast_book.hpp"
#include "engine/simple_book.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

namespace engine {
namespace {

// One book plus the bookkeeping to translate its order IDs. The books number
// orders differently, so orders are compared by submit position instead.
template <typename Book>
struct Tracked {
  Book book;
  std::vector<OrderId> ids;                           // Submit position -> ID.
  std::unordered_map<OrderId, std::size_t> position;  // ID -> submit position.
  std::vector<Trade> trades;

  SubmitResult submit(const NewOrder& order) {
    trades.clear();
    const auto result = book.submit(order, trades);
    if (result.id != kInvalidOrderId) {
      EXPECT_TRUE(position.emplace(result.id, ids.size()).second) << "order ID was reused";
      ids.push_back(result.id);
    }
    return result;
  }

  SubmitResult modify(std::size_t target, Price price, Quantity quantity) {
    trades.clear();
    return book.modify(ids[target], price, quantity, trades);
  }
};

// How often each interesting case happened, to prove the test exercised it.
struct Coverage {
  std::size_t trades{}, killed_foks{}, filled_foks{}, live_cancels{}, stale_cancels{};
  std::size_t modifies{}, stale_modifies{}, modify_trades{}, rejected{};
};

class Differential {
 public:
  // Random prices are drawn from `price_count` values starting at `min_price`.
  Differential(std::uint32_t seed, Price min_price, std::uint32_t price_count)
      : random_(seed), min_price_(min_price), price_count_(price_count) {}

  void run(int steps) {
    for (int step = 0; step < steps; ++step) {
      SCOPED_TRACE(::testing::Message() << "step " << step);
      random_operation();
      compare_tops();
      if (step % 500 == 0 && price_count_ < 1'000) compare_levels();  // Slow for wide ranges.
      if (::testing::Test::HasFailure()) return;
    }
    compare_levels();
    // Trading through everything left reveals the order of every queue.
    submit({.quantity = 2'000'000'000, .side = Side::Buy, .type = OrderType::Market});
    submit({.quantity = 2'000'000'000, .side = Side::Sell, .type = OrderType::Market});
    compare_tops();
    EXPECT_EQ(fast_.book.order_count(), 0u);
  }

  [[nodiscard]] const Coverage& coverage() const { return coverage_; }

 private:
  std::uint32_t below(std::uint32_t limit) { return static_cast<std::uint32_t>(random_()) % limit; }
  Price random_price() { return min_price_ + static_cast<Price>(below(price_count_)); }
  // Mostly small, so equal quantities are common. Sometimes zero, which is invalid.
  Quantity random_quantity() { return below(10) == 0 ? below(500) : below(20); }

  // Usually a recent order, sometimes any order ever sent (so probably gone).
  std::size_t random_target() {
    const auto count = static_cast<std::uint32_t>(simple_.ids.size());
    const std::uint32_t window = below(4) == 0 || count < 100 ? count : 100;
    return count - 1 - below(window);
  }

  void random_operation() {
    const auto roll = below(100);
    if (roll < 55 || simple_.ids.empty()) {
      constexpr OrderType kTypes[] = {OrderType::Limit, OrderType::Limit, OrderType::Limit,
                                      OrderType::Limit, OrderType::Limit, OrderType::Ioc,
                                      OrderType::Fok,   OrderType::Market};
      submit({.price = random_price(),
              .quantity = random_quantity(),
              .side = below(2) == 0 ? Side::Buy : Side::Sell,
              .type = kTypes[below(8)]});
    } else if (roll < 80) {
      cancel(random_target());
    } else {
      modify(random_target(), random_price(), random_quantity());
    }
  }

  void submit(const NewOrder& order) {
    const auto expected = simple_.submit(order);
    const auto actual = fast_.submit(order);
    compare(expected, actual);
    if (expected.id == kInvalidOrderId) ++coverage_.rejected;
    if (order.type == OrderType::Fok && order.quantity > 0) {
      ++(expected.filled > 0 ? coverage_.filled_foks : coverage_.killed_foks);
    }
  }

  void cancel(std::size_t target) {
    const bool expected = simple_.book.cancel(simple_.ids[target]);
    EXPECT_EQ(fast_.book.cancel(fast_.ids[target]), expected);
    ++(expected ? coverage_.live_cancels : coverage_.stale_cancels);
  }

  void modify(std::size_t target, Price price, Quantity quantity) {
    const auto expected = simple_.modify(target, price, quantity);
    const auto actual = fast_.modify(target, price, quantity);
    compare(expected, actual);
    if (expected.id != kInvalidOrderId) {
      ++coverage_.modifies;
      if (expected.filled > 0) ++coverage_.modify_trades;
    } else if (quantity > 0) {
      ++coverage_.stale_modifies;
    }
  }

  void compare(const SubmitResult& expected, const SubmitResult& actual) {
    EXPECT_EQ(actual.id == kInvalidOrderId, expected.id == kInvalidOrderId);
    EXPECT_EQ(actual.filled, expected.filled);
    EXPECT_EQ(actual.resting, expected.resting);

    ASSERT_EQ(fast_.trades.size(), simple_.trades.size());
    for (std::size_t i = 0; i < simple_.trades.size(); ++i) {
      const Trade& want = simple_.trades[i];
      const Trade& got = fast_.trades[i];
      EXPECT_EQ(fast_.position.at(got.maker_id), simple_.position.at(want.maker_id));
      EXPECT_EQ(fast_.position.at(got.taker_id), simple_.position.at(want.taker_id));
      EXPECT_EQ(got.price, want.price);
      EXPECT_EQ(got.quantity, want.quantity);
    }
    coverage_.trades += simple_.trades.size();
  }

  void compare_tops() {
    const auto bid = simple_.book.best_bid();
    const auto ask = simple_.book.best_ask();
    EXPECT_EQ(fast_.book.best_bid(), bid);
    EXPECT_EQ(fast_.book.best_ask(), ask);
    EXPECT_EQ(fast_.book.order_count(), simple_.book.order_count());
    if (bid && ask) EXPECT_LT(*bid, *ask) << "book is crossed";
  }

  void compare_levels() {
    for (std::uint32_t i = 0; i < price_count_; ++i) {
      const Price price = min_price_ + static_cast<Price>(i);
      for (const Side side : {Side::Buy, Side::Sell}) {
        ASSERT_EQ(fast_.book.quantity_at(side, price), simple_.book.quantity_at(side, price))
            << "price " << price;
      }
    }
  }

  std::mt19937 random_;
  Price min_price_;
  std::uint32_t price_count_;
  Tracked<SimpleBook> simple_;
  Tracked<FastBook> fast_;
  Coverage coverage_;
};

void expect_everything_covered(const Coverage& c) {
  EXPECT_GT(c.trades, 100u);
  EXPECT_GT(c.killed_foks, 100u);
  EXPECT_GT(c.filled_foks, 100u);
  EXPECT_GT(c.live_cancels, 100u);
  EXPECT_GT(c.stale_cancels, 100u);
  EXPECT_GT(c.modifies, 100u);
  EXPECT_GT(c.stale_modifies, 100u);
  EXPECT_GT(c.modify_trades, 100u);
  EXPECT_GT(c.rejected, 100u);
}

// TEST_P runs once per parameter: here, once per random seed.
class DifferentialTest : public ::testing::TestWithParam<std::uint32_t> {};

// Few prices: long queues and frequent trades.
TEST_P(DifferentialTest, CrowdedPrices) {
  Differential test(GetParam(), 100'000, 12);
  test.run(50'000);
  expect_everything_covered(test.coverage());
}

// Every price: mostly single-order levels, reaching all bitmap layers.
TEST_P(DifferentialTest, SparsePrices) {
  Differential test(GetParam(), 0, FastBook::kPriceLevels);
  test.run(50'000);
  expect_everything_covered(test.coverage());
}

INSTANTIATE_TEST_SUITE_P(Seeds, DifferentialTest, ::testing::Range(1u, 26u));

}  // namespace
}  // namespace engine
