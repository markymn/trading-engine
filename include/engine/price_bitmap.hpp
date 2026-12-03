#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace engine {

// Remembers which of 262,144 (64^3) price levels hold orders, and finds the lowest
// or highest one without scanning. Each bit in an upper layer says whether the
// 64-bit word beneath it has any bits set:
//
//   top_   1 word       each bit covers 4,096 levels
//   mid_   64 words     each bit covers 64 levels
//   leaf_  4,096 words  each bit is one level
class PriceBitmap {
 public:
  static constexpr std::uint32_t kSize = 64 * 64 * 64;
  static constexpr std::uint32_t kNone = 0xFFFF'FFFF;  // "No such level".

  void set(std::uint32_t i) noexcept {
    leaf_[i >> 6] |= bit(i);  // i >> 6 is i / 64: which word holds this bit.
    mid_[i >> 12] |= bit(i >> 6);
    top_ |= bit(i >> 12);
  }

  void clear(std::uint32_t i) noexcept {
    // Clear an upper bit only when everything beneath it is empty.
    if ((leaf_[i >> 6] &= ~bit(i)) != 0) return;
    if ((mid_[i >> 12] &= ~bit(i >> 6)) != 0) return;
    top_ &= ~bit(i >> 12);
  }

  [[nodiscard]] bool test(std::uint32_t i) const noexcept {
    return (leaf_[i >> 6] & bit(i)) != 0;
  }

  [[nodiscard]] std::uint32_t lowest() const noexcept {
    return top_ == 0 ? kNone : lowest_under_top(first(top_));
  }

  [[nodiscard]] std::uint32_t highest() const noexcept {
    return top_ == 0 ? kNone : highest_under_top(last(top_));
  }

  // Nearest set level strictly above i, or kNone.
  [[nodiscard]] std::uint32_t next_higher(std::uint32_t i) const noexcept {
    if (const auto word = leaf_[i >> 6] & above(i)) return (i & ~63u) | first(word);
    const std::uint32_t leaf = i >> 6;
    if (const auto word = mid_[leaf >> 6] & above(leaf)) {
      return lowest_in_leaf((leaf & ~63u) | first(word));
    }
    if (const auto word = top_ & above(leaf >> 6)) return lowest_under_top(first(word));
    return kNone;
  }

  // Nearest set level strictly below i, or kNone.
  [[nodiscard]] std::uint32_t next_lower(std::uint32_t i) const noexcept {
    if (const auto word = leaf_[i >> 6] & below(i)) return (i & ~63u) | last(word);
    const std::uint32_t leaf = i >> 6;
    if (const auto word = mid_[leaf >> 6] & below(leaf)) {
      return highest_in_leaf((leaf & ~63u) | last(word));
    }
    if (const auto word = top_ & below(leaf >> 6)) return highest_under_top(last(word));
    return kNone;
  }

 private:
  // i & 63 is i % 64: the position inside a word.
  static constexpr std::uint64_t bit(std::uint32_t i) { return std::uint64_t{1} << (i & 63); }
  static constexpr std::uint64_t below(std::uint32_t i) { return bit(i) - 1; }
  static constexpr std::uint64_t above(std::uint32_t i) { return ~(below(i) | bit(i)); }

  // Position of the lowest or highest set bit. The word must not be zero.
  static constexpr std::uint32_t first(std::uint64_t word) {
    return static_cast<std::uint32_t>(std::countr_zero(word));
  }
  static constexpr std::uint32_t last(std::uint64_t word) {
    return 63u - static_cast<std::uint32_t>(std::countl_zero(word));
  }

  std::uint32_t lowest_in_leaf(std::uint32_t leaf) const noexcept {
    return (leaf << 6) | first(leaf_[leaf]);
  }
  std::uint32_t highest_in_leaf(std::uint32_t leaf) const noexcept {
    return (leaf << 6) | last(leaf_[leaf]);
  }
  std::uint32_t lowest_under_top(std::uint32_t mid) const noexcept {
    return lowest_in_leaf((mid << 6) | first(mid_[mid]));
  }
  std::uint32_t highest_under_top(std::uint32_t mid) const noexcept {
    return highest_in_leaf((mid << 6) | last(mid_[mid]));
  }

  std::uint64_t top_{};
  std::array<std::uint64_t, 64> mid_{};
  std::array<std::uint64_t, 64 * 64> leaf_{};
};

}  // namespace engine
