# Data format

Source: NSE historical order and trade data, **layout version 1.11**
(`Hist_Order_data_layout_1.11_0.pdf` on nsearchives.nseindia.com). The current specification
(v1.19) uses wider quantity fields; the free sample uses v1.11.

All records are fixed-width ASCII text, one record per line (LF). Offsets below count from 0.

## Common conventions

| Item | Rule |
| --- | --- |
| Time | Jiffies: 65,536 per second, counted from 1 Jan 1980 00:00. The clock is IST (09:00:00 is the pre-open start) |
| Prices | Paise, as whole numbers (12345 = Rs 123.45); 0 for market orders |
| Symbols | 10 characters, padded on the left with `b` (`bbbbbbbBEL` is `BEL`) |
| Test symbols | Symbols containing `NSETEST` are exchange test instruments and must be filtered out |

## CM order record: 87 bytes

| Offset | Length | Field | Values / notes |
| --- | --- | --- | --- |
| 0 | 2 | Record indicator | `PO` pre-open, `RM` regular market |
| 2 | 4 | Segment | `CASH` |
| 6 | 16 | Order number | |
| 22 | 14 | Time | Jiffies |
| 36 | 1 | Side | `B`, `S` |
| 37 | 1 | Activity | `1` entry, `3` cancel, `4` modify |
| 38 | 10 | Symbol | |
| 48 | 2 | Series | `EQ`, `BE`, … |
| 50 | 8 | Disclosed quantity | Spec: "0 for non-DQ orders". **Meaning to be confirmed from the data (see below)** |
| 58 | 8 | Order quantity | |
| 66 | 8 | Limit price | Paise |
| 74 | 8 | Trigger price | Paise; 0 unless stop-loss |
| 82 | 1 | Market order flag | `Y`, `N` |
| 83 | 1 | Stop-loss flag | `Y`, `N` |
| 84 | 1 | IOC flag | `Y`, `N` |
| 85 | 1 | Algo indicator | `0` algo, `1` non-algo, `2` algo via SOR, `3` non-algo via SOR |
| 86 | 1 | Client type | `1` custodian, `2` proprietary, `3` client |

## CM trade record: 100 bytes

| Offset | Length | Field |
| --- | --- | --- |
| 0 | 2 | Record indicator (`PO`, `RM`) |
| 2 | 4 | Segment (`CASH`) |
| 6 | 16 | Trade number |
| 22 | 14 | Time (jiffies) |
| 36 | 10 | Symbol |
| 46 | 2 | Series |
| 48 | 8 | Price (paise) |
| 56 | 8 | Quantity |
| 64 | 16 | Buy order number |
| 80 | 1 | Buy algo indicator |
| 81 | 1 | Buy client type |
| 82 | 16 | Sell order number |
| 98 | 1 | Sell algo indicator |
| 99 | 1 | Sell client type |

## F&O records (optional extension A)

Orders are 112 bytes and trades 124 bytes in v1.11. Document the layout here before using them.

## Facts measured from the CM sample

Produced by `apps/nse_stats`. The full output is in
[results/nse-stats.txt](../results/nse-stats.txt) (derived counts only).

| Fact | Value |
| --- | --- |
| Date | 10 Apr 2024 |
| Records | 300,000 orders and 300,000 trades. Both files are cut at exactly this count |
| File order | Both files are in time order. No instrument has two order events with the same timestamp |
| Test symbols | 2,826 order lines and 1,386 trade lines (`…NSETEST`), skipped by the loader |
| Instruments | 607 (symbol + series): EQ 352, TB 84, SM 45, BE 36, GS 20, SG 12, ST 8, and a few others |
| Pre-open orders | 157,376 events, 09:00:00.019 – 09:07:42.949. 93.6% entries |
| Auction trades | 15,086 in 344 instruments, 09:07:42.254 – 09:07:42.484, one price per instrument |
| Auction price = bhavcopy OPEN | **344 of 344** |
| Regular-market orders | 139,798 events, 09:15:00.019 – **09:15:12.026**: 45.9% entries, 43.7% modifies, 10.4% cancels |
| Regular-market trades up to 09:15:12.026 | **15,313**, all with both orders present in the file. 5,249 involve an order entered in pre-open |
| Trade file | Continues to 09:20:48. Trades after 09:15:12.026 can't be replicated, because their orders are missing |
| Trade time minus the aggressor's last entry or modify time | Usually 1 jiffy, often 2 to 6, so trades are matched by content, not timestamp |
| Load time | About 350 ms for both files, fully validated (release build) |

## Open questions: answers

1. **Disclosed quantity: settled** in [rules/disclosed-quantity.md](rules/disclosed-quantity.md). What was measured first:
   - Pre-open orders never use it (DQ = 0 always).
   - Regular-market entries: 31,947 have DQ = 0, 12,461 have DQ = qty, and 19,796 have 0 < DQ < qty.
   - Of those 19,796, **753** have a single fill larger than DQ. So "DQ < qty" can't simply mean "only DQ is visible and matchable at once".
   - Modify records more often set DQ = qty (43,010).
   - The 753 are orders alone at their price: only then may a fill exceed the shown slice.
2. **Modify quantity: new *remaining* quantity.** 422 orders fit it exactly and 0 fit "total". See [rules/modify-quantity.md](rules/modify-quantity.md).
3. **Order numbers: dense.** 211,295 distinct orders numbered 1000000000008335 – 1000000000229365, so span ÷ count = 1.046. A direct array index (number − base) is viable for Stage 3. Every order's first event is an entry, and no order ever changes side or instrument.
4. **Pre-open close.** The last pre-open order per instrument falls between 09:00:15 and 09:07:42.949. All auction trades happen in a 0.23 s window starting 09:07:42.254, consistent with NSE's random close in the last minute of order entry. Per-instrument close times feed the auction (10.3).

## Further findings

- **Tick size differs by instrument.** 91 instruments have prices that aren't multiples of 5 paise, so their tick is 1 paisa (treasury bills, G-secs, ETFs, InvITs/REITs). See [rules/tick-size.md](rules/tick-size.md).
- **Pre-open market orders carry over.** 10 of 6,231 pre-open market orders are modified or cancelled after 09:15, so unfilled auction market orders enter continuous trading.
- **Regular-market market orders:** 6 of 2,718 are modified or cancelled later, so their unfilled part stayed in the book. In Mode O, 24 regular-market market orders leave a remainder after their fills. Settled in [rules/market-price-protection.md](rules/market-price-protection.md): a market order trades only within 3% of the last price, and its remainder rests if the other side is empty (21), and is otherwise cancelled (3).
- **Opening auction reproduced exactly.** Our price = NSE's for 344 of 344 instruments. With market orders allocated *last*, all 344 fill lists match NSE's fill by fill. See [rules/auction-allocation.md](rules/auction-allocation.md).
- **Stop-loss trigger = repeated entry record.** 180 of 180 repeated entries are identical SL records. See [rules/stop-loss-trigger.md](rules/stop-loss-trigger.md).
- **Self-trade prevention.** 7 times an order met resting orders that NSE cancelled within 3 jiffies, with no trade. See [rules/self-trade-prevention.md](rules/self-trade-prevention.md).
- **Trade timestamps.** First fill ≤ 6 jiffies after its event; each later fill of a sweep is stamped 1 jiffy later (up to +215). See [rules/trade-timestamps.md](rules/trade-timestamps.md).
- **Burst size:** 11.6 regular-market events per ms on average, at most 66 in any 1 ms window, and 16,041 in the busiest second.
