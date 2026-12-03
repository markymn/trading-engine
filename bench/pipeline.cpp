// End-to-end benchmark: producer thread -> matching thread -> consumer thread.
//
// Throughput: commands are sent as fast as the queue accepts them.
// Latency: commands are sent on a fixed schedule. Each time runs from the moment a
// command was DUE to be sent until the consumer has its reply. Using the due time
// means that if anything stalls, the commands delayed behind it count as slow too.

#include "commands.hpp"
#include "engine/fast_book.hpp"
#include "engine/matching_engine.hpp"
#include "workload.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace {

using engine::Command;
using engine::CommandKind;
using engine::Event;
using engine::EventKind;

constexpr std::size_t kDepth = 10'000;
constexpr std::size_t kOps = 2'000'000;
constexpr std::uint64_t kSeed = 42;
constexpr int kRuns = 5;

std::uint64_t now_ns() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

// macOS cannot pin a thread to a core. This asks for the fast cores instead.
void prefer_fast_core() {
#if defined(__APPLE__)
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

struct Result {
  double ops_per_second{};
  std::uint64_t traded{};              // Total quantity, to check against direct replay.
  std::vector<std::uint64_t> latency;  // Sorted, in ns. Empty for throughput runs.
};

// `rate` is commands per second; zero means as fast as possible.
Result run(const std::vector<Command>& setup, const std::vector<Command>& timed,
           std::size_t submits, double rate) {
  engine::CommandRing commands;
  engine::EventRing events;
  engine::MatchingEngine<engine::FastBook> matching(commands, events, submits);

  Result result;
  if (rate > 0) result.latency.reserve(timed.size());
  std::uint64_t finished_at = 0;

  std::thread matcher([&] {
    prefer_fast_core();
    matching.run();
  });
  std::thread consumer([&] {
    prefer_fast_core();
    Event event;
    for (events.pop(event); event.kind != EventKind::Stopped; events.pop(event)) {
      if (event.kind == EventKind::Trade) {
        result.traded += event.quantity;
      } else if (event.sent_at != 0) {  // Zero: setup, or a throughput run.
        result.latency.push_back(now_ns() - event.sent_at);
      }
    }
    finished_at = now_ns();
  });

  prefer_fast_core();
  for (const Command& command : setup) commands.push(command);
  while (matching.metrics().commands.load(std::memory_order_relaxed) < setup.size()) {
    engine::cpu_relax();
  }

  const std::uint64_t started_at = now_ns();
  if (rate > 0) {
    const double interval = 1e9 / rate;
    for (std::size_t i = 0; i < timed.size(); ++i) {
      Command command = timed[i];
      command.sent_at = started_at + static_cast<std::uint64_t>(interval * static_cast<double>(i));
      while (now_ns() < command.sent_at) {
      }
      commands.push(command);
    }
  } else {
    for (const Command& command : timed) commands.push(command);
  }
  commands.push({.kind = CommandKind::Stop});
  consumer.join();
  matcher.join();

  result.ops_per_second =
      static_cast<double>(timed.size()) * 1e9 / static_cast<double>(finished_at - started_at);
  std::sort(result.latency.begin(), result.latency.end());
  return result;
}

}  // namespace

int main() {
  const auto workload = bench::WorkloadGenerator(kDepth, kSeed).generate(kOps);
  std::uint32_t next_client_id = 0;
  const auto setup = bench::to_commands(workload.setup, next_client_id);
  const auto timed = bench::to_commands(workload.ops, next_client_id);

  // Replay without threads, to know the correct total traded quantity.
  std::uint64_t expected_traded = 0;
  {
    engine::FastBook book;
    bench::Replayer<engine::FastBook> replayer(book, workload.submits);
    for (const auto* ops : {&workload.setup, &workload.ops}) {
      for (const auto& op : *ops) {
        replayer.apply(op);
        for (const auto& trade : replayer.trades()) expected_traded += trade.quantity;
      }
    }
  }
  const auto checked = [&](double rate) {
    auto result = run(setup, timed, workload.submits, rate);
    if (result.traded != expected_traded) {
      std::cerr << "Wrong result: traded " << result.traded << ", expected " << expected_traded
                << '\n';
      std::exit(1);
    }
    return result;
  };

  std::cout << std::fixed << std::setprecision(1) << "Maximum throughput, M ops/sec (" << kRuns
            << " runs, sorted):";
  std::vector<double> speeds;
  for (int i = 0; i < kRuns; ++i) speeds.push_back(checked(0).ops_per_second / 1e6);
  std::sort(speeds.begin(), speeds.end());
  for (const double speed : speeds) std::cout << ' ' << speed;

  std::cout << "\n\nEnd-to-end latency in ns, at a fixed sending rate\n"
            << std::setw(12) << "target M/s" << std::setw(12) << "actual M/s";
  for (const char* heading : {"p50", "p90", "p99", "p99.9", "max"}) {
    std::cout << std::setw(10) << heading;
  }
  std::cout << '\n';
  for (const double rate : {1e6, 5e6, 10e6}) {
    const auto result = checked(rate);
    std::cout << std::setw(12) << rate / 1e6 << std::setw(12) << result.ops_per_second / 1e6;
    for (const double p : {0.50, 0.90, 0.99, 0.999, 1.0}) {
      const auto last = static_cast<double>(result.latency.size() - 1);
      std::cout << std::setw(10) << result.latency[static_cast<std::size_t>(p * last)];
    }
    std::cout << '\n';
  }
}
