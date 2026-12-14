# Stage 1: the matching engine core

Tagged `v0.1`. Until v1.1 this was the Stage 1 section of the [README](../../README.md); it was moved here unchanged apart from link paths.

`nse::OrderBook` ([src/matching/order_book.hpp](../../src/matching/order_book.hpp)) is a single-stock
order book with price-time priority. It supports:
- limit, market and IOC orders
- cancel in O(1)
- modify that keeps queue priority only when quantity is reduced at the same price

The rules are written out with worked examples in [docs/matching-rules.md](../matching-rules.md),
and the design choices in [docs/decisions/0002-engine-interface.md](../decisions/0002-engine-interface.md).

**How it's shown to be correct:**

| Check | What it does |
| --- | --- |
| Reference model | `nse::ReferenceBook`: a deliberately naive flat-vector book, simple enough to trust |
| Unit tests | Every worked example and edge case runs on **both** books |
| Differential testing | Random command streams (limit, market, IOC, cancel, modify, invalid input) go to both books. Every event, the best prices after every command, and the full book are compared |
| Invariant checks | After every command in debug builds: FIFO order, level totals, links, index, never crossed |
| Mutation check | Deliberate bugs planted in the engine one at a time; every one must make the tests fail |

```bash
./build/release/apps/diff_fuzz --seeds 20 --commands 500000   # 10M commands, two books
./build/release/bench/bench_order_book                        # Stage 1 baseline timings
```

**Stage 1 results** ([results/stage1-correctness.txt](../../results/stage1-correctness.txt)):
- **10,000,000 random commands over 20 seeds, 3.70 million trades, zero differences** between the two books.
- All 10 planted bugs were caught by the test suite.
- Speed is measured in Stage 3, on NSE's real 09:15 burst rather than synthetic orders. The Stage 1 micro-benchmarks (`bench/`) are kept as a smoke test.
