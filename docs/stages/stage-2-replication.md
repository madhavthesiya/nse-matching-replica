# Stage 2: replicating NSE

Tagged `v0.2`. Until v1.1 this was the Stage 2 section of the [README](../../README.md); it was moved here unchanged apart from link paths, and the re-sync percentage, which was
rounded up and is now truncated (15,296 / 15,313 = 99.888%).

Every order event of NSE's sample is replayed through the engine in three modes:

| Mode | What it does | Checks |
| --- | --- | --- |
| **O** (oracle) | Applies NSE's *own* trades to our books | No unknown order, no overfill, no crossed book (S2) |
| **A** (auction) | Computes the opening auction ourselves and compares it with NSE's | Price (S3), every order's fill (S4), the 09:15 book |
| **M** (matching) | Our engine decides every trade after 09:15, compared with NSE's trade by trade | S5, with every difference classified (S6) |

**Results** ([replication-2026-12-10-157886685db1.json](../../results/replication-2026-12-10-157886685db1.json); readable copies in
[results/](../../results/)):

| | |
| --- | --- |
| Auction price | **344 of 344** instruments; equal to the bhavcopy open for 344 of 344 |
| Auction fills | **15,600 of 15,600** orders filled exactly as NSE did; all 344 fill lists identical, fill by fill |
| 09:15 book built from *our* auction | identical to NSE's |
| Continuous trading, matched before each instrument's first difference | **15,091 of 15,313 trades (98.55%)** |
| ...with re-sync after a difference | 15,296 (99.88%; the result file rounds it to 99.89%) |
| Instruments that never diverge | 287 of 288 |
| Differences | **1** order event of 139,797, classified: self-trade prevention cancelling the incoming order (inferred; needs client IDs to predict) |
| Engine bugs / unexplained differences | **0 / 0** |
| Independent Python implementation ([tools/python_check](../../tools/python_check)) | agrees with NSE and with the engine for **430 of 430** instruments ([results/python-check.txt](../../results/python-check.txt)) |

S5 asks for 100% on trades involving only plain limit, market and IOC orders: 12,081 of 12,089
match. The 8 others are in the one classified event, along with 9 iceberg trades.

**NSE rules found from the data.** NSE publishes the matching principles, not these details.
Each rule has a note in [docs/rules/](../rules) with its evidence, and a switch to turn it
off (`replicate --mode M --without RULE`):
- [auction allocation](../rules/auction-allocation.md): market orders are filled **last**. The other two candidates get hundreds of orders wrong.
- [disclosed quantity (icebergs)](../rules/disclosed-quantity.md): how slices are used up and re-queued. 0 of 2,270 NSE fills break it.
- [market price protection](../rules/market-price-protection.md): ±3% of the last price; the minimum band is bounded to 35–185 paise.
- [self-trade prevention](../rules/self-trade-prevention.md): NSE cancels the resting order (and, once, the incoming one).
- [stop-loss triggers](../rules/stop-loss-trigger.md), [modify quantity](../rules/modify-quantity.md), [tick sizes](../rules/tick-size.md), [trade timestamps](../rules/trade-timestamps.md).

**Speed baseline** ([results/bench-2026-12-10-e44c895897c9.txt](../../results/bench-2026-12-10-e44c895897c9.txt)).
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
