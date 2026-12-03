#pragma once

#include "engine/price_bitmap.hpp"
#include "engine/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace engine {

// Order book that allocates all of its own memory in the constructor.
// It follows the same matching rules as SimpleBook, with two extra limits:
//   - Prices must be in [min_price, min_price + 262,143]; others are rejected.
//   - Once `max_orders` orders are resting, every new order is rejected.
class FastBook {
 public:
  static constexpr std::uint32_t kPriceLevels = PriceBitmap::kSize;
  static constexpr std::uint32_t kMaxOrders = 1u << 24;

  explicit FastBook(Price min_price = 0, std::uint32_t max_orders = 1u << 20)
      : min_price_(min_price) {
    if (max_orders == 0 || max_orders > kMaxOrders) {
      throw std::invalid_argument("max_orders must be between 1 and 2^24");
    }
    if (min_price > std::numeric_limits<Price>::max() - static_cast<Price>(kPriceLevels - 1)) {
      throw std::invalid_argument("min_price is too high");
    }
    levels_.resize(kPriceLevels);
    orders_.resize(max_orders);
    // Chain every slot into the free list.
    for (std::uint32_t slot = 0; slot < max_orders; ++slot) {
      orders_[slot].id = slot;
      orders_[slot].next = slot + 1 < max_orders ? slot + 1 : kNull;
    }
    free_head_ = 0;
  }

  SubmitResult submit(const NewOrder& order, std::vector<Trade>& trades) {
    if (order.quantity == 0 || free_head_ == kNull) return {};

    std::uint32_t limit = order.side == Side::Buy ? kPriceLevels - 1 : 0;
    if (order.type != OrderType::Market) {
      if (!in_range(order.price)) return {};
      limit = to_level(order.price);
    }

    // Every order takes a slot, because the slot determines its ID.
    const std::uint32_t slot = allocate();
    if (order.type == OrderType::Fok && !can_fill(order.side, limit, order.quantity)) {
      release(slot);
      return {.id = orders_[slot].id, .filled = 0, .resting = 0};
    }
    return execute(slot, order.side, limit, order.quantity, order.type == OrderType::Limit, trades);
  }

  bool cancel(OrderId id) {
    const std::uint32_t slot = find(id);
    if (slot == kNull) return false;
    unlink(slot);
    release(slot);
    return true;
  }

  SubmitResult modify(OrderId id, Price price, Quantity quantity, std::vector<Trade>& trades) {
    const std::uint32_t slot = find(id);
    if (slot == kNull || quantity == 0 || !in_range(price)) return {};

    Order& order = orders_[slot];
    const std::uint32_t level = to_level(price);
    if (level == order.level && quantity <= order.quantity) {
      levels_[level].total -= order.quantity - quantity;
      order.quantity = quantity;
      return {.id = id, .filled = 0, .resting = quantity};
    }

    unlink(slot);  // Keep the slot, and therefore the ID.
    return execute(slot, order.side, level, quantity, /*can_rest=*/true, trades);
  }

  [[nodiscard]] std::optional<Price> best_bid() const { return to_optional(bids_.highest()); }
  [[nodiscard]] std::optional<Price> best_ask() const { return to_optional(asks_.lowest()); }

  [[nodiscard]] std::uint64_t quantity_at(Side side, Price price) const {
    if (!in_range(price)) return 0;
    const std::uint32_t level = to_level(price);
    const PriceBitmap& occupied = side == Side::Buy ? bids_ : asks_;
    return occupied.test(level) ? levels_[level].total : 0;
  }

  [[nodiscard]] std::size_t order_count() const { return order_count_; }

 private:
  static constexpr std::uint32_t kNull = 0xFFFF'FFFF;  // "No slot".

  // The low 24 bits of an ID are the slot. The rest count how often the slot has
  // been used, so an old ID does not match the slot's new order. (The count would
  // repeat only after 2^40 uses of one slot.)
  static constexpr OrderId kSlotMask = kMaxOrders - 1;
  static constexpr OrderId kNextUse = kMaxOrders;

  // Orders at one price form a linked list whose links are slot numbers. They are
  // half the size of pointers. Free slots reuse `next` for the free list.
  struct alignas(32) Order {
    OrderId id{};
    std::uint32_t next{kNull};
    std::uint32_t prev{kNull};
    Quantity quantity{};  // Zero means this slot is not resting in the book.
    std::uint32_t level{};
    Side side{};
  };
  static_assert(sizeof(Order) == 32);  // Four per 128-byte cache line.

  struct Level {
    std::uint64_t total{};
    std::uint32_t head{kNull};  // Oldest order: trades first.
    std::uint32_t tail{kNull};  // Newest order.
  };
  static_assert(sizeof(Level) == 16);

  [[nodiscard]] bool in_range(Price price) const noexcept {
    // 64-bit arithmetic, so the subtraction cannot overflow.
    const std::int64_t offset = std::int64_t{price} - min_price_;
    return offset >= 0 && offset < kPriceLevels;
  }
  [[nodiscard]] std::uint32_t to_level(Price price) const noexcept {
    return static_cast<std::uint32_t>(price - min_price_);
  }
  [[nodiscard]] Price to_price(std::uint32_t level) const noexcept {
    return min_price_ + static_cast<Price>(level);
  }
  [[nodiscard]] std::optional<Price> to_optional(std::uint32_t level) const {
    if (level == PriceBitmap::kNone) return std::nullopt;
    return to_price(level);
  }

  std::uint32_t allocate() noexcept {
    const std::uint32_t slot = free_head_;
    free_head_ = orders_[slot].next;
    orders_[slot].id += kNextUse;
    return slot;
  }

  // The most recently freed slot is reused first, as it is likely still in cache.
  void release(std::uint32_t slot) noexcept {
    orders_[slot].quantity = 0;
    orders_[slot].next = free_head_;
    free_head_ = slot;
  }

  [[nodiscard]] std::uint32_t find(OrderId id) const noexcept {
    const auto slot = static_cast<std::uint32_t>(id & kSlotMask);
    if (slot >= orders_.size()) return kNull;
    const Order& order = orders_[slot];
    return order.id == id && order.quantity != 0 ? slot : kNull;
  }

  SubmitResult execute(std::uint32_t slot, Side side, std::uint32_t limit, Quantity quantity,
                       bool can_rest, std::vector<Trade>& trades) {
    const OrderId id = orders_[slot].id;
    Quantity remaining = quantity;
    if (crosses_best(side, limit)) {  // Most orders do not, and skip the matching code.
      remaining = side == Side::Buy ? match<Side::Buy>(id, limit, quantity, trades)
                                    : match<Side::Sell>(id, limit, quantity, trades);
    }
    const Quantity resting = can_rest ? remaining : 0;
    if (resting > 0) {
      link(slot, side, limit, resting);
    } else {
      release(slot);
    }
    return {.id = id, .filled = quantity - remaining, .resting = resting};
  }

  [[nodiscard]] bool crosses_best(Side side, std::uint32_t limit) const noexcept {
    if (side == Side::Buy) return asks_.lowest() <= limit;  // kNone is above every limit.
    const std::uint32_t best = bids_.highest();
    return best != PriceBitmap::kNone && best >= limit;
  }

  // The side is a template parameter, so the compiler builds a specialized version
  // for buys and one for sells, with no side checks inside the loop.
  template <Side Taker>
  Quantity match(OrderId taker_id, std::uint32_t limit, Quantity remaining,
                 std::vector<Trade>& trades) {
    PriceBitmap& makers = Taker == Side::Buy ? asks_ : bids_;
    while (remaining > 0) {
      const std::uint32_t best = Taker == Side::Buy ? makers.lowest() : makers.highest();
      if (best == PriceBitmap::kNone) break;
      if (Taker == Side::Buy ? best > limit : best < limit) break;

      Level& level = levels_[best];
      while (remaining > 0 && level.head != kNull) {
        const std::uint32_t slot = level.head;
        Order& maker = orders_[slot];
        const Quantity traded = std::min(remaining, maker.quantity);
        trades.push_back({.maker_id = maker.id,
                          .taker_id = taker_id,
                          .price = to_price(best),
                          .quantity = traded});

        remaining -= traded;
        maker.quantity -= traded;
        level.total -= traded;
        if (maker.quantity == 0) {
          level.head = maker.next;
          (level.head == kNull ? level.tail : orders_[level.head].prev) = kNull;
          release(slot);
          --order_count_;
        }
      }
      if (level.head == kNull) makers.clear(best);
    }
    return remaining;
  }

  // Add to the back of the queue at a price. One Level array serves both sides,
  // because matching first means bids and asks never rest at the same price.
  void link(std::uint32_t slot, Side side, std::uint32_t level_index, Quantity quantity) noexcept {
    Level& level = levels_[level_index];
    Order& order = orders_[slot];
    order.next = kNull;
    order.prev = level.tail;
    order.quantity = quantity;
    order.level = level_index;
    order.side = side;

    if (level.tail == kNull) {
      level.head = slot;
      occupied(side).set(level_index);
    } else {
      orders_[level.tail].next = slot;
    }
    level.tail = slot;
    level.total += quantity;
    ++order_count_;
  }

  // Remove from anywhere in a queue by joining its neighbors together.
  void unlink(std::uint32_t slot) noexcept {
    const Order& order = orders_[slot];
    Level& level = levels_[order.level];
    (order.prev == kNull ? level.head : orders_[order.prev].next) = order.next;
    (order.next == kNull ? level.tail : orders_[order.next].prev) = order.prev;
    level.total -= order.quantity;
    if (level.head == kNull) occupied(order.side).clear(order.level);
    --order_count_;
  }

  [[nodiscard]] bool can_fill(Side side, std::uint32_t limit, Quantity needed) const noexcept {
    const bool buying = side == Side::Buy;
    std::uint64_t available = 0;
    std::uint32_t level = buying ? asks_.lowest() : bids_.highest();
    while (level != PriceBitmap::kNone && (buying ? level <= limit : level >= limit)) {
      available += levels_[level].total;
      if (available >= needed) return true;
      level = buying ? asks_.next_higher(level) : bids_.next_lower(level);
    }
    return false;
  }

  PriceBitmap& occupied(Side side) noexcept { return side == Side::Buy ? bids_ : asks_; }

  Price min_price_;
  std::uint32_t free_head_{kNull};
  std::size_t order_count_{};
  std::vector<Order> orders_;
  std::vector<Level> levels_;
  PriceBitmap bids_;
  PriceBitmap asks_;
};

}  // namespace engine
