#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace engine {

// Apple silicon uses 128-byte cache lines. On x86 (64 bytes) this also keeps data
// clear of the neighboring line that the CPU may prefetch.
inline constexpr std::size_t kCacheLine = 128;

// Tells the CPU that this is a busy-wait loop.
inline void cpu_relax() noexcept {
#if defined(__aarch64__)
  asm volatile("yield");
#elif defined(__x86_64__)
  __builtin_ia32_pause();
#endif
}

// Fixed-size queue for exactly one producer thread and one consumer thread.
//
// No locks are needed because each counter has a single writer: only the producer
// changes tail_, and only the consumer changes head_. The counters only increase;
// `counter & kMask` gives the buffer position.
template <typename T, std::size_t Capacity>
class SpscRing {
  static_assert(std::has_single_bit(Capacity), "Capacity must be a power of two");
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  SpscRing() : buffer_(Capacity) {}
  SpscRing(const SpscRing&) = delete;  // Other threads hold references to this object.
  SpscRing& operator=(const SpscRing&) = delete;

  // Producer thread only. Returns false if the queue is full.
  [[nodiscard]] bool try_push(const T& value) noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);  // Our own counter.
    if (tail - cached_head_ == Capacity) {
      // Looks full. Check how far the consumer has really got.
      cached_head_ = head_.load(std::memory_order_acquire);
      if (tail - cached_head_ == Capacity) return false;
    }
    buffer_[tail & kMask] = value;
    // Release: a consumer that sees the new tail also sees the value written above.
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Consumer thread only. Returns false if the queue is empty.
  //
  // head_ is published in groups rather than after every item, because each store
  // takes the cache line back from the producer. It is always published once the
  // consumer has taken everything it knew about, so a producer waiting for space
  // is never left waiting by a consumer that keeps popping.
  [[nodiscard]] bool try_pop(T& value) noexcept {
    const std::size_t head = next_head_;
    if (head == cached_tail_) {
      cached_tail_ = tail_.load(std::memory_order_acquire);  // Pairs with the release above.
      if (head == cached_tail_) return false;
    }
    value = buffer_[head & kMask];
    next_head_ = head + 1;
    if (next_head_ == cached_tail_ || next_head_ % kPublishEvery == 0) {
      // Release: the producer may reuse positions only after we finished reading them.
      head_.store(next_head_, std::memory_order_release);
    }
    return true;
  }

  // Busy-waiting versions: lowest latency, but they occupy a whole core.
  void push(const T& value) noexcept {
    while (!try_push(value)) cpu_relax();
  }
  void pop(T& value) noexcept {
    while (!try_pop(value)) cpu_relax();
  }

 private:
  static constexpr std::size_t kMask = Capacity - 1;
  static constexpr std::size_t kPublishEvery = Capacity >= 8 ? Capacity / 8 : 1;

  // Each thread's data gets its own cache line. Sharing one would make the cores
  // take the line from each other on every operation ("false sharing"). The cached
  // copies avoid reading the other thread's counter on most calls.
  alignas(kCacheLine) std::atomic<std::size_t> tail_{0};  // Written by the producer.
  std::size_t cached_head_{0};                            // Used only by the producer.
  alignas(kCacheLine) std::atomic<std::size_t> head_{0};  // Written by the consumer.
  std::size_t cached_tail_{0};                            // Used only by the consumer.
  std::size_t next_head_{0};                              // Used only by the consumer.
  alignas(kCacheLine) std::vector<T> buffer_;
};

}  // namespace engine
