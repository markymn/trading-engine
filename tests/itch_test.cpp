#include "engine/itch.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string_view>
#include <vector>

namespace engine::itch {
namespace {

// Builds a message one field at a time, in big-endian order.
struct Builder {
  std::vector<std::uint8_t> bytes;
  Builder& number(std::uint64_t value, int size) {
    for (int i = size - 1; i >= 0; --i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    return *this;
  }
  Builder& text(std::string_view value) {
    bytes.insert(bytes.end(), value.begin(), value.end());
    return *this;
  }
};

// Type, locate, tracking number and timestamp: the start of every message.
Builder header(char type, std::uint16_t locate) {
  Builder b;
  b.text(std::string_view(&type, 1)).number(locate, 2).number(0, 2).number(123, 6);
  return b;
}

TEST(Itch, ParsesAdd) {
  auto b = header('A', 513);
  b.number(0x0102030405060708, 8).text("S").number(300, 4).text("AAPL    ").number(2'915'200, 4);
  const auto message = parse(b.bytes);
  ASSERT_TRUE(message.has_value());
  EXPECT_EQ(message->type, Type::Add);
  EXPECT_EQ(message->locate, 513);
  EXPECT_EQ(message->order_ref, 0x0102030405060708u);
  EXPECT_EQ(message->side, Side::Sell);
  EXPECT_EQ(message->shares, 300u);
  EXPECT_EQ(message->price, 2'915'200u);
}

TEST(Itch, ParsesReplaceAndExecute) {
  auto replace = header('U', 1);
  replace.number(10, 8).number(11, 8).number(50, 4).number(10'000, 4);
  const auto replaced = parse(replace.bytes);
  ASSERT_TRUE(replaced.has_value());
  EXPECT_EQ(replaced->order_ref, 10u);
  EXPECT_EQ(replaced->new_order_ref, 11u);
  EXPECT_EQ(replaced->shares, 50u);
  EXPECT_EQ(replaced->price, 10'000u);

  auto execute = header('E', 1);
  execute.number(10, 8).number(25, 4).number(999, 8);
  const auto executed = parse(execute.bytes);
  ASSERT_TRUE(executed.has_value());
  EXPECT_EQ(executed->shares, 25u);
}

TEST(Itch, TrimsStockName) {
  auto b = header('R', 7);
  b.text("AAPL    ").text(std::string_view("QN..................", 20));
  const auto message = parse(b.bytes);
  ASSERT_TRUE(message.has_value());
  EXPECT_EQ(message->stock, "AAPL");
}

TEST(Itch, RejectsMalformedMessages) {
  EXPECT_FALSE(parse({}).has_value());
  auto truncated = header('D', 1);
  truncated.number(1, 7);
  EXPECT_FALSE(parse(truncated.bytes).has_value());

  auto bad_side = header('A', 1);
  bad_side.number(1, 8).text("?").number(1, 4).text("AAPL    ").number(1, 4);
  EXPECT_FALSE(parse(bad_side.bytes).has_value());
}

// Run under the address sanitizer, this checks that no input reads out of bounds.
TEST(Itch, RandomBytesAreSafe) {
  std::mt19937 random(1);
  for (int i = 0; i < 100'000; ++i) {
    std::vector<std::uint8_t> bytes(random() % 45);
    for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
    if (!bytes.empty()) bytes[0] = static_cast<std::uint8_t>("RAFECXDU"[random() % 8]);
    (void)parse(bytes);
  }
}

}  // namespace
}  // namespace engine::itch
