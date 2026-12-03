#pragma once

#include "engine/spsc_ring.hpp"
#include "engine/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace engine {

enum class CommandKind : std::uint8_t { Submit, Cancel, Modify, Stop };

// Clients choose their own order numbers (0, 1, 2...), so they can cancel an order
// without first waiting to learn the ID that the book gave it.
struct Command {
  std::uint64_t sent_at{};    // Copied into the reply, for measuring latency.
  NewOrder order{};           // Submit: the order. Modify: new price and quantity.
  std::uint32_t client_id{};  // The client's number for the order.
  CommandKind kind{CommandKind::Submit};
};

enum class EventKind : std::uint8_t { Trade, Accepted, Rejected, Stopped };

// Each command produces its trades, followed by exactly one other event.
struct Event {
  std::uint64_t sent_at{};
  OrderId order_id{};   // The command's order. For a Trade, the taker.
  OrderId maker_id{};   // Trade only.
  Price price{};        // Trade only.
  Quantity quantity{};  // Trade: quantity traded. Accepted: total filled immediately.
  Quantity resting{};   // Accepted only.
  EventKind kind{};
};

// Running totals that any thread may read at any time. The engine never waits for
// readers. Totals are read one by one, so together they may be slightly out of step.
struct alignas(kCacheLine) Metrics {
  std::atomic<std::uint64_t> commands{0};
  std::atomic<std::uint64_t> trades{0};
  std::atomic<std::uint64_t> rejected{0};
};

using CommandRing = SpscRing<Command, 1u << 14>;
using EventRing = SpscRing<Event, 1u << 14>;

// Owns a book and runs it on one thread. If the event queue fills up, the engine
// waits for the consumer, because dropping a trade report is not acceptable.
template <typename Book>
class MatchingEngine {
 public:
  MatchingEngine(CommandRing& commands, EventRing& events, std::size_t max_client_orders)
      : commands_(commands), events_(events), ids_(max_client_orders, kInvalidOrderId) {
    trades_.reserve(4096);
  }

  // Process commands until a Stop arrives. Call from the matching thread.
  void run() {
    Command command;
    for (;;) {
      commands_.pop(command);
      if (command.kind == CommandKind::Stop) {
        events_.push({.sent_at = command.sent_at, .kind = EventKind::Stopped});
        return;
      }
      process(command);
    }
  }

  [[nodiscard]] const Metrics& metrics() const { return metrics_; }

 private:
  void process(const Command& command) {
    trades_.clear();
    const SubmitResult result = apply(command);

    for (const Trade& trade : trades_) {
      events_.push({.sent_at = command.sent_at,
                    .order_id = trade.taker_id,
                    .maker_id = trade.maker_id,
                    .price = trade.price,
                    .quantity = trade.quantity,
                    .kind = EventKind::Trade});
    }
    const bool accepted = result.id != kInvalidOrderId;
    events_.push({.sent_at = command.sent_at,
                  .order_id = result.id,
                  .quantity = result.filled,
                  .resting = result.resting,
                  .kind = accepted ? EventKind::Accepted : EventKind::Rejected});

    add(metrics_.trades, trades_.size());
    if (!accepted) add(metrics_.rejected, 1);
    add(metrics_.commands, 1);
  }

  // A result with kInvalidOrderId means the command was rejected.
  SubmitResult apply(const Command& command) {
    if (command.client_id >= ids_.size()) return {};
    OrderId& id = ids_[command.client_id];
    switch (command.kind) {
      case CommandKind::Submit: {
        if (id != kInvalidOrderId) return {};  // This client number was already used.
        const SubmitResult result = book_.submit(command.order, trades_);
        id = result.id;
        return result;
      }
      case CommandKind::Cancel:
        return book_.cancel(id) ? SubmitResult{.id = id, .filled = 0, .resting = 0}
                                : SubmitResult{};
      case CommandKind::Modify:
        return book_.modify(id, command.order.price, command.order.quantity, trades_);
      case CommandKind::Stop:
        break;  // Handled in run().
    }
    return {};
  }

  // Only this thread writes the metrics, so a plain load and store is enough. It is
  // cheaper than fetch_add, which must guard against other writers.
  static void add(std::atomic<std::uint64_t>& total, std::uint64_t amount) noexcept {
    total.store(total.load(std::memory_order_relaxed) + amount, std::memory_order_relaxed);
  }

  CommandRing& commands_;
  EventRing& events_;
  Book book_;
  std::vector<OrderId> ids_;  // Client number -> book ID.
  std::vector<Trade> trades_;
  Metrics metrics_;
};

}  // namespace engine
