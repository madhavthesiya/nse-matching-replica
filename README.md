# nse-matching-replica

**Replicating NSE's matching engine in C++20.**

Given NSE's raw log of every order event at the market open on 10 April 2024, can a matching
engine written from scratch produce the same trades NSE actually made, and the same opening
prices?

> **Status:** Stages 1 (matching engine) and 2 (replicating NSE) complete. Stage 3 (speed) is next.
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

## Stage 2: replicating NSE

Every order event of NSE's sample is replayed through the engine in three modes:

| Mode | What it does | Checks |
| --- | --- | --- |
| **O** (oracle) | Applies NSE's *own* trades to our books | No unknown order, no overfill, no crossed book (S2) |
| **A** (auction) | Computes the opening auction ourselves and compares it with NSE's | Price (S3), every order's fill (S4), the 09:15 book |
| **M** (matching) | Our engine decides every trade after 09:15, compared with NSE's trade by trade | S5, with every difference classified (S6) |

**Results** ([replication-2026-12-10-157886685db1.json](results/replication-2026-12-10-157886685db1.json); readable copies in
[results/](results/)):

| | |
| --- | --- |
| Auction price | **344 of 344** instruments; equal to the bhavcopy open for 344 of 344 |
| Auction fills | **15,600 of 15,600** orders filled exactly as NSE did; all 344 fill lists identical, fill by fill |
| 09:15 book built from *our* auction | identical to NSE's |
| Continuous trading, matched before each instrument's first difference | **15,091 of 15,313 trades (98.55%)** |
| ...with re-sync after a difference | 15,296 (99.89%) |
| Instruments that never diverge | 287 of 288 |
| Differences | **1** order event of 139,797, classified: self-trade prevention cancelling the incoming order (inferred; needs client IDs to predict) |
| Engine bugs / unexplained differences | **0 / 0** |
| Independent Python implementation ([tools/python_check](tools/python_check)) | agrees with NSE and with the engine for **430 of 430** instruments ([results/python-check.txt](results/python-check.txt)) |

S5 asks for 100% on trades involving only plain limit, market and IOC orders: 12,081 of 12,089
match. The 8 others are in the one classified event, along with 9 iceberg trades.

**NSE rules found from the data.** NSE publishes the matching principles, not these details.
Each rule has a note in [docs/rules/](docs/rules) with its evidence, and a switch to turn it
off (`replicate --mode M --without RULE`):
- [auction allocation](docs/rules/auction-allocation.md): market orders are filled **last**. The other two candidates get hundreds of orders wrong.
- [disclosed quantity (icebergs)](docs/rules/disclosed-quantity.md): how slices are used up and re-queued. 0 of 2,270 NSE fills break it.
- [market price protection](docs/rules/market-price-protection.md): ±3% of the last price; the minimum band is bounded to 35–185 paise.
- [self-trade prevention](docs/rules/self-trade-prevention.md): NSE cancels the resting order (and, once, the incoming one).
- [stop-loss triggers](docs/rules/stop-loss-trigger.md), [modify quantity](docs/rules/modify-quantity.md), [tick sizes](docs/rules/tick-size.md), [trade timestamps](docs/rules/trade-timestamps.md).

**Speed baseline** ([results/bench-2026-12-10-e44c895897c9.txt](results/bench-2026-12-10-e44c895897c9.txt)).
This times the engine's own work on the 09:15:00–09:15:12 burst: the 138,268 calls Mode M made
into the books, replayed on fresh books, after a check that they reproduce Mode M's trades hash
for hash. Release build (`-O2`), pinned to one WSL2 vCPU, laptop on the charger, other apps closed.

| | ns per order event |
| --- | --- |
| median pass (5 runs × 20 passes) | **283** (the whole burst: 39.6 ms) |
| spread of the 5 run medians | 264 – 322 |
| first, cold pass | 295 |

This is the "before" number for Stage 3. The roughly 20% spread on this laptop (WSL2 on a hybrid
CPU) means smaller changes need the cycle-counter timing and longer runs that Stage 3 adds
first.

```bash
./scripts/replicate.sh       # regenerates everything in results/ from the downloaded data
./scripts/golden_check.sh    # replays and compares with tests/golden/ (used by every Stage 3 change)
./scripts/bench_baseline.sh  # the speed baseline (quiet machine)
./build/release/apps/replicate --mode M --without self-trade   # what one rule is worth
```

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
src/        core/ matching/ auction/ nse/ replay/ testkit/
apps/       replicate, replay_bench, diff_fuzz, nse_stats
tests/      unit/, golden/ (derived hashes of every result)
tools/      python_check/ (independent Python replication)
scripts/    fetch_data.sh, replicate.sh, golden_check.sh, bench_baseline.sh, mutation_check.sh, machine_info.sh
results/    replication and benchmark output, each with machine info
docs/       data-format.md, matching-rules.md, rules/ (inferred NSE rules), decisions/
```

## Honest scope

- One trading day's opening only: the pre-open session and the first 12 seconds of normal trading,
  because that is what NSE's free sample contains.
- NSE rules that are not fully documented (for example stop-loss triggering and disclosed
  quantity) are inferred from the data. Each inference is written up in `docs/rules/` with its
  evidence, and its results are reported separately.
