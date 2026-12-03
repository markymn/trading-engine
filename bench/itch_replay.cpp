// Replays real Nasdaq order flow for chosen stocks through both books.
//
//   gunzip -c day.NASDAQ_ITCH50.gz | ./itch_replay - AAPL MSFT
//
// ITCH reports what Nasdaq's engine already did, so most messages become plain adds
// and cancels. Each execution at an order's own price ('E') becomes an incoming IOC
// order for the same quantity, limited to that price. If our price-time priority
// agrees with Nasdaq's, it must fill the same resting order that Nasdaq reported.
//
// Limits: only whole-cent prices below $2,621.44 are kept (counted below). Hidden
// orders and auctions are not modelled; auction-price fills ('C') shrink the order.

#include "engine/fast_book.hpp"
#include "engine/itch.hpp"
#include "engine/simple_book.hpp"
#include "workload.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using engine::OrderType;
using engine::Price;
using engine::Side;
using engine::itch::Message;
using engine::itch::Type;

constexpr std::uint32_t kNotExecution = 0xFFFF'FFFF;

// Converts one stock's messages into book operations.
class StockFlow {
 public:
  explicit StockFlow(std::string stock) : name(std::move(stock)) {}

  void on_message(const Message& m) {
    switch (m.type) {
      case Type::Add:
      case Type::AddWithMpid:
        add(m.order_ref, m.side, m.shares, m.price);
        return;
      case Type::Replace: {
        const auto old = live_.find(m.order_ref);
        if (old == live_.end()) return;
        const Side side = old->second.side;
        cancel(old);
        add(m.new_order_ref, side, m.shares, m.price);
        return;
      }
      case Type::Delete:
        if (const auto order = live_.find(m.order_ref); order != live_.end()) cancel(order);
        return;
      case Type::Cancel:
      case Type::ExecuteAtPrice:
        if (const auto order = live_.find(m.order_ref); order != live_.end()) {
          reduce(order, m.shares);
        }
        return;
      case Type::Execute:
        if (const auto order = live_.find(m.order_ref); order != live_.end()) {
          execute(order, m.shares);
        }
        return;
      case Type::StockDirectory:
        return;
    }
  }

  std::string name;
  std::vector<bench::Op> ops;
  std::vector<std::uint32_t> expected_maker;  // Per op: submit position, or kNotExecution.
  std::uint32_t submits{};
  std::size_t skipped_orders{};  // Price not supported by FastBook's default range.

 private:
  struct Resting {
    std::uint32_t position{};
    Price price{};
    std::uint32_t shares{};
    Side side{};
  };
  using Orders = std::unordered_map<std::uint64_t, Resting>;

  void push(const bench::Op& op, std::uint32_t maker = kNotExecution) {
    ops.push_back(op);
    expected_maker.push_back(maker);
  }

  void add(std::uint64_t ref, Side side, std::uint32_t shares, std::uint32_t price) {
    if (price % 100 != 0 || price / 100 >= engine::FastBook::kPriceLevels || shares == 0) {
      ++skipped_orders;  // Later messages about this order are then ignored too.
      return;
    }
    const auto cents = static_cast<Price>(price / 100);
    live_[ref] = {.position = submits++, .price = cents, .shares = shares, .side = side};
    push({.order = {.price = cents, .quantity = shares, .side = side}});
  }

  void cancel(Orders::iterator order) {
    push({.target = order->second.position, .kind = bench::OpKind::Cancel});
    live_.erase(order);
  }

  void reduce(Orders::iterator order, std::uint32_t shares) {
    Resting& resting = order->second;
    if (shares >= resting.shares) {
      cancel(order);
      return;
    }
    resting.shares -= shares;
    push({.order = {.price = resting.price, .quantity = resting.shares, .side = resting.side},
          .target = resting.position,
          .kind = bench::OpKind::Modify});
  }

  void execute(Orders::iterator order, std::uint32_t shares) {
    Resting& resting = order->second;
    ++submits;
    push({.order = {.price = resting.price,
                    .quantity = shares,
                    .side = engine::opposite(resting.side),
                    .type = OrderType::Ioc}},
         resting.position);
    if (shares >= resting.shares) {
      live_.erase(order);
    } else {
      resting.shares -= shares;
    }
  }

  Orders live_;
};

struct Agreement {
  std::size_t executions{};       // Executions Nasdaq reported at the order's price.
  std::size_t same_maker{};       // Ours filled exactly that order, for that quantity.
  std::size_t crossing_adds{};    // Adds that rested at Nasdaq but traded in our book.
  std::size_t failed_changes{};   // Cancels/modifies of orders our book no longer had.
  std::size_t deepest{};          // Most orders resting at once.
};

Agreement check(const StockFlow& flow) {
  engine::FastBook book;
  std::vector<engine::OrderId> ids;
  std::vector<engine::Trade> trades;
  Agreement result;
  for (std::size_t i = 0; i < flow.ops.size(); ++i) {
    const bench::Op& op = flow.ops[i];
    trades.clear();
    if (op.kind == bench::OpKind::Submit) {
      ids.push_back(book.submit(op.order, trades).id);
      if (flow.expected_maker[i] == kNotExecution) {
        if (!trades.empty()) ++result.crossing_adds;
      } else {
        ++result.executions;
        if (trades.size() == 1 && trades[0].maker_id == ids[flow.expected_maker[i]] &&
            trades[0].quantity == op.order.quantity) {
          ++result.same_maker;
        }
      }
    } else {
      const bool found =
          op.kind == bench::OpKind::Cancel
              ? book.cancel(ids[op.target])
              : book.modify(ids[op.target], op.order.price, op.order.quantity, trades).id !=
                    engine::kInvalidOrderId;
      if (!found) ++result.failed_changes;
    }
    result.deepest = std::max(result.deepest, book.order_count());
  }
  return result;
}

// Median of several replays, in millions of operations per second.
template <typename Book>
double speed(const StockFlow& flow, std::uint64_t& checksum) {
  std::vector<double> speeds;
  for (int run = 0; run < 7; ++run) {
    Book book;
    bench::Replayer<Book> replayer(book, flow.submits);
    checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (const auto& op : flow.ops) checksum += replayer.apply(op);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    speeds.push_back(static_cast<double>(flow.ops.size()) / elapsed.count() / 1e6);
  }
  std::sort(speeds.begin(), speeds.end());
  return speeds[speeds.size() / 2];
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <uncompressed ITCH 5.0 file, or - for stdin> STOCK...\n",
                 argv[0]);
    return 2;
  }
  std::FILE* file = std::string_view(argv[1]) == "-" ? stdin : std::fopen(argv[1], "rb");
  if (file == nullptr) {
    std::perror(argv[1]);
    return 1;
  }

  std::vector<StockFlow> flows;
  for (int i = 2; i < argc; ++i) flows.emplace_back(argv[i]);
  std::vector<StockFlow*> by_locate(65'536, nullptr);

  // Each message is preceded by its length, as a 2-byte big-endian number.
  std::vector<std::uint8_t> buffer(65'536);
  std::uint8_t prefix[2];
  std::size_t messages = 0;
  while (std::fread(prefix, 1, 2, file) == 2) {
    const auto length = engine::itch::read_be<std::uint16_t>(prefix);
    if (std::fread(buffer.data(), 1, length, file) != length) break;  // File was cut short.
    ++messages;
    const auto message = engine::itch::parse({buffer.data(), length});
    if (!message) continue;
    if (message->type == Type::StockDirectory) {
      for (StockFlow& flow : flows) {
        if (flow.name == message->stock) by_locate[message->locate] = &flow;
      }
    } else if (StockFlow* flow = by_locate[message->locate]) {
      flow->on_message(*message);
    }
  }
  if (file != stdin) std::fclose(file);

  std::printf("Read %zu messages\n\n", messages);
  std::printf("%-6s %9s %8s %8s %10s %9s %8s %8s %8s %8s\n", "stock", "ops", "skipped", "deepest",
              "executions", "same", "crossing", "failed", "simple", "fast");
  std::printf("%-6s %9s %8s %8s %10s %9s %8s %8s %8s %8s\n", "", "", "orders", "book", "",
              "maker", "adds", "changes", "M/s", "M/s");
  for (const StockFlow& flow : flows) {
    if (flow.ops.empty()) {
      std::printf("%-6s no orders found\n", flow.name.c_str());
      continue;
    }
    const Agreement agreement = check(flow);
    std::uint64_t simple_sum = 0;
    std::uint64_t fast_sum = 0;
    const double simple = speed<engine::SimpleBook>(flow, simple_sum);
    const double fast = speed<engine::FastBook>(flow, fast_sum);
    if (simple_sum != fast_sum) {
      std::fprintf(stderr, "%s: the books disagree\n", flow.name.c_str());
      return 1;
    }
    std::printf("%-6s %9zu %8zu %8zu %10zu %9zu %8zu %8zu %8.1f %8.1f\n", flow.name.c_str(),
                flow.ops.size(), flow.skipped_orders, agreement.deepest, agreement.executions,
                agreement.same_maker, agreement.crossing_adds, agreement.failed_changes, simple,
                fast);
  }
}
