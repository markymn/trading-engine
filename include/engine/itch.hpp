#pragma once

#include "engine/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

// Decoder for the Nasdaq TotalView-ITCH 5.0 messages that change an order book.
// The input is untrusted: every message's length is checked before it is read.
namespace engine::itch {

enum class Type : char {
  StockDirectory = 'R',  // Announces a stock and its number for the day ("locate").
  Add = 'A',             // New resting order.
  AddWithMpid = 'F',     // The same, plus the market participant's name.
  Execute = 'E',         // A resting order traded at its own price.
  ExecuteAtPrice = 'C',  // A resting order traded at a different price.
  Cancel = 'X',          // Part of an order was cancelled.
  Delete = 'D',          // All of an order was cancelled.
  Replace = 'U',         // An order was replaced by a new one, losing its priority.
};

// One decoded message. Which fields are filled depends on the type.
struct Message {
  Type type{};
  std::uint16_t locate{};
  std::uint64_t order_ref{};
  std::uint64_t new_order_ref{};  // Replace only.
  std::uint32_t shares{};
  std::uint32_t price{};  // In units of $0.0001.
  Side side{};
  std::string_view stock;  // StockDirectory only. Points into the input.
};

// Numbers in ITCH are big-endian: most significant byte first.
template <typename Integer>
[[nodiscard]] constexpr Integer read_be(const std::uint8_t* bytes) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < sizeof(Integer); ++i) value = (value << 8) | bytes[i];
  return static_cast<Integer>(value);
}

// Exact length of each message type we use; zero for types we skip.
[[nodiscard]] constexpr std::size_t expected_length(char type) noexcept {
  switch (static_cast<Type>(type)) {
    case Type::StockDirectory: return 39;
    case Type::Add: return 36;
    case Type::AddWithMpid: return 40;
    case Type::Execute: return 31;
    case Type::ExecuteAtPrice: return 36;
    case Type::Cancel: return 23;
    case Type::Delete: return 19;
    case Type::Replace: return 35;
  }
  return 0;
}

// Returns nothing for message types we do not use and for malformed messages.
[[nodiscard]] inline std::optional<Message> parse(std::span<const std::uint8_t> data) noexcept {
  if (data.empty()) return std::nullopt;
  const char type = static_cast<char>(data[0]);
  const std::size_t length = expected_length(type);
  if (length == 0 || data.size() != length) return std::nullopt;

  const std::uint8_t* p = data.data();
  Message message;
  message.type = static_cast<Type>(type);
  message.locate = read_be<std::uint16_t>(p + 1);

  if (message.type == Type::StockDirectory) {
    std::string_view stock(reinterpret_cast<const char*>(p + 11), 8);
    while (!stock.empty() && stock.back() == ' ') stock.remove_suffix(1);
    message.stock = stock;
    return message;
  }

  message.order_ref = read_be<std::uint64_t>(p + 11);
  switch (message.type) {
    case Type::Add:
    case Type::AddWithMpid:
      if (p[19] != 'B' && p[19] != 'S') return std::nullopt;
      message.side = p[19] == 'B' ? Side::Buy : Side::Sell;
      message.shares = read_be<std::uint32_t>(p + 20);
      message.price = read_be<std::uint32_t>(p + 32);
      break;
    case Type::Execute:
    case Type::ExecuteAtPrice:
    case Type::Cancel:
      message.shares = read_be<std::uint32_t>(p + 19);
      break;
    case Type::Replace:
      message.new_order_ref = read_be<std::uint64_t>(p + 19);
      message.shares = read_be<std::uint32_t>(p + 27);
      message.price = read_be<std::uint32_t>(p + 31);
      break;
    case Type::Delete:
    case Type::StockDirectory:
      break;
  }
  return message;
}

}  // namespace engine::itch
