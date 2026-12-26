<h1 align="center">nse-matching-replica</h1>

<p align="center">
  <strong>A C++20 replica of NSE's matching engine, checked trade by trade against NSE's own tick-by-tick data.</strong><br>
  Cash market and futures &amp; options, plus NSE's MTBT market-data feed over UDP multicast with recovery.<br>
  Every number here links to the committed file it came from.
</p>

<p align="center">
  <a href="https://github.com/madhavthesiya/nse-matching-replica/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/madhavthesiya/nse-matching-replica/actions/workflows/ci.yml/badge.svg"></a>
  <a href="https://github.com/madhavthesiya/nse-matching-replica/tags"><img alt="Tag: v1.1" src="https://img.shields.io/badge/tag-v1.1-blue"></a>
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-blue">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-green"></a>
</p>

<p align="center">
  <a href="#results">Results</a> &nbsp;·&nbsp;
  <a href="#how-it-works">How it works</a> &nbsp;·&nbsp;
  <a href="#reproduce">Reproduce</a> &nbsp;·&nbsp;
  <a href="#nse-rules-found-from-the-data">NSE rules</a> &nbsp;·&nbsp;
  <a href="#documentation">Documentation</a>
</p>

<p align="center">
  <a href="https://youtu.be/m0761fsswmA"><img src="docs/demo/preview.gif" width="800" alt="One real three-leg Kotak Bank order. Filled leg by leg, the engine trades 800, 4,000 and 400 shares, but NSE traded 400 on every leg. With the multi-leg rule on, the engine gives the same fills as NSE."></a><br>
  <a href="https://youtu.be/m0761fsswmA"><b>Watch the 72-second demo</b></a> &nbsp;·&nbsp;
  <a href="https://youtu.be/b3GwXCNIMNA">Full version, 2 min 12 s</a>
</p>

## Results

Given NSE's raw log of every order event at the market open on 10 April 2024 (its free public
sample), does an engine written from scratch make the same trades NSE made?

| | Result | Source |
| --- | --- | --- |
| Opening auction, cash market | **344 of 344** opening prices equal NSE's official open; **15,600 of 15,600** orders filled exactly as NSE did | [replication](results/replication-2026-12-14-36a0f7653c6e.json), [Mode A](results/auction-mode-a.txt) |
| Continuous trading, cash market | **15,091 of 15,313** trades (98.55%) identical before each stock's first difference; **1** differing order event of 139,797, classified | [Mode M](results/matching-mode-m.txt) |
| Futures and options | **1,384 of 1,384** trades identical, 2- and 3-leg orders included; 299,767 of 299,767 order events give NSE's fills and book | [F&O Mode M](results/fo-matching-mode-m.txt) |
| Speed, engine only | **232.9 → 105.7 ns** per order event (2.2×); p99.9 5,213 → 807 ns (6.4×) | [same-session comparison](results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt) |
| Heap allocations in a warm pass | **300,068 → 0**, kept at zero by a test | [same file](results/bench-compare-2026-12-12-1d57427632d9..22afbf52ac1c.txt), [test](tests/unit/test_zero_alloc.cpp) |
| Market-data feed under packet loss | **54 of 54** runs rebuild every book exactly, at 0–50% loss on each of two lines | [loss sweep](results/stage4-loss-sweep.txt) |
| Independent check | A separate Python replica agrees on **430 of 430** instruments and **234 of 234** F&O contracts | [CM](results/python-check.txt), [F&O](results/python-check-fo.txt) |

Speed: Intel Core Ultra 5 125H laptop, WSL2, GCC 13.3 at `-O2`, one pinned vCPU; original and
final engine timed in one quiet session, where the same binary measured twice differs by about
2–4 ns. [How it is measured](docs/stages/stage-3-speed.md).

## How it works

```mermaid
flowchart LR
    data["NSE tick-by-tick sample<br/>orders + trades, 10 Apr 2024"]
    adapter["NSE adapter<br/>record layouts, inferred NSE rules"]
    engine["Matching engine<br/>price-time, auction, multi-leg"]
    check["Trade-by-trade check<br/>against NSE's trade log"]
    enc["MTBT encoder"]
    rx["Feed handler<br/>rebuilds every book"]
    rec["Recovery server (TCP)"]
    data --> adapter --> engine --> check
    engine --> enc -- "UDP multicast, lines A + B" --> rx
    rx -. gap or snapshot request .-> rec
    rec -. resent messages .-> rx
```

The engine ([src/matching](src/matching)) knows nothing about NSE: price-time priority, limit,
market and IOC orders, O(1) cancel, modify, the call auction, and one multi-leg operation.
Everything NSE-specific (record layouts, the market price band, self-trade prevention, quantity
translation) lives in the NSE adapter ([src/nse](src/nse), [src/replay](src/replay)), each rule
with a switch to turn it off. Three replay modes check it against NSE:

| Mode | What it does | Checks |
| --- | --- | --- |
| **O** (oracle) | Applies NSE's *own* trades to our books | No unknown order, no overfill, no crossed book (S2) |
| **A** (auction) | Computes the opening auction ourselves and compares it with NSE's | Price (S3), every order's fill (S4), the 09:15 book |
| **M** (matching) | Our engine decides every trade after 09:15, compared with NSE's trade by trade | S5, with every difference classified (S6) |

> [!IMPORTANT]
> **Scope.** One trading day's opening: NSE's free sample covers the pre-open and the first
> 12 seconds of trading. F&O is one of the files NSE splits that day into (28 stock underlyings,
> no index contracts). The feed runs over loopback on one laptop. [Honest scope](#honest-scope).

## Inside

<table>
  <tr>
    <td width="50%" valign="top">
      <b>Rules NSE doesn't publish, inferred from the data</b><br>
      Icebergs re-queue a full slice at the back; market orders get a ±3% band with a 35–185 paise floor; a stop-loss trigger is logged as a repeated entry record. Each rule is written up with the evidence and counts behind it. <a href="#nse-rules-found-from-the-data">The rules</a>
    </td>
    <td width="50%" valign="top">
      <b>Multi-leg orders: not all-or-none</b><br>
      The hypothesis was all-or-none; 35 partly filled orders ruled it out. Every leg trades the same number of whole-lot units, and 4,714 of 4,714 orders fit. <a href="docs/rules/multi-leg-orders.md">The evidence</a>
    </td>
  </tr>
  <tr>
    <td valign="top">
      <b>2.2× faster, one change at a time</b><br>
      An order pool, a flat hash index, a sorted array of price levels and a prefetch, each checked against the golden results and timed beside an A/A noise pair. Changes that didn't help stay in the tables. <a href="docs/stages/stage-3-speed.md">All three batches</a>
    </td>
    <td valign="top">
      <b>A feed that survives 50% loss</b><br>
      NSE's MTBT format over UDP multicast on two lines, with TCP tick recovery and snapshots. The receiver's book is checked after every one of 281,825 messages. <a href="docs/stages/stage-4-feed.md">The feed</a>
    </td>
  </tr>
  <tr>
    <td valign="top">
      <b>Tested by trying to break it</b><br>
      10,000,000 random commands against a naive reference model with zero differences; 149 planted bugs, every one caught; ASan, UBSan and TSan. <a href="#how-its-tested">How it's tested</a>
    </td>
    <td valign="top">
      <b>Same engine, second segment</b><br>
      F&amp;O: 2,209 contracts from empty books, quantities in shares although the spec says lots, and a disclosed-quantity field that isn't an iceberg. The engine gained one operation. <a href="docs/stages/stage-5-fo.md">F&amp;O</a>
    </td>
  </tr>
</table>

> [!TIP]
> **If you read one page:** [multi-leg orders](docs/rules/multi-leg-orders.md), where NSE's
> own fills ruled out the obvious hypothesis and pointed to the rule that fits every order.

## Reproduce

Linux (or WSL2) with GCC 13+ or Clang 18+, CMake 3.25+, Ninja and Python 3:

```bash
git clone https://github.com/madhavthesiya/nse-matching-replica.git && cd nse-matching-replica
./scripts/fetch_data.sh   # NSE's free sample -> ~/data/nse (override with NSE_DATA_DIR)
./scripts/demo.sh         # builds, replays both segments, prints the headline results
```

<details>
<summary><b>What <code>demo.sh</code> prints</b> (13 s on this laptop once the release build exists)</summary>

```text
== Opening auction, 09:00-09:08 pre-open (cash market)
NSE auctions (instruments with auction trades)   344
same price as NSE                                344
price = bhavcopy open (of those checked)         344
orders NSE filled in the auction                 15600
  same filled quantity from us                   15600
  identical fill list, in order                  344
S3: PASS (0 failures)   S4: PASS (0 failures)   09:15 book: IDENTICAL

== Continuous trading, 09:15:00-09:15:12 (cash market)
NSE trades in the window                         15313
matched before each instrument's first difference 15091 (98.55%)
matched with re-sync                             15296 (99.89%)
  never diverged                                 287
identical (fills and book after)                 139796 (99.999%)
self-trade, incoming cancelled (inferred)             1       17
plain limit order or cancel (unexplained)             0        0
lockstep oracle S2: PASS (0 failures)

== Futures and options, 09:15:00-09:15:12.5 (2- and 3-leg orders included)
NSE trades in the window                         1384
matched before each instrument's first difference 1384 (100.00%)
  never diverged                                 234
identical (fills and book after)                 299767 (100.000%)
plain limit order or cancel (unexplained)             0        0
lockstep oracle S2: PASS (0 failures)

== Engine against its reference model (random commands)
ALL OK: 2 seeds, 1000000 commands, 568352 trades, zero differences (4.1 s)
```

`replicate` rounds its percentages to two places (15,296 of 15,313 is 99.888%).

</details>

The input is NSE's free public sample of historical order and trade data, covering the first
15 minutes of 10 April 2024, plus that day's bhavcopy: the cash market's files, and one of the
files NSE splits the F&O day into (Stage 5). **No NSE data is stored in this repository.**
`scripts/fetch_data.sh` downloads the files from NSE, verifies their SHA-256 checksums and
checks every record's length. The record layout is documented in [docs/data-format.md](docs/data-format.md).

```bash
./scripts/replicate.sh       # regenerates every replication result in results/
./scripts/golden_check.sh    # replays and compares with tests/golden/
./build/release/apps/replicate --mode M --without self-trade   # what one rule is worth
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```

Presets, sanitizers and the benchmark scripts: [docs/building.md](docs/building.md).

## NSE rules found from the data

NSE and SEBI publish the matching principles; most of these details are not in them. Each rule
has a note in [docs/rules/](docs/rules) with its evidence. The rules Mode M applies can be
turned off one at a time (`replicate --mode M --without RULE`, for `self-trade`,
`market-protection`, `market-protection-min` and `multi-leg`):
- [auction allocation](docs/rules/auction-allocation.md): market orders are filled **last**. This one is documented (SEBI's master circular gives limit orders priority; NSE reversed it on 7 September 2026); NSE's fills confirm it for all 344 stocks, and the two alternatives get hundreds of orders wrong.
- [disclosed quantity (icebergs)](docs/rules/disclosed-quantity.md): how slices are used up and re-queued. 0 of 2,270 NSE fills break it.
- [market price protection](docs/rules/market-price-protection.md): ±3% of the last price; the minimum band is bounded to 35–185 paise.
- [self-trade prevention](docs/rules/self-trade-prevention.md): NSE cancels the resting order (and, once, the incoming one). The files have no client IDs, so the replay spots these from NSE's own later cancel records and that arrival's trades (see [Honest scope](#honest-scope)).
- [multi-leg orders](docs/rules/multi-leg-orders.md) (F&O): every leg trades the same number of units, the most every leg's book can fill; the rest is cancelled.
- [stop-loss triggers](docs/rules/stop-loss-trigger.md), [modify quantity](docs/rules/modify-quantity.md), [tick sizes](docs/rules/tick-size.md), [trade timestamps](docs/rules/trade-timestamps.md).

## How it's tested

| Check | Result |
| --- | --- |
| Reference model + differential fuzz | A deliberately naive flat-vector book gets the same random commands; every event, the best prices and the full book are compared. 10,000,000 commands over 20 seeds, 3.70 million trades: **zero differences** ([file](results/stage1-correctness.txt)); multi-leg orders over 4 books: zero differences ([file](results/stage5-multileg-fuzz.txt)) |
| Invariant checks | After every command in debug builds: FIFO order, level totals, links, index, never crossed. These builds also wipe a freed pool slot, so a read of a released order gives a wrong answer |
| Golden results | Every derived result is hashed in [tests/golden/](tests/golden); `golden_check.sh` replays and compares, and gated every speed change |
| Mutation checks | Bugs planted one at a time; every one must make a test fail. 42 in the engine and NSE rules, 107 in the feed and network code (5 of them threading bugs, run under ThreadSanitizer): **149 of 149 caught** at `v1.1` ([file](results/mutation-2026-12-14-d74e857306e3.txt)) |
| Sanitizers and CI | ASan + UBSan on the whole suite, ThreadSanitizer on the threaded feed code; GCC and Clang builds, warnings as errors. Real NSE data never enters CI: it runs hand-built days and a synthetic F&O sample |
| Independent replica | [tools/python_check](tools/python_check), written separately in Python, agrees with NSE and with the engine |

## How it grew

| Tag | Stage | Headline | Detail |
| --- | --- | --- | --- |
| `v0.1` | 1. Matching engine | 10M random commands, zero differences from the reference model | [Stage 1](docs/stages/stage-1-engine.md) |
| `v0.2` | 2. Replicating NSE | 344 of 344 auctions; 98.55% of continuous trades; rules inferred from the data | [Stage 2](docs/stages/stage-2-replication.md) |
| `v0.3` | 3. Speed | 2.2× faster; p99.9 6.4× lower; zero allocations after warm-up | [Stage 3](docs/stages/stage-3-speed.md) |
| `v1.0` | 4. The feed on the network | MTBT over UDP multicast with recovery; 54 of 54 loss runs verified | [Stage 4](docs/stages/stage-4-feed.md) |
| `v1.1` | 5. Futures and options | 1,384 of 1,384 trades; the multi-leg rule | [Stage 5](docs/stages/stage-5-fo.md) |

Since v0.3 the cash-market speed has not moved outside the noise: v1.1 measures 112.6 ns per
event against v1.0's 109.3 in one session ([file](results/bench-compare-2026-12-14-b353f6455db6..36a0f7653c6e.txt)).

## Honest scope

- One trading day's opening only: the pre-open session and the first 12 seconds of normal trading,
  because that is what NSE's free sample contains.
- NSE rules that are not fully documented (for example stop-loss triggering and disclosed
  quantity) are inferred from the data. Each inference is written up in `docs/rules/` with its
  evidence, and its results are reported separately.
- The self-trade rule looks ahead in NSE's files; it is not a prediction. NSE's sample has no
  client IDs, so Mode M removes a resting order when NSE cancels it within 20 jiffies (0.3 ms) of
  the arrival and did not fill it in that arrival. It removes 41 orders. With the rule off, trades
  matched before each stock's first difference fall from 98.55% to 78.24%
  ([what each input is worth](docs/rules/self-trade-prevention.md)).
- F&O covers one of NSE's split F&O files only: 28 stock underlyings, no index futures or
  options, no pre-open, and the first 12.5 seconds after 09:15. Spread orders are kept out of
  the books, and none trade in the sample, so NSE's spread book is not replicated. The
  multi-leg rule is inferred from NSE's fills, and only 41 of the 4,714 multi-leg orders traded.
- The feed is NSE's published MTBT format, but it carries this engine's output, not NSE's
  own feed, and it was never tested against NSE's systems. It runs over loopback on one
  laptop (WSL2): no network card, no switch, no kernel bypass. Its latencies describe this
  machine's kernel path, not a colocated feed handler.

## Documentation

| Page | Read it for |
| --- | --- |
| [Stages 1–5](docs/stages) | Each stage's full results, method and lessons, as they stood when tagged |
| [NSE rules](docs/rules) | Every inferred rule: hypothesis, evidence and counts, decision |
| [Matching rules](docs/matching-rules.md) | The engine's rules with worked examples |
| [Data format](docs/data-format.md) | NSE's record layouts, cash market and F&O |
| [MTBT format](docs/nse-format.md), [network](docs/network.md), [recovery](docs/recovery.md) | The feed: encoding, sender and receivers, recovery and where it breaks |
| [Decisions](docs/decisions) | Dataset and scope, the engine interface |
| [Building](docs/building.md) | Presets, sanitizers, benchmark scripts |
| [Results](results/README.md) | What every file in `results/` is and which script writes it |

```
src/        core/ matching/ auction/ nse/ replay/ testkit/ timing/
            mtbt/ (the MTBT codec) feed/ (feed builder, receiver's book) net/ (sender, receiver, recovery)
apps/       replicate, replay_bench, diff_fuzz, nse_stats, mtbt_encode, mtbt_sender, mtbt_receiver
tests/      unit/, golden/ (derived hashes of every result)
tools/      python_check/ (independent Python replication, cash market and F&O)
scripts/    fetch_data.sh, demo.sh, replicate.sh, golden_check.sh, bench_baseline.sh, bench_compare.sh,
            profile_cachegrind.sh, mutation_check.sh, mutation_check_stage4.sh, machine_info.sh,
            encoder_check.sh, feed_run.sh, loss_sweep.sh, latency_run.sh, check_links.py
results/    replication, benchmark and feed output, each with machine info
docs/       stages/ (each stage in full), rules/ (inferred NSE rules), decisions/, data-format.md,
            matching-rules.md, nse-format.md, network.md, recovery.md, building.md
```

<p align="center">
  <sub>Made by <a href="https://www.linkedin.com/in/madhavthesiya/">Madhav Thesiya</a> &nbsp;·&nbsp; <a href="LICENSE">MIT License</a></sub>
</p>
