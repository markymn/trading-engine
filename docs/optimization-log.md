# Optimization log

Each change was compared with the original by alternating runs, so that background noise
affected every version equally. Values are medians of 7 rounds on an Apple M4 at 10,000
resting orders.

Starting point: book 11.29 ns per operation, pipeline 23.2M commands/s.

| Change | Book | Pipeline | Decision |
|---|---|---|---|
| Ring consumer publishes its position in groups | 11.29 ns | **29.4M/s** | Kept |
| Check for a cross before entering the match loop | **10.49 ns** | 24.0M/s | Kept |
| Publish all of a command's events together | 11.28 ns | 23.2M/s | Rejected: no gain |
| The same, on top of grouped publishing | 11.29 ns | 30.2M/s | Rejected: 3% is not worth the code |
| Cache the best price in the bitmap | 12.24 ns | 23.0M/s | Rejected: slower |
| `-mcpu=native` | 11.29 ns | 23.1M/s | Rejected: no gain |

**What pointed to the queues:** replacing the book with one that does nothing only raised
the pipeline from about 23M/s to about 29M/s, so matching was not the main limit.

## Measurement mistakes found along the way

- **Drained book.** The first workload emptied the book and reported up to 145M
  operations/s for the *simple* book, because most orders hit nothing.
  `tests/workload_test.cpp` now fails if the depth drifts more than 10%.
- **ThreadSanitizer at `-O0`.** It passed a ring whose memory ordering had been broken on
  purpose. At `-O1` it caught every broken version, so the `tsan` preset uses `-O1`.
