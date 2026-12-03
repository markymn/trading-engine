#pragma once  // Include this file at most once per .cpp file.

#include <cstdint>

namespace engine {

// Prices are whole ticks, never floating point. With a $0.01 tick, $10.02 is 1002.
using Price = std::int32_t;
using Quantity = std::uint32_t;
using OrderId = std::uint64_t;

// Never assigned to a real order; returned when a request is rejected.
inline constexpr OrderId kInvalidOrderId = 0;

// Each enum is stored in one byte instead of the usual four.
enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
  Limit,   // Trade up to the limit price; rest any remainder in the book.
  Market,  // Trade at any price; cancel any remainder.
  Ioc,     // Immediate-or-cancel: like Limit, but cancel any remainder.
  Fok,     // Fill-or-kill: fill completely right now, or do nothing.
};

// A request to enter the market. The engine assigns the OrderId.
struct NewOrder {
  Price price{};  // Ignored for Market orders.
  Quantity quantity{};
  Side side{Side::Buy};
  OrderType type{OrderType::Limit};
};

// One match between an incoming (taker) order and a resting (maker) order.
struct Trade {
  OrderId maker_id{};
  OrderId taker_id{};
  Price price{};  // Always the maker's price.
  Quantity quantity{};

  // Ask the compiler to generate == by comparing every member.
  bool operator==(const Trade&) const = default;
};

// What happened to a submitted or modified order.
struct SubmitResult {
  OrderId id{kInvalidOrderId};  // kInvalidOrderId means the request was rejected.
  Quantity filled{};            // Traded immediately.
  Quantity resting{};           // Left waiting in the book.

  bool operator==(const SubmitResult&) const = default;
};

// Checked during compilation, so an accidental size increase breaks the build.
static_assert(sizeof(NewOrder) == 12);
static_assert(sizeof(Trade) == 24);

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
  return side == Side::Buy ? Side::Sell : Side::Buy;
}

// Can an incoming order with this limit trade against a resting price?
// Buyers accept their limit or lower; sellers accept their limit or higher.
[[nodiscard]] constexpr bool crosses(Side incoming, Price limit, Price resting) noexcept {
  return incoming == Side::Buy ? resting <= limit : resting >= limit;
}

}  // namespace engine
