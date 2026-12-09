# nse-matching-replica

**Replicating NSE's matching engine in C++20.**

Given NSE's raw log of every order event at the market open on 10 April 2024, can a matching
engine written from scratch produce the same trades NSE actually made, and the same opening
prices?

> **Status:** Stage 1 (matching engine core) complete. NSE replication (Stage 2) is next.
> Every number in this README comes from a committed file in `results/`.

## What this project does

1. **Matching engine:** price-time priority, with limit, market and IOC orders, modify and O(1)
   cancel. Verified against a slow reference model on millions of random operations.
2. **Opening auction:** rebuilds NSE's 09:00–09:08 pre-open order book for each stock and
   computes the opening price using NSE's published call-auction rules. Checked against NSE's
   auction trades and the official opening prices in NSE's bhavcopy.
3. **Continuous trading:** replays the first 12 seconds after 09:15 (about 140,000 order events
   across 561 stocks) through the engine and compares every trade (buyer, seller, price,
   quantity) with NSE's own trade log.
4. **Speed:** per-event latency on that opening burst, measured with the CPU's cycle counter,
   with zero heap allocations in the hot path.

## Stage 1: the matching engine core

`nse::OrderBook` ([src/matching/order_book.hpp](src/matching/order_book.hpp)) is a single-stock
order book with price-time priority. It supports:
- limit, market and IOC orders
- cancel in O(1)
- modify that keeps queue priority only when quantity is reduced at the same price

The rules are written out with worked examples in [docs/matching-rules.md](docs/matching-rules.md),
and the design choices in [docs/decisions/0002-engine-interface.md](docs/decisions/0002-engine-interface.md).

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

**Stage 1 results** ([results/stage1-correctness.txt](results/stage1-correctness.txt)):
- **10,000,000 random commands over 20 seeds, 3.70 million trades, zero differences** between the two books.
- All 10 planted bugs were caught by the test suite.
- Speed numbers are intentionally not published yet. The Stage 1 benchmarks are a baseline, re-run in the same session as the Stage 3 optimisations so that before and after are measured under identical conditions.

## Data

The input is NSE's free public sample of historical order and trade data, covering the first
15 minutes of 10 April 2024, plus that day's bhavcopy. **No NSE data is stored in this repository.**
`scripts/fetch_data.sh` downloads the files from NSE, verifies their SHA-256 checksums and
checks every record's length.

```bash
./scripts/fetch_data.sh          # data goes to ~/data/nse (override with NSE_DATA_DIR)
```

The record layout is documented in [docs/data-format.md](docs/data-format.md).

## Build and test

Requires GCC 13+ or Clang 18+, CMake 3.25+ and Ninja.

```bash
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan
```

| Preset | Use |
| --- | --- |
| `debug` | Development; expensive invariant checks on |
| `asan-ubsan` | AddressSanitizer + UndefinedBehaviorSanitizer; run before every commit |
| `release` | `-O2`, for benchmarks |
| `release-native` | `-O2 -march=native`, for final numbers |

## Repository layout

```
src/        core/ matching/ nse/ replay/ compare/ util/   (added as they are written)
tests/      unit/ diff/ golden/ fuzz/ replication/
scripts/    fetch_data.sh, machine_info.sh
results/    replication and benchmark output, each with machine info
docs/       data-format.md, matching-rules.md, rules/ (inferred NSE rules), decisions/
```

## Honest scope

- One trading day's opening only: the pre-open session and the first 12 seconds of normal trading,
  because that is what NSE's free sample contains.
- NSE rules that are not fully documented (for example stop-loss triggering and disclosed
  quantity) are inferred from the data. Each inference is written up in `docs/rules/` with its
  evidence, and its results are reported separately.
