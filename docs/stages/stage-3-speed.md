# Stage 3: speed

Tagged `v0.3`. Until v1.1 this was the Stage 3 section of the [README](../../README.md); it was moved here unchanged apart from link paths, one
cross-reference, and four latency ratios that were rounded up and are now truncated.

**Result, original engine against final, measured in the same quiet session**
([batch 3](../../results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt)):

| per order event | original | final | |
| --- | --- | --- | --- |
| throughput (ns) | 232.9 | **105.7** | 2.2× faster |
| p50 latency (ns) | 201 | 107 | 1.8× |
| p99 latency (ns) | 951 | 403 | 2.3× |
| p99.9 latency (ns) | 5,213 | 807 | 6.4× |
| p99, first (cold) pass (ns) | 1,313 | 491 | 2.6× |
| heap allocations in a warm pass | 300,068 | **0** | |

**How it is measured.** `apps/replay_bench` replays the engine calls Mode M makes on the
09:15:00–09:15:12 burst (139,797 order events across 561 stocks) and checks, before timing, that
they reproduce Mode M's trades hash for hash. Throughput is wall-clock time per pass ÷ events.
Latency is per event, timed with `rdtsc` (calibrated, its own cost of about 20 ns included in each value).
Release build (`-O2`), pinned to one WSL2 vCPU, laptop on the charger, every other app closed.
`scripts/bench_compare.sh` runs several commits in one session, in rotated order, so a slow
patch of the machine hits all of them. One entry is always measured twice (an A/A pair): the gap
between the two shows the noise, about 2–4 ns per event and 7–11% on p99/p99.9. Differences
smaller than that are reported as no change. Cache and branch figures are from cachegrind:
**simulated**, because WSL2 has no hardware performance counters.

**One change at a time.** Each change was checked by the golden check (every NSE result
identical) and measured. Rows are comparable only within a batch (one session).

Batch 1 ([file](../../results/bench-compare-2026-12-12-1d57427632d9..2768ea8e73a2.txt)):

| change | ns/event | p50 | p99 | p99.9 | cold p99 | instr. / event | L1 misses / event | mispredicts / event | heap allocs / pass |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| original (`std::map` levels, `unordered_map` index, `new` per order) | 239.5 | 207 | 956 | 5403 | 1413 | 900 | 13.5 | 8.4 | 300,068 |
| bench reuses books between passes | 273.9 | 248 | 1282 | 3350 | 1468 | 816 | 13.7 | 7.6 | 300,060 |
| 1: orders from a free-list pool | 213.8 | 214 | 930 | 2336 | 1127 | 737 | 13.8 | 7.0 | 183,959 |
| 2: open-addressing order index | 157.3 | 171 | 705 | 1452 | 850 | 546 | 11.3 | 7.6 | 67,283 |
| 3: sorted array of price levels, binary search | 125.6 | 137 | 487 | 995 | 560 | 501 | 10.9 | 9.4 | 0 warm |
| 3b: same, scan from the best price | 115.4 | 120 | 523 | 1037 | 684 | 557 | 10.8 | 6.7 | 0 warm |

Batch 2 ([file](../../results/bench-compare-2026-12-12-b1942da45d77..30e3b74b1d0e.txt)):

| change | ns/event | p50 | p99 | p99.9 | cold p99 | instr. / event | L1 misses / event | mispredicts / event |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 3: binary search | 123.4 | 135 | 475 | 971 | 699 | 501 | 10.9 | 9.4 |
| 3b: full scan from the best | 113.3 | 116 | 502 | 984 | 799 | 557 | 10.8 | 6.7 |
| 3c: scan 8 levels, then binary search | 118.3 | 124 | 461 | 933 | 558 | 512 | 10.8 | 8.8 |
| 3d: scan 32 levels, then binary search (kept) | 115.8 | 120 | 491 | 1003 | 646 | 528 | 10.7 | 7.4 |
| 5: an order is one 64-byte cache line | 116.1 / 114.4 (A/A) | 121 | 517 / 481 | 1086 / 972 | 869 / 636 | 533 | 10.1 | 7.1 |
| 5 with `-O3` | 112.5 | 120 | 467 | 902 | 612 | | | |
| 5 with `-march=native` | 117.5 | 123 | 508 | 1079 | 586 | | | |
| 5 with link-time optimisation | 113.7 | 120 | 497 | 1015 | 606 | | | |
| 5 with all three | 113.7 | 119 | 492 | 1015 | 632 | | | |

Batch 3 ([file](../../results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt)):

| change | ns/event | p50 | p99 | p99.9 | cold p99 | instr. / event | L1 misses / event | mispredicts / event |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| original | 232.9 | 201 | 951 | 5213 | 1313 | 900 | 13.5 | 8.4 |
| 5 (before change 4) | 112.5 | 121 | 460 | 921 | 533 | 533 | 10.1 | 7.1 |
| 4: order book templated on its listener (no virtual call) | 115.9 | 121 | 465 | 900 | 585 | 528 | 10.0 | 7.2 |
| 6: prefetch the next message's index slot (final) | 105.7 / 101.9 (A/A) | 107 | 403 / 413 | 807 / 826 | 491 / 485 | 597 | 10.1 | 7.9 |
| 6 with `-O3` | 100.9 | 106 | 402 | 836 | 506 | | | |

**What each result taught.**

- **Data structures did almost all of it.** The pool, the flat hash index and the level array
  took the engine from 274 to 126 ns per event and its warm passes to zero heap allocations.
  [tests/unit/test_zero_alloc.cpp](../../tests/unit/test_zero_alloc.cpp) keeps that true in CI.
- **Measure the assumption.** "Most activity is at the best price" is only half true here: the
  median level lookup lands 8 levels from the best, and 7% land 65 or more away. A full scan from
  the best was fastest on average. A bounded scan (32 levels, then binary search) is as fast
  within the noise and caps the worst case.
- **A difference inside the noise is not a result.** Batch 1 suggested the full scan has worse
  tails (+7% p99). The A/A pair in batch 2 showed 7% is the noise, so that claim was withdrawn.
- **Changes that did not help** stay in the tables: the 64-byte order (cachegrind predicted 6%
  fewer L1 misses, the clock saw nothing), templating the listener (the virtual call is gone from
  the assembly, but it was always predicted correctly), and every compiler flag. The build stays
  at plain `-O2`.
- **Check the binary.** The first prefetch commit did nothing: its cachegrind profile matched
  the previous commit instruction for instruction. GCC treats `__builtin_prefetch` as free of side
  effects, marks a function that only prefetches as pure, and deletes calls to it. Forcing the
  function inline fixed it, and prefetching then gave the last 10%.
- The harness change (reusing books between passes) made the original engine 14% slower,
  probably because freed and re-allocated nodes end up scattered in memory (not verified). Every
  change was judged against the slower number, and the headline compares against the original.

The Stage 2 speed baseline ([Stage 2](stage-2-replication.md), 283 ns) was measured on a different day, on new books each
pass. Use the same-session numbers in this section for comparisons.

```bash
scripts/bench_compare.sh prepare 1d57427 HEAD   # build each revision (any machine state)
scripts/bench_compare.sh run 1d57427 HEAD       # time them (quiet machine)
scripts/profile_cachegrind.sh HEAD              # simulated cache and branch profile
```
