# The five stages

Each page holds a stage's full results, method and lessons, as the [README](../../README.md)
gave them until v1.1.

| Stage | Tag | Page |
| --- | --- | --- |
| 1. The matching engine core | `v0.1` | [stage-1-engine.md](stage-1-engine.md) |
| 2. Replicating NSE | `v0.2` | [stage-2-replication.md](stage-2-replication.md) |
| 3. Speed | `v0.3` | [stage-3-speed.md](stage-3-speed.md) |
| 4. The feed on the network | `v1.0` | [stage-4-feed.md](stage-4-feed.md) |
| 5. The F&O sample | `v1.1` | [stage-5-fo.md](stage-5-fo.md) |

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
