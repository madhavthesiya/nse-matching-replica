# 0001: Dataset and scope

**Date:** 9 Dec 2026 · **Status:** accepted

## Context

The goal is a C++ matching-engine project that is technically substantial and clearly different
from the common student "order book + Nasdaq ITCH" project. Options considered:

1. **Nasdaq ITCH, full day (12302019 file).** Free and large, but many public repos already build
   books, feeds with loss recovery and exchange simulators on exactly this file. ITCH also does not
   show incoming orders that execute on arrival, so a matching engine cannot be checked against
   Nasdaq's real trades.
2. **NSE historical order and trade data, full day.** Ideal, but costs Rs 6,25,000 a year at the
   student rate (NSE pricing document, March 2026). Not available through the college.
3. **NSE's free sample: 09:00–09:15:12 on 10 Apr 2024.** Every order event (entry, modify, cancel)
   and every trade, with both order numbers on each trade.

## Checks on option 3 (9 Dec 2026)

- Inside the covered window, 100% of trades link to both their buy and sell orders.
- Each stock's pre-open auction trades happen at one price. For 333 of the 333 stocks present in
  the bhavcopy, that price equals NSE's official opening price.
- In the first 12 seconds of normal trading, 15,311 of 15,313 trades happen at the price of the
  order that was resting first, which is consistent with standard price-time matching.

## Decision

Use option 3. The project replicates NSE's matching (the pre-open call auction plus the first
12 seconds of continuous trading) and checks the result against NSE's own trades and official
opening prices.

## Consequences

- The dataset is small (about 300,000 order events). Speed results focus on per-event latency
  during a real burst, with multi-pass and cold-cache measurements, not full-day throughput.
- The project never claims to cover a full trading day.
- Some NSE rules are not fully documented and must be inferred from the data. Each inference gets
  a note in `docs/rules/`.
- Raw data is never committed. `scripts/fetch_data.sh` pins SHA-256 checksums so results are
  reproducible.
