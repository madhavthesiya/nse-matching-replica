# nse-matching-replica

**Replicating NSE's matching engine in C++20.**

Given NSE's raw log of every order event at the market open on 10 April 2024, can a matching
engine written from scratch produce the same trades NSE actually made, and the same opening
prices?

> **Status:** Stages 1 (matching engine), 2 (replicating NSE) and 3 (speed: 2.2× faster, zero heap
> allocations in the hot path) complete. Stage 4 (the engine's output published as NSE's
> MTBT feed over UDP multicast, with recovery) complete: tagged `v1.0`. Stage 5 (the same
> engine on NSE's F&O sample, multi-leg orders included) complete: tagged `v1.1`.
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
5. **Market-data feed:** publishes what the engine did as NSE's tick-by-tick multicast feed
   (MTBT), on two lines, with tick recovery and snapshots. A feed handler rebuilds every
   book from it, and is checked message by message under packet loss of up to 50% per line.
6. **Futures and options:** replays NSE's F&O sample of the same day (2,209 stock futures and
   options contracts) through the same engine, including 2-leg and 3-leg orders, and compares
   every trade with NSE's.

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
- Speed is measured in Stage 3, on NSE's real 09:15 burst rather than synthetic orders. The Stage 1 micro-benchmarks (`bench/`) are kept as a smoke test.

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

## Stage 3: speed

**Result, original engine against final, measured in the same quiet session**
([batch 3](results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt)):

| per order event | original | final | |
| --- | --- | --- | --- |
| throughput (ns) | 232.9 | **105.7** | 2.2× faster |
| p50 latency (ns) | 201 | 107 | 1.9× |
| p99 latency (ns) | 951 | 403 | 2.4× |
| p99.9 latency (ns) | 5,213 | 807 | 6.5× |
| p99, first (cold) pass (ns) | 1,313 | 491 | 2.7× |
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

Batch 1 ([file](results/bench-compare-2026-12-12-1d57427632d9..2768ea8e73a2.txt)):

| change | ns/event | p50 | p99 | p99.9 | cold p99 | instr. / event | L1 misses / event | mispredicts / event | heap allocs / pass |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| original (`std::map` levels, `unordered_map` index, `new` per order) | 239.5 | 207 | 956 | 5403 | 1413 | 900 | 13.5 | 8.4 | 300,068 |
| bench reuses books between passes | 273.9 | 248 | 1282 | 3350 | 1468 | 816 | 13.7 | 7.6 | 300,060 |
| 1: orders from a free-list pool | 213.8 | 214 | 930 | 2336 | 1127 | 737 | 13.8 | 7.0 | 183,959 |
| 2: open-addressing order index | 157.3 | 171 | 705 | 1452 | 850 | 546 | 11.3 | 7.6 | 67,283 |
| 3: sorted array of price levels, binary search | 125.6 | 137 | 487 | 995 | 560 | 501 | 10.9 | 9.4 | 0 warm |
| 3b: same, scan from the best price | 115.4 | 120 | 523 | 1037 | 684 | 557 | 10.8 | 6.7 | 0 warm |

Batch 2 ([file](results/bench-compare-2026-12-12-b1942da45d77..30e3b74b1d0e.txt)):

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

Batch 3 ([file](results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt)):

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
  [tests/unit/test_zero_alloc.cpp](tests/unit/test_zero_alloc.cpp) keeps that true in CI.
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

The Stage 2 speed baseline above (283 ns) was measured on a different day, on new books each
pass. Use the same-session numbers in this section for comparisons.

```bash
scripts/bench_compare.sh prepare 1d57427 HEAD   # build each revision (any machine state)
scripts/bench_compare.sh run 1d57427 HEAD       # time them (quiet machine)
scripts/profile_cachegrind.sh HEAD              # simulated cache and branch profile
```

## Stage 4: the feed on the network

The engine's run on the sample is published the way NSE publishes its market: as an MTBT
feed (NSE's multicast tick-by-tick format, from its published spec), carried over UDP
multicast on two lines. A feed handler rebuilds the book from it. Everything runs on one
machine over the loopback interface.

```
engine (Mode M) ──> mtbt_encode ──> feed.mtbt ──> mtbt_sender ══ line A ══╗
                                                  │           ══ line B ══╬══> mtbt_receiver ──> book
                                                  └─ recovery server (TCP) <──── gaps, snapshots
```

| Part | What it does | Where |
| --- | --- | --- |
| Encoder | Turns every order the engine accepted and every trade it made into MTBT messages, on 4 streams | [docs/nse-format.md](docs/nse-format.md) |
| Sender | Pacing (full speed, fixed rate, or the exchange's own timing); line B 200 µs behind A; heartbeats; seeded fault injection (drops, bursts, duplicates, reordering) | [docs/network.md](docs/network.md) |
| Receiver | Takes the first copy from either line, puts packets back in order in a fixed ring, applies them to its book. Version A: one thread. Version B: a receiving thread and an applying thread joined by a lock-free SPSC ring | [docs/network.md](docs/network.md) |
| Recovery | A message lost on both lines is asked for again over TCP, within the spec's limits (300,000 messages per request, 10 ms between requests). A stream too far behind loads a snapshot instead | [docs/recovery.md](docs/recovery.md) |

The spec leaves some cases open: icebergs, market-order remainders, and a timestamp field
listed as 4 bytes that must be 8. Each one is a written assumption in
[docs/nse-format.md](docs/nse-format.md), not presented as NSE's behaviour.

**The feed is right** ([results/stage4-encoder-check.txt](results/stage4-encoder-check.txt)).
The feed has 281,825 messages: 189,471 new orders, 61,634 modifies, 15,390 cancels and
15,330 trades. Decoded from disk alone:

- the receiver's book equals the engine's after every one of the 139,797 events;
- the 09:15 opening books of all 607 instruments equal the engine's, and their order counts equal the golden file from Stage 2;
- the books at the end of the sample are all equal too.

**It survives the network.** In every run below, the receiver's book is checked against the
feed file after **every message** (all 281,825 states), and then instrument by instrument.

- [results/stage4-udp-run.txt](results/stage4-udp-run.txt): 11 scenarios, all pass. They include:
  - line A silent (B carries everything);
  - 5% drops, bursts of 16, duplicates and reordering on *both* lines;
  - a receiver that joins 2 s late and starts from snapshots;
  - both lines losing 1% with recovery switched off: it stops at the first gap it cannot fill, with nothing applied wrongly.
- [results/stage4-loss-sweep.txt](results/stage4-loss-sweep.txt): **54 of 54 runs** complete and verified, from 0 to 50% loss per line (independently on each line, plus duplicates and reordering), at 100K messages a second with the sender on schedule in every run, 3 seeds each.

**Where it breaks.** On this sample, completion never fails: the whole feed fits in one
recovery request. Latency breaks, between 1% and 5% loss per line
([docs/recovery.md](docs/recovery.md)):

| loss per line | recovery | median send → applied | p99 | resent |
| --- | --- | --- | --- | --- |
| 1% | ticks | 4.4 µs | 3.8 ms | 0.1% of the feed |
| 5% | ticks | 8.5 ms | 671 ms | 54.7% |
| 5% | ticks + snapshots | 6.4 ms | 176 ms | 39.3% |
| 50% | ticks | 314.6 ms | 2.08 s | 99.5% |
| 50% | ticks + snapshots | 14.4 ms | 696 ms | 40.4% |

The arithmetic explains it. Messages lost on both lines open holes at p² × 100,000 a
second, and the 10 ms rule allows about 100 requests a second. The two meet near 3.2%:
above it, the receiver must ask for wide spans and gets most of them back as duplicates.
Medians of 3 seeds, with heavy apps closed.

**Latency, and what each way of reading the sockets costs**
([docs/network.md](docs/network.md#results-quiet-machine),
[results/stage4-latency-2026-12-13-1bdedf416359.txt](results/stage4-latency-2026-12-13-1bdedf416359.txt)).
One-way, from the moment a packet left the sender to the moment its message was applied to the
book, over loopback on this laptop. The real feed at a steady 25K messages a second, medians of
3 repetitions in rotated order, all 84 runs verified message by message:

| receiver | median | p99 | CPU used |
| --- | --- | --- | --- |
| Version A (one thread), busy-polling | **4.0 µs** | 70.7 µs | 1.06 cores |
| Version A, blocking in `epoll_wait` | 33.3 µs | 92.2 µs | 0.29 cores |
| Version B (two threads + SPSC ring), busy-polling | 5.8 µs | 64.5 µs | 2.18 cores |
| Version B, blocking | 30.0 µs | 124.9 µs | 1.30 cores |

- **The noise floor:** the same configuration measured twice per repetition differed by 0.4 µs (9%) at the median and 17% at p99.
- **Busy-polling buys about 29 µs** of median for three quarters of a core: with a packet every 40 µs, a blocking receiver wakes up for nearly every message.
- **`recvmmsg`** (up to 32 datagrams per system call) did not lower the median at these rates; packets rarely queue. It halves the system calls of a blocking receiver (0.91 per datagram against 1.91).
- **Version B** costs 1.8 µs at the median when nothing is lost, and its value is under loss: in the heavy-loss scenario it dropped nothing in the kernel where Version A dropped 435.
- **At full speed, the sender is the limit** (106–127K packets per line per second over loopback). The only kernel drops in 18 full-speed runs were 88 packets in one run with the default 212,992-byte buffer cap; with a 32 MB cap, none.

**Tested like the engine.** Every part has unit tests, and the feed runs end to end over
loopback multicast in CI. The SPSC ring and Version B also run under ThreadSanitizer.
`scripts/mutation_check_stage4.sh` plants 107 bugs in the encoder, the book builder and
the network code, one at a time, and every one must make a test fail. Five are threading
bugs that x86 hides from ordinary tests: four weakened memory orderings, and a ring slot
freed before it is read. Those five are built under ThreadSanitizer.

```bash
scripts/encoder_check.sh    # build the feed, check it from its bytes alone
scripts/feed_run.sh         # the 11 network scenarios
scripts/loss_sweep.sh       # 0-50% loss per line
scripts/latency_run.sh      # the latency harness (quiet machine)
```

## Stage 5: the F&O sample

The same engine, unchanged apart from one new operation, replays NSE's free **futures and
options** sample of the same day. Its scope is small and stated plainly: one of the several files
NSE splits the F&O day into, so **28 stock underlyings, no index contracts**; 2,209 contracts with
order events; 299,770 order events from 09:15:00.018 to 09:15:12.524; **1,384 trades** that can be
replicated (the trade file runs on to 10:31, but the orders behind those later trades are not in
the sample). Every book starts empty at 09:15: there is no pre-open in F&O
([results/nse-stats-fo.txt](results/nse-stats-fo.txt)).

What F&O does differently is kept in the NSE adapter, each with its evidence in
[docs/rules/](docs/rules) and [docs/data-format.md](docs/data-format.md):
- Quantities are in shares, although NSE's spec says lots. Every quantity is a multiple of one
  lot per underlying (futures and options give the same lot for 28 of 28).
- The disclosed-quantity field is not an iceberg: it is 0, the whole quantity, or (8 records)
  what is left of it.
- A trade carries the jiffy of the event that caused it (CM: usually 1 to 6 jiffies later).
- No market price band appears: CM's band would have stopped 4 of the 48 F&O market orders, and
  the furthest F&O fill went 21.66% past the last price.
- Spread orders are kept out of the books (NSE matches them in a separate spread book; none
  trade in the sample).
- **Multi-leg orders.** 4,714 orders with 2 or 3 legs, each leg on its own contract. They are
  not all-or-none, and the legs are not separate orders: every leg trades the same number of
  units (the legs' quantity ratio times one lot), the most that every leg's book can fill at its
  limit, and the rest is cancelled ([docs/rules/multi-leg-orders.md](docs/rules/multi-leg-orders.md)).
  The engine got one generic operation for it (`execute_multi_leg`, plus `fillable` and
  `add_leg`), checked against the reference model like everything else.

**Results** (the `fo` object of
[results/replication-2026-12-14-36a0f7653c6e.json](results/replication-2026-12-14-36a0f7653c6e.json);
readable copies in [results/fo-oracle-mode-o.txt](results/fo-oracle-mode-o.txt) and
[results/fo-matching-mode-m.txt](results/fo-matching-mode-m.txt)):

| | |
| --- | --- |
| Mode O: NSE's own trades applied to our books | all 1,384 apply; S2 0 failures |
| Multi-leg rule against NSE's own fills | **4,714 of 4,714** orders; 0 failures (41 of them traded) |
| Mode M: trades matched before each contract's first difference | **1,384 of 1,384** (plain 1,279, stop-loss 7, multi-leg 98) |
| Order events giving NSE's fills and NSE's book | 299,767 of 299,767 |
| Contracts that never diverge | 234 of 234 |
| Engine bugs / unexplained differences | **0 / 0** |
| Independent Python implementation | agrees with NSE and with the engine on all 234 contracts and 1,384 trades, and with NSE's book on all 2,177 non-empty books at the window's end ([results/python-check-fo.txt](results/python-check-fo.txt)) |
| Multi-leg differential fuzz | 20 seeds × 500,000 commands over 4 books, 10% of them multi-leg orders (999,645; 44,837 traded every unit, 4,685 some): zero differences from the reference model ([results/stage5-multileg-fuzz.txt](results/stage5-multileg-fuzz.txt)) |

With the multi-leg rule switched off (every leg sent as its own IOC order), 513 of the 1,384
trades matched before the first difference, and 116 of 234 contracts never diverged
([results/fo-matching-mode-m-without-multi-leg.txt](results/fo-matching-mode-m-without-multi-leg.txt)).

**Speed**, measured as in Stage 3, in one quiet session
([file](results/bench-compare-2026-12-14-b353f6455db6..36a0f7653c6e.txt)). Each Stage 5.5 entry
was measured twice (A/A):

| per order event | ns/event | round range | p50 | p99 | p99.9 | heap allocs, warm passes |
| --- | --- | --- | --- | --- | --- | --- |
| CM, v1.0 | 109.3 | 106.7–112.2 | 111 | 411 | 791 | 0 |
| CM, Stage 5.5 | 112.6 | 110.0–116.3 | 108 | 403 | 806 | 0 |
| CM, Stage 5.5 (A/A) | 112.6 | 110.6–115.7 | 110 | 410 | 810 | 0 |
| F&O, Stage 5.5 | 67.9 | 65.2–71.3 | 78 | 250 | 421 | 0 |
| F&O, Stage 5.5 (A/A) | 67.9 | 65.8–69.6 | 78 | 250 | 416 | 0 |

On the cash market, Stage 5.5 is 3.3 ns per event (3.0%) slower than v1.0 at the median. That is
inside the 2–4 ns Stage 3 measured as noise, and the round ranges overlap, so by Stage 3's rule it
is no change; it is not shown to be zero. The F&O replay (280,983 timed engine calls on 2,288
books that start empty) also allocates nothing after its first pass. Its ns/event is not
comparable with the cash market's: the workloads differ (for example, 1,193 of its 280,983 timed
events are entries that trade, against 6,740 of 137,341 in CM).

```bash
./build/release/apps/replicate --segment fo --mode O     # or --mode M
./build/release/apps/replicate --segment fo --mode M --without multi-leg
python3 -I tools/python_check/check.py --segment fo
./build/release/apps/diff_fuzz --books 4 --multi-leg-pct 10 --seeds 20 --first-seed 1000 --commands 500000
./build/release/apps/replay_bench --data-dir ~/data/nse --segment fo
```

## Data

The input is NSE's free public sample of historical order and trade data, covering the first
15 minutes of 10 April 2024, plus that day's bhavcopy: the cash market's files, and one of the
files NSE splits the F&O day into (Stage 5). **No NSE data is stored in this repository.**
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
| `release-native` | `-O2 -march=native` |
| `release-o3`, `release-lto`, `release-all` | `-O3`; link-time optimisation; `-O3 -march=native` with LTO (Stage 3 measured none as faster than `-O2`) |
| `tsan` | ThreadSanitizer, for the threaded tests: `setarch "$(uname -m)" -R ./build/tsan/tests/unit_tests "[spsc],[pipeline],[recovery],[snapshot]"` |

## Repository layout

```
src/        core/ matching/ auction/ nse/ replay/ testkit/ timing/
            mtbt/ (the MTBT codec) feed/ (feed builder, receiver's book) net/ (sender, receiver, recovery)
apps/       replicate, replay_bench, diff_fuzz, nse_stats, mtbt_encode, mtbt_sender, mtbt_receiver
tests/      unit/, golden/ (derived hashes of every result)
tools/      python_check/ (independent Python replication, cash market and F&O)
scripts/    fetch_data.sh, replicate.sh, golden_check.sh, bench_baseline.sh, bench_compare.sh,
            profile_cachegrind.sh, mutation_check.sh, mutation_check_stage4.sh, machine_info.sh,
            encoder_check.sh, feed_run.sh, loss_sweep.sh, latency_run.sh
results/    replication, benchmark and feed output, each with machine info
docs/       data-format.md, matching-rules.md, rules/ (inferred NSE rules), decisions/,
            nse-format.md, network.md, recovery.md
```

## Honest scope

- One trading day's opening only: the pre-open session and the first 12 seconds of normal trading,
  because that is what NSE's free sample contains.
- NSE rules that are not fully documented (for example stop-loss triggering and disclosed
  quantity) are inferred from the data. Each inference is written up in `docs/rules/` with its
  evidence, and its results are reported separately.
- F&O covers one of NSE's split F&O files only: 28 stock underlyings, no index futures or
  options, no pre-open, and the first 12.5 seconds after 09:15. Spread orders are kept out of
  the books, and none trade in the sample, so NSE's spread book is not replicated. The
  multi-leg rule is inferred from NSE's fills, and only 41 of the 4,714 multi-leg orders traded.
- The feed is NSE's published MTBT format, but it carries this engine's output, not NSE's
  own feed, and it was never tested against NSE's systems. It runs over loopback on one
  laptop (WSL2): no network card, no switch, no kernel bypass. Its latencies describe this
  machine's kernel path, not a colocated feed handler.
