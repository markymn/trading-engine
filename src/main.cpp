#include "engine/simple_book.hpp"

#include <iostream>
#include <vector>

int main() {
  using namespace engine;

  SimpleBook book;
  std::vector<Trade> trades;

  book.submit({.price = 1003, .quantity = 200, .side = Side::Sell}, trades);
  book.submit({.price = 1002, .quantity = 100, .side = Side::Sell}, trades);
  book.submit({.price = 1002, .quantity = 50, .side = Side::Sell}, trades);
  book.submit({.price = 1000, .quantity = 300, .side = Side::Buy}, trades);

  std::cout << "Incoming: buy 120 @ 1002\n";
  const SubmitResult result =
      book.submit({.price = 1002, .quantity = 120, .side = Side::Buy}, trades);

  for (const Trade& trade : trades) {
    std::cout << "  traded " << trade.quantity << " @ " << trade.price << " with order "
              << trade.maker_id << '\n';
  }
  std::cout << "Filled " << result.filled << ", resting " << result.resting << '\n'
            << "Left at 1002: " << book.quantity_at(Side::Sell, 1002) << '\n';
}
