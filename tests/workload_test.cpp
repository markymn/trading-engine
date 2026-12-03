#include "workload.hpp"

#include <gtest/gtest.h>

#include <cstddef>

namespace {

// A benchmark on a drained book would report meaninglessly fast results.
TEST(Workload, BookStaysNearTargetDepthAndOperationsAreLive) {
  constexpr std::size_t kDepth = 1'000;
  const auto workload = bench::WorkloadGenerator(kDepth, 42).generate(100'000);

  engine::SimpleBook book;
  bench::Replayer<engine::SimpleBook> replayer(book, workload.submits);
  for (const auto& op : workload.setup) replayer.apply(op);

  std::size_t aggressive = 0;
  for (const auto& op : workload.ops) {
    const auto result = replayer.apply(op);
    if (op.kind == bench::OpKind::Cancel) {
      ASSERT_EQ(result, 1u) << "cancel targeted an order that was not in the book";
    }
    if (op.order.type == engine::OrderType::Ioc) ++aggressive;
    ASSERT_GT(book.order_count(), kDepth * 9 / 10);
    ASSERT_LT(book.order_count(), kDepth * 11 / 10);
  }
  EXPECT_NEAR(static_cast<double>(aggressive), 10'000.0, 500.0);
}

}  // namespace
