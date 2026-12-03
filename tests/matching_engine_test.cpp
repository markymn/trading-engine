#include "commands.hpp"
#include "engine/fast_book.hpp"
#include "engine/matching_engine.hpp"
#include "workload.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace engine {
namespace {

// Sends commands through a running engine and collects every event except Stopped.
std::vector<Event> run_engine(const std::vector<Command>& commands, std::size_t max_client_orders) {
  CommandRing command_ring;
  EventRing event_ring;
  MatchingEngine<FastBook> engine(command_ring, event_ring, max_client_orders);

  std::thread matcher([&] { engine.run(); });
  std::thread producer([&] {
    for (const Command& command : commands) command_ring.push(command);
    command_ring.push({.kind = CommandKind::Stop});
  });
  // Reads the metrics while the engine runs, as a monitoring thread would.
  std::atomic<bool> done{false};
  bool went_backwards = false;
  std::thread monitor([&] {
    std::uint64_t previous = 0;
    while (!done.load()) {
      const auto current = engine.metrics().commands.load(std::memory_order_relaxed);
      if (current < previous) went_backwards = true;
      previous = current;
      std::this_thread::yield();
    }
  });

  std::vector<Event> events;
  Event event;
  for (event_ring.pop(event); event.kind != EventKind::Stopped; event_ring.pop(event)) {
    events.push_back(event);
  }
  producer.join();
  matcher.join();
  done.store(true);
  monitor.join();

  EXPECT_FALSE(went_backwards);
  EXPECT_EQ(engine.metrics().commands.load(), commands.size());
  return events;
}

// Threading must not change the outcome: same trades, same order, same IDs.
TEST(MatchingEngine, ThreadedTradesMatchDirectReplay) {
  const auto workload = bench::WorkloadGenerator(1'000, 7).generate(100'000);
  std::uint32_t next_client_id = 0;
  auto commands = bench::to_commands(workload.setup, next_client_id);
  const auto timed = bench::to_commands(workload.ops, next_client_id);
  commands.insert(commands.end(), timed.begin(), timed.end());

  FastBook book;
  bench::Replayer<FastBook> replayer(book, workload.submits);
  std::vector<Trade> expected;
  for (const auto* ops : {&workload.setup, &workload.ops}) {
    for (const auto& op : *ops) {
      replayer.apply(op);
      expected.insert(expected.end(), replayer.trades().begin(), replayer.trades().end());
    }
  }

  std::vector<Trade> actual;
  std::size_t replies = 0;
  for (const Event& event : run_engine(commands, workload.submits)) {
    if (event.kind == EventKind::Trade) {
      actual.push_back({event.maker_id, event.order_id, event.price, event.quantity});
    } else {
      EXPECT_EQ(event.kind, EventKind::Accepted);
      ++replies;
    }
  }
  EXPECT_FALSE(expected.empty());
  EXPECT_EQ(actual, expected);
  EXPECT_EQ(replies, commands.size());
}

TEST(MatchingEngine, RejectsInvalidCommands) {
  const NewOrder order{.price = 10, .quantity = 5};
  const auto events = run_engine(
      {
          {.order = order, .client_id = 0, .kind = CommandKind::Submit},
          {.order = order, .client_id = 0, .kind = CommandKind::Submit},  // Number reused.
          {.order = order, .client_id = 2, .kind = CommandKind::Submit},  // Number too large.
          {.client_id = 1, .kind = CommandKind::Cancel},                  // Never submitted.
          {.client_id = 0, .kind = CommandKind::Cancel},
          {.client_id = 0, .kind = CommandKind::Cancel},  // Already cancelled.
      },
      2);

  std::vector<EventKind> kinds;
  for (const Event& event : events) kinds.push_back(event.kind);
  using enum EventKind;
  EXPECT_EQ(kinds,
            (std::vector<EventKind>{Accepted, Rejected, Rejected, Rejected, Accepted, Rejected}));
}

}  // namespace
}  // namespace engine
