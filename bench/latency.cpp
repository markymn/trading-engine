// Latency percentiles at a depth of 10,000 resting orders.
//
// Per-operation times are limited by the clock's step size (printed below) and
// include the cost of reading the clock. Batch times are finer, but each value is
// an average over a batch, so they hide individual slow operations.

#include "engine/fast_book.hpp"
#include "engine/simple_book.hpp"
#include "workload.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kDepth = 10'000;
constexpr std::size_t kOps = 2'000'000;
constexpr std::size_t kBatch = 64;
constexpr std::uint64_t kSeed = 42;

double nanoseconds(Clock::duration elapsed) {
  return std::chrono::duration<double, std::nano>(elapsed).count();
}

// Smallest nonzero difference between two consecutive clock readings.
double clock_step() {
  double smallest = std::numeric_limits<double>::max();
  for (int i = 0; i < 1'000'000; ++i) {
    const auto start = Clock::now();
    const auto stop = Clock::now();
    if (stop > start) smallest = std::min(smallest, nanoseconds(stop - start));
  }
  return smallest;
}

// Times consecutive groups of `batch` operations; returns ns per operation.
template <typename Book>
std::vector<double> measure(const bench::Workload& workload, std::size_t batch,
                            std::uint64_t& checksum) {
  Book book;
  bench::Replayer<Book> replayer(book, workload.submits);
  for (const auto& op : workload.setup) replayer.apply(op);

  std::vector<double> samples;
  samples.reserve(workload.ops.size() / batch);
  for (std::size_t i = 0; i + batch <= workload.ops.size(); i += batch) {
    const auto start = Clock::now();
    for (std::size_t j = i; j < i + batch; ++j) checksum += replayer.apply(workload.ops[j]);
    const auto stop = Clock::now();
    samples.push_back(nanoseconds(stop - start) / static_cast<double>(batch));
  }
  std::sort(samples.begin(), samples.end());
  return samples;
}

void print_row(const char* name, const std::vector<double>& sorted) {
  const auto percentile = [&](double p) {
    return sorted[static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1))];
  };
  std::cout << std::left << std::setw(24) << name << std::right << std::fixed
            << std::setprecision(1);
  for (const double p : {0.50, 0.90, 0.99, 0.999, 1.0}) std::cout << std::setw(12) << percentile(p);
  std::cout << '\n';
}

template <typename Book>
void report(const char* name, const bench::Workload& workload) {
  std::cout << '\n' << std::left << std::setw(24) << name << std::right;
  for (const char* heading : {"p50", "p90", "p99", "p99.9", "max"}) {
    std::cout << std::setw(12) << heading;
  }
  std::cout << '\n';

  std::uint64_t checksum = 0;
  print_row("single operations", measure<Book>(workload, 1, checksum));
  print_row("averages of 64", measure<Book>(workload, kBatch, checksum));
  // Printing the result forces the compiler to keep all the measured work. Both
  // books must print the same value.
  std::cout << "checksum " << checksum << '\n';
}

}  // namespace

int main() {
  const auto workload = bench::WorkloadGenerator(kDepth, kSeed).generate(kOps);
  std::cout << "Clock step: " << clock_step() << " ns\n"
            << "All values are ns per operation\n";
  report<engine::SimpleBook>("SimpleBook", workload);
  report<engine::FastBook>("FastBook", workload);
}
