# Trading engine

A limit order book and matching engine in C++20, built for low latency. It matches
limit, market, IOC and FOK orders by price-time priority, and supports cancel and modify.

| Measured on an Apple M4 | Result |
|---|---|
| Order book, one thread, 10,000 resting orders | **94.7M operations/s** (7.5x an STL baseline) |
| Full pipeline, three threads, two lock-free queues | **31.5M commands/s** |
| Pipeline latency p50, at 1M to 10M commands/s | **150-167 ns** |
| Heap allocations by the book after construction | **0** over 100,000 operations |

These are in-memory results with no network or disk I/O. See [Benchmarks](#benchmarks)
for the method and its limits.

## Design

```mermaid
flowchart LR
  P[Producer thread] -->|commands| Q1[SPSC ring]
  Q1 --> M[Matching thread<br/>owns the book]
  M -->|trades, replies| Q2[SPSC ring]
  Q2 --> C[Consumer thread]
  M -.->|relaxed atomic counters| X[Any monitoring thread]
```

One thread owns the book, so matching needs no locks.

| Problem | Solution | File |
|---|---|---|
| Find a price level | Array indexed by price tick | [fast_book.hpp](include/engine/fast_book.hpp) |
| Find the best price | Three-layer bitmap over 262,144 levels | [price_bitmap.hpp](include/engine/price_bitmap.hpp) |
| Store orders | Preallocated pool of 32-byte slots | [fast_book.hpp](include/engine/fast_book.hpp) |
| Queue at each price | Doubly linked list of 32-bit slot numbers | [fast_book.hpp](include/engine/fast_book.hpp) |
| Cancel by ID | The ID holds the slot and a use count that exposes stale IDs | [fast_book.hpp](include/engine/fast_book.hpp) |
| Pass data between threads | Lock-free single-producer, single-consumer ring | [spsc_ring.hpp](include/engine/spsc_ring.hpp) |

Tradeoffs: the book uses about 36 MB up front, rejects prices outside its range, and
rejects new orders when its pool is full. If the event queue fills, matching waits,
because losing a trade report would be worse. Zero allocation also requires the caller
to reserve enough space in the trade vector.

## Build and run

Needs CMake 3.25+, Ninja and a C++20 compiler.

```
cmake --preset release && cmake --build --preset release
ctest --preset release
./build/release/throughput --benchmark_repetitions=5
./build/release/latency
./build/release/pipeline
```

The other presets are `debug`, `asan` (address and undefined-behavior sanitizers) and
`tsan` (thread sanitizer).

## Testing

- **Differential testing:** 2.5M random operations run through the fast book and a simple
  STL book, comparing results, trades, best prices and order counts after every one. The
  test also fails if a seed does not exercise each interesting case.
- **Planted bugs:** 11 deliberate bugs in the fast book and bitmap were all caught by the
  differential test. Weakening any one of the ring's four acquire/release operations was
  reported by ThreadSanitizer in 10 of 10 runs. This was done by hand and is not in CI.
- **Allocation test:** replaces `operator new` and counts calls (debug and release only).
- **Real data:** see the next section.

## Nasdaq ITCH replay

`itch_replay` decodes Nasdaq TotalView-ITCH 5.0 and replays chosen stocks through both
books. Each reported execution becomes an incoming IOC order, and the test is whether
this engine fills the same resting order that Nasdaq did.

Data: the first 92.0M messages of the 2019-12-30 sample file, which end at about 10:57 ET.

| Stock | Operations | Executions | Same order filled | Simple book | Fast book |
|---|---|---|---|---|---|
| AAPL | 609,165 | 20,607 | 97.2% | 15.8M/s | 108.1M/s |
| MSFT | 456,292 | 14,886 | 91.4% | 17.7M/s | 129.5M/s |
| SPY | 886,689 | 15,434 | 100.0% | 21.6M/s | 129.9M/s |
| QQQ | 1,104,736 | 9,628 | 97.9% | 20.6M/s | 133.0M/s |
| AMD | 592,818 | 17,516 | 97.2% | 19.1M/s | 152.4M/s |
| INTC | 305,383 | 7,294 | 99.6% | 21.2M/s | 156.2M/s |
| TSLA | 234,783 | 17,387 | 95.7% | 14.1M/s | 127.3M/s |
| AMZN | 205,167 | 6,699 | 91.0% | 13.5M/s | 147.4M/s |
| **Total** | **4,395,033** | **109,451** | **96.4%** | | |

Speeds are the median of three program runs, each itself a median of 7 replays. They
exclude decoding. Background load affected some runs: one QQQ run measured 61.4M/s.

In the mismatches inspected, an order was usually added and executed within the same
nanosecond, ahead of older orders at that price. Special order types that the feed does
not label could explain this, but that is unproven. Hidden orders and auctions are not
modelled, and the few orders with unsupported prices are skipped and counted.

To reproduce it, download a file from <https://emi.nasdaq.com/ITCH/> and run:

```
gunzip -c 12302019.NASDAQ_ITCH50.gz | ./build/release/itch_replay - AAPL MSFT SPY
```

## Benchmarks

Apple M4 (10 cores), macOS, Apple Clang 17, `-O3`. The laptop was on AC power, but other
applications and macOS background tasks were running. Figures are the median of three rounds of 5 runs.

**Book only.** 1M operations from a fixed seed: 52% adds, 33% cancels, 10% aggressive IOC
orders, 5% modifies.

| Resting orders | Simple book | Fast book | Speedup |
|---|---|---|---|
| 1,000 | 16.3M/s | 93.9M/s | 5.8x |
| 10,000 | 12.6M/s | 94.7M/s | 7.5x |
| 100,000 | 10.5M/s | 91.3M/s | 8.7x |

**Pipeline.** 2M commands at 10,000 resting orders. Maximum throughput is 31.5M/s. Latency
runs from when each command was *due* to be sent until the consumer has its reply, which
avoids coordinated omission.

| Sending rate | p50 | p90 | p99 |
|---|---|---|---|
| 1M/s | 166-167 ns | 166-167 ns | 2.8-6.0 us |
| 5M/s | 150 ns | 191-200 ns | 1.9-9.2 us |
| 10M/s | 150 ns | 191-192 ns | 12.1-31.4 us |

Limits:

- **Tail latency is not reliable here.** The table shows the final three rounds; earlier
  rounds, before the last optimizations, reached a p99 of 4.4 ms. macOS cannot pin threads
  to cores. A tuned Linux machine is needed for meaningful p99 and p99.9 figures.
- **The clock moves in steps of about 42 ns**, so the book's single-operation percentiles
  cannot be resolved. Averages of 64 operations have a median of 10.4 ns per operation.
- **The workload is synthetic.** Its mid price never moves, and orders stay within 100
  ticks of it. The ITCH replay is the check against real order flow.

What was tried, including what did not help, is in the
[optimization log](docs/optimization-log.md).
