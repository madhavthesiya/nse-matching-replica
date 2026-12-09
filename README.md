# nse-matching-replica

**Replicating NSE's matching engine in C++20.**

Given NSE's raw log of every order event at the market open on 10 April 2024, can a matching
engine written from scratch produce the same trades NSE actually made, and the same opening
prices?

> **Status:** setup (Week 0). No results yet. Every number in this README will come from a
> committed file in `results/`.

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
