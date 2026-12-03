// Operations per second when replaying a fixed workload at several book depths.

#include "engine/fast_book.hpp"
#include "engine/simple_book.hpp"
#include "workload.hpp"

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace {

constexpr std::size_t kOps = 1'000'000;
constexpr std::uint64_t kSeed = 42;

template <typename Book>
void BM_Replay(benchmark::State& state) {
  const auto depth = static_cast<std::size_t>(state.range(0));
  const auto workload = bench::WorkloadGenerator(depth, kSeed).generate(kOps);

  for (auto _ : state) {
    // A fresh book each time. Only the replay loop is inside the timed region.
    Book book;
    bench::Replayer<Book> replayer(book, workload.submits);
    for (const auto& op : workload.setup) replayer.apply(op);

    std::uint64_t checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (const auto& op : workload.ops) checksum += replayer.apply(op);
    const auto stop = std::chrono::steady_clock::now();

    benchmark::DoNotOptimize(checksum);
    state.SetIterationTime(std::chrono::duration<double>(stop - start).count());
  }
  state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kOps));
}

void configure(benchmark::Benchmark* bench) {
  bench->ArgName("depth")
      ->Arg(1'000)
      ->Arg(10'000)
      ->Arg(100'000)
      ->UseManualTime()
      ->Unit(benchmark::kMillisecond);
}

BENCHMARK(BM_Replay<engine::SimpleBook>)->Name("SimpleBook/replay")->Apply(configure);
BENCHMARK(BM_Replay<engine::FastBook>)->Name("FastBook/replay")->Apply(configure);

}  // namespace
