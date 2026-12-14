# Stage 5: the F&O sample

Tagged `v1.1`. Until v1.1 this was the Stage 5 section of the [README](../../README.md); it was moved here unchanged apart from link paths.

The same engine, unchanged apart from one new operation, replays NSE's free **futures and
options** sample of the same day. Its scope is small and stated plainly: one of the several files
NSE splits the F&O day into, so **28 stock underlyings, no index contracts**; 2,209 contracts with
order events; 299,770 order events from 09:15:00.018 to 09:15:12.524; **1,384 trades** that can be
replicated (the trade file runs on to 10:31, but the orders behind those later trades are not in
the sample). Every book starts empty at 09:15: there is no pre-open in F&O
([results/nse-stats-fo.txt](../../results/nse-stats-fo.txt)).

What F&O does differently is kept in the NSE adapter, each with its evidence in
[docs/rules/](../rules) and [docs/data-format.md](../data-format.md):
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
  limit, and the rest is cancelled ([docs/rules/multi-leg-orders.md](../rules/multi-leg-orders.md)).
  The engine got one generic operation for it (`execute_multi_leg`, plus `fillable` and
  `add_leg`), checked against the reference model like everything else.

**Results** (the `fo` object of
[results/replication-2026-12-14-36a0f7653c6e.json](../../results/replication-2026-12-14-36a0f7653c6e.json);
readable copies in [results/fo-oracle-mode-o.txt](../../results/fo-oracle-mode-o.txt) and
[results/fo-matching-mode-m.txt](../../results/fo-matching-mode-m.txt)):

| | |
| --- | --- |
| Mode O: NSE's own trades applied to our books | all 1,384 apply; S2 0 failures |
| Multi-leg rule against NSE's own fills | **4,714 of 4,714** orders; 0 failures (41 of them traded) |
| Mode M: trades matched before each contract's first difference | **1,384 of 1,384** (plain 1,279, stop-loss 7, multi-leg 98) |
| Order events giving NSE's fills and NSE's book | 299,767 of 299,767 |
| Contracts that never diverge | 234 of 234 |
| Engine bugs / unexplained differences | **0 / 0** |
| Independent Python implementation | agrees with NSE and with the engine on all 234 contracts and 1,384 trades, and with NSE's book on all 2,177 non-empty books at the window's end ([results/python-check-fo.txt](../../results/python-check-fo.txt)) |
| Multi-leg differential fuzz | 20 seeds × 500,000 commands over 4 books, 10% of them multi-leg orders (999,645; 44,837 traded every unit, 4,685 some): zero differences from the reference model ([results/stage5-multileg-fuzz.txt](../../results/stage5-multileg-fuzz.txt)) |

With the multi-leg rule switched off (every leg sent as its own IOC order), 513 of the 1,384
trades matched before the first difference, and 116 of 234 contracts never diverged
([results/fo-matching-mode-m-without-multi-leg.txt](../../results/fo-matching-mode-m-without-multi-leg.txt)).

**Speed**, measured as in Stage 3, in one quiet session
([file](../../results/bench-compare-2026-12-14-b353f6455db6..36a0f7653c6e.txt)). Each Stage 5.5 entry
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
