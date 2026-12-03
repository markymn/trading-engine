// Replaces the global operator new to count every allocation it makes.

#include "engine/fast_book.hpp"
#include "engine/simple_book.hpp"
#include "workload.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdlib>
#include <new>

namespace {
std::size_t allocation_count = 0;
}

void* operator new(std::size_t size) {
  ++allocation_count;
  if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

// Used for types with extra alignment, such as FastBook's orders.
void* operator new(std::size_t size, std::align_val_t alignment) {
  ++allocation_count;
  void* memory = nullptr;
  if (posix_memalign(&memory, static_cast<std::size_t>(alignment), size) == 0) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory, std::align_val_t) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t, std::align_val_t) noexcept { std::free(memory); }

namespace {

// Allocations made while replaying 100,000 operations into a prepared book. The
// replayer reserves its trade and ID storage in advance.
template <typename Book>
std::size_t allocations_during_replay() {
  const auto workload = bench::WorkloadGenerator(1'000, 42).generate(100'000);
  Book book;
  bench::Replayer<Book> replayer(book, workload.submits);
  for (const auto& op : workload.setup) replayer.apply(op);

  const std::size_t before = allocation_count;
  for (const auto& op : workload.ops) replayer.apply(op);
  return allocation_count - before;
}

TEST(Allocation, FastBookAllocatesNothingAfterConstruction) {
  EXPECT_EQ(allocations_during_replay<engine::FastBook>(), 0u);
}

// Proves the counter works: SimpleBook allocates for every resting order.
TEST(Allocation, CounterSeesSimpleBookAllocations) {
  EXPECT_GT(allocations_during_replay<engine::SimpleBook>(), 50'000u);
}

}  // namespace
