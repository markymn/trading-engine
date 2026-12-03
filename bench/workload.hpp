#pragma once

#include "engine/simple_book.hpp"
#include "engine/types.hpp"

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace bench {

enum class OpKind : std::uint8_t { Submit, Cancel, Modify };

struct Op {
  engine::NewOrder order{};  // Submit: the order. Modify: new price and quantity.
  std::uint32_t target{};    // Cancel/Modify: which earlier submit (0 = first).
  OpKind kind{OpKind::Submit};
};

struct Workload {
  std::vector<Op> setup;  // Fills the book; not timed.
  std::vector<Op> ops;    // Timed.
  std::size_t submits{};  // Submits in setup and ops together.
};

// Applies operations to any book type. Books may choose their own order IDs, so
// operations refer to orders by submit position and this class remembers the IDs.
template <typename Book>
class Replayer {
 public:
  Replayer(Book& book, std::size_t submits) : book_(book) {
    ids_.reserve(submits);
    trades_.reserve(4096);
  }

  // Returns the quantity traded, so the compiler cannot discard the work.
  std::uint64_t apply(const Op& op) {
    trades_.clear();  // Keeps its memory, so this does not allocate.
    switch (op.kind) {
      case OpKind::Submit: {
        const auto result = book_.submit(op.order, trades_);
        ids_.push_back(result.id);
        return result.filled;
      }
      case OpKind::Cancel:
        return book_.cancel(ids_[op.target]) ? 1 : 0;
      case OpKind::Modify:
        return book_.modify(ids_[op.target], op.order.price, op.order.quantity, trades_).filled;
    }
    return 0;
  }

  [[nodiscard]] const std::vector<engine::Trade>& trades() const { return trades_; }

 private:
  Book& book_;
  std::vector<engine::OrderId> ids_;
  std::vector<engine::Trade> trades_;
};

// Synthetic order flow around a fixed mid price, holding the book near `depth`
// resting orders: 10% aggressive IOC orders, 5% modifies, and 85% passive adds
// or cancels. It runs a SimpleBook alongside so cancels and modifies always
// target orders that are still live.
class WorkloadGenerator {
 public:
  WorkloadGenerator(std::size_t depth, std::uint64_t seed) : depth_(depth), random_(seed) {}

  Workload generate(std::size_t op_count) {
    Workload workload;
    workload.setup.reserve(depth_);
    workload.ops.reserve(op_count);
    for (std::size_t i = 0; i < depth_; ++i) workload.setup.push_back(passive_add());
    for (std::size_t i = 0; i < op_count; ++i) workload.ops.push_back(next());
    workload.submits = remaining_.size();
    return workload;
  }

 private:
  static constexpr engine::Price kMid = 100'000;

  // Standard distributions differ between libraries; raw mt19937_64 output does
  // not. Modulo keeps the workload identical everywhere (its bias is negligible).
  std::uint32_t below(std::uint32_t limit) {
    return static_cast<std::uint32_t>(random_() % limit);
  }

  engine::Side random_side() { return below(2) == 0 ? engine::Side::Buy : engine::Side::Sell; }

  // 1 to 100 ticks from mid. Taking the smaller of two draws favors the middle.
  engine::Price passive_price(engine::Side side) {
    const auto a = below(100);
    const auto b = below(100);
    const auto offset = static_cast<engine::Price>(1 + (a < b ? a : b));
    return side == engine::Side::Buy ? kMid - offset : kMid + offset;
  }

  Op next() {
    if (live_.empty()) return passive_add();
    const auto roll = below(100);
    if (roll < 10) return aggressive();
    if (roll < 15) return modify();
    // Lean towards whichever action moves the book back to its target depth. The
    // lean must be strong enough to replace what aggressive orders consume.
    const std::uint32_t cancel_chance = live_.size() > depth_ ? 75 : 25;
    return below(100) < cancel_chance ? cancel() : passive_add();
  }

  Op passive_add() {
    const auto side = random_side();
    return submit({.price = passive_price(side), .quantity = 1 + below(100), .side = side});
  }

  Op aggressive() {
    const auto side = random_side();
    const engine::Price limit = side == engine::Side::Buy ? kMid + 100 : kMid - 100;
    return submit({.price = limit,
                   .quantity = 1 + below(200),
                   .side = side,
                   .type = engine::OrderType::Ioc});
  }

  Op submit(const engine::NewOrder& order) {
    const auto position = static_cast<std::uint32_t>(remaining_.size());
    trades_.clear();
    const auto result = book_.submit(order, trades_);
    remaining_.push_back(result.resting);
    sides_.push_back(order.side);
    live_position_.push_back(0);
    if (result.resting > 0) {
      live_position_[position] = live_.size();
      live_.push_back(position);
    }
    record_fills();
    return {.order = order, .target = 0, .kind = OpKind::Submit};
  }

  Op cancel() {
    const auto target = random_live();
    book_.cancel(id_of(target));
    forget(target);
    return {.order = {}, .target = target, .kind = OpKind::Cancel};
  }

  Op modify() {
    const auto target = random_live();
    // New passive price on the order's own side; buys always rest below mid.
    const auto side = sides_[target];
    const engine::NewOrder change{
        .price = passive_price(side), .quantity = 1 + below(100), .side = side};
    trades_.clear();
    remaining_[target] =
        book_.modify(id_of(target), change.price, change.quantity, trades_).resting;
    return {.order = change, .target = target, .kind = OpKind::Modify};
  }

  void record_fills() {
    for (const auto& trade : trades_) {
      const auto maker = static_cast<std::uint32_t>(trade.maker_id - 1);
      remaining_[maker] -= trade.quantity;
      if (remaining_[maker] == 0) forget(maker);
    }
  }

  // Remove from live_ in constant time by moving the last entry into its place.
  void forget(std::uint32_t target) {
    const auto position = live_position_[target];
    live_[position] = live_.back();
    live_position_[live_[position]] = position;
    live_.pop_back();
  }

  std::uint32_t random_live() { return live_[below(static_cast<std::uint32_t>(live_.size()))]; }

  // SimpleBook numbers accepted orders 1, 2, 3... in submit order.
  static engine::OrderId id_of(std::uint32_t target) { return engine::OrderId{target} + 1; }

  std::size_t depth_;
  std::mt19937_64 random_;
  engine::SimpleBook book_;
  std::vector<engine::Trade> trades_;
  std::vector<engine::Quantity> remaining_;  // Per submit: quantity still resting.
  std::vector<engine::Side> sides_;          // Per submit.
  std::vector<std::uint32_t> live_;          // Submit positions still in the book.
  std::vector<std::size_t> live_position_;   // Per submit: where it is in live_.
};

}  // namespace bench
