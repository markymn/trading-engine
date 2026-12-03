#pragma once

#include "engine/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace engine {

// Order book built from standard containers. It is the correctness reference and
// the performance baseline for the fast book, so clarity wins over speed here.
class SimpleBook {
 public:
  // Match an order, then rest any remainder if its type allows that.
  // Trades are appended to `trades`, which the caller owns and can reuse.
  SubmitResult submit(const NewOrder& order, std::vector<Trade>& trades) {
    if (order.quantity == 0) return {};

    const OrderId id = next_id_++;
    const Price limit = order.type == OrderType::Market ? worst_price(order.side) : order.price;

    if (order.type == OrderType::Fok && !can_fill(order.side, limit, order.quantity)) {
      return {.id = id, .filled = 0, .resting = 0};
    }
    return execute(id, order.side, limit, order.quantity, order.type == OrderType::Limit, trades);
  }

  // Remove a resting order. Returns false if the ID is not in the book.
  bool cancel(OrderId id) {
    const auto found = index_.find(id);
    if (found == index_.end()) return false;

    const Location where = found->second;  // Copy it: the next line destroys the original.
    index_.erase(found);
    if (where.side == Side::Buy) {
      remove(bids_, where);
    } else {
      remove(asks_, where);
    }
    return true;
  }

  // Change a resting order's price and remaining quantity, keeping its ID.
  // Only reducing quantity at the same price keeps its place in the queue.
  SubmitResult modify(OrderId id, Price price, Quantity quantity, std::vector<Trade>& trades) {
    const auto found = index_.find(id);
    if (found == index_.end() || quantity == 0) return {};

    const Location where = found->second;
    if (price == where.price && quantity <= where.order->quantity) {
      Level& level = where.side == Side::Buy ? bids_.at(price) : asks_.at(price);
      level.total -= where.order->quantity - quantity;
      where.order->quantity = quantity;
      return {.id = id, .filled = 0, .resting = quantity};
    }

    cancel(id);
    return execute(id, where.side, price, quantity, /*can_rest=*/true, trades);
  }

  // An empty optional means that side of the book has no orders.
  [[nodiscard]] std::optional<Price> best_bid() const { return best(bids_); }
  [[nodiscard]] std::optional<Price> best_ask() const { return best(asks_); }

  // Total quantity resting at one price.
  [[nodiscard]] std::uint64_t quantity_at(Side side, Price price) const {
    return side == Side::Buy ? total_at(bids_, price) : total_at(asks_, price);
  }

  [[nodiscard]] std::size_t order_count() const { return index_.size(); }

 private:
  struct Order {
    OrderId id{};
    Quantity quantity{};
  };

  // All orders at one price, oldest first.
  struct Level {
    std::uint64_t total{};  // 64-bit because many 32-bit quantities are summed.
    std::list<Order> orders;
  };

  // Where to find a resting order, so a cancel need not search the book.
  struct Location {
    Side side{};
    Price price{};
    std::list<Order>::iterator order;
  };

  // Maps stay sorted by key. Each is ordered so that begin() is the best price.
  using Bids = std::map<Price, Level, std::greater<>>;  // Highest first.
  using Asks = std::map<Price, Level, std::less<>>;     // Lowest first.

  // The most generous limit possible, so a market order crosses every price.
  static constexpr Price worst_price(Side side) {
    return side == Side::Buy ? std::numeric_limits<Price>::max()
                             : std::numeric_limits<Price>::min();
  }

  SubmitResult execute(OrderId id, Side side, Price limit, Quantity quantity, bool can_rest,
                       std::vector<Trade>& trades) {
    // Buys trade against asks, and sells trade against bids.
    const Quantity remaining = side == Side::Buy
                                   ? match(asks_, id, side, limit, quantity, trades)
                                   : match(bids_, id, side, limit, quantity, trades);
    const Quantity resting = can_rest ? remaining : 0;
    if (resting > 0) {
      if (side == Side::Buy) {
        rest(bids_, id, side, limit, resting);
      } else {
        rest(asks_, id, side, limit, resting);
      }
    }
    return {.id = id, .filled = quantity - remaining, .resting = resting};
  }

  // Bids and Asks are different types, so these helpers are templates: the
  // compiler generates one version for each.

  // Trade against the best prices first. Returns the unfilled quantity.
  template <typename Levels>
  Quantity match(Levels& levels, OrderId taker_id, Side side, Price limit, Quantity remaining,
                 std::vector<Trade>& trades) {
    while (remaining > 0 && !levels.empty()) {
      const auto best_level = levels.begin();
      const Price price = best_level->first;
      Level& level = best_level->second;
      if (!crosses(side, limit, price)) break;

      while (remaining > 0 && !level.orders.empty()) {
        Order& maker = level.orders.front();  // Oldest order at this price.
        const Quantity traded = std::min(remaining, maker.quantity);
        trades.push_back(
            {.maker_id = maker.id, .taker_id = taker_id, .price = price, .quantity = traded});

        remaining -= traded;
        maker.quantity -= traded;
        level.total -= traded;
        if (maker.quantity == 0) {
          index_.erase(maker.id);
          level.orders.pop_front();  // `maker` is invalid after this line.
        }
      }
      if (level.orders.empty()) levels.erase(best_level);
    }
    return remaining;
  }

  template <typename Levels>
  void rest(Levels& levels, OrderId id, Side side, Price price, Quantity quantity) {
    Level& level = levels[price];  // Creates an empty level if none exists.
    level.orders.push_back({.id = id, .quantity = quantity});
    level.total += quantity;
    index_.emplace(id, Location{side, price, std::prev(level.orders.end())});
  }

  template <typename Levels>
  void remove(Levels& levels, const Location& where) {
    const auto level = levels.find(where.price);
    level->second.total -= where.order->quantity;
    level->second.orders.erase(where.order);
    if (level->second.orders.empty()) levels.erase(level);
  }

  [[nodiscard]] bool can_fill(Side side, Price limit, Quantity quantity) const {
    return side == Side::Buy ? has_quantity(asks_, side, limit, quantity)
                             : has_quantity(bids_, side, limit, quantity);
  }

  template <typename Levels>
  static bool has_quantity(const Levels& levels, Side side, Price limit, Quantity needed) {
    std::uint64_t available = 0;
    for (const auto& [price, level] : levels) {
      if (!crosses(side, limit, price)) break;
      available += level.total;
      if (available >= needed) return true;
    }
    return false;
  }

  template <typename Levels>
  static std::optional<Price> best(const Levels& levels) {
    if (levels.empty()) return std::nullopt;
    return levels.begin()->first;
  }

  template <typename Levels>
  static std::uint64_t total_at(const Levels& levels, Price price) {
    const auto found = levels.find(price);
    return found == levels.end() ? 0 : found->second.total;
  }

  Bids bids_;
  Asks asks_;
  std::unordered_map<OrderId, Location> index_;
  OrderId next_id_{1};
};

}  // namespace engine
