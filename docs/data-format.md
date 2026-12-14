# Data format

Source: NSE historical order and trade data, **layout version 1.11**
(`Hist_Order_data_layout_1.11_0.pdf` on nsearchives.nseindia.com). The current specification
(v1.19) uses wider quantity fields; the free samples use v1.11. Both the cash market (CM) and
the futures and options (F&O) samples are described here.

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

## F&O order record: 112 bytes

Files `FAO_Orders_DDMMYYYY_XX.txt` and `FAO_Trades_DDMMYYYY_XX.txt` from the F&O sample. The
"full" F&O layout in spec v1.19 (§3.1.3–3.1.4) matches the sample byte for byte. Parsed by
`parse_fo_order_line` / `parse_fo_trade_line`, loaded by `load_day(..., Segment::Fo)`.

| Offset | Length | Field | Values / notes |
| --- | --- | --- | --- |
| 0 | 2 | Record indicator | `PO`, `RM` (the sample has only `RM`) |
| 2 | 4 | Segment | `FAOb` |
| 6 | 16 | Order number | |
| 22 | 14 | Time | Jiffies |
| 36 | 1 | Side | `B`, `S` |
| 37 | 1 | Activity | `1` entry, `3` cancel, `4` modify |
| 38 | 10 | Symbol | Underlying, padded with `b` |
| 48 | 6 | Instrument | `FUTIDX`, `FUTSTK`, `OPTIDX`, `OPTSTK` |
| 54 | 9 | Expiry | `DDMmmYYYY`, e.g. `25Apr2024` (the spec's example is upper case; both are accepted) |
| 63 | 8 | Strike | Paise; 0 for futures |
| 71 | 2 | Option type | `CE`, `PE`, `CA`, `PA`; `FF` for futures |
| 73 | 8 | Disclosed volume | **Not an iceberg slice** (see the facts below) |
| 81 | 8 | Volume | The spec says "(In Lots)"; the sample is in **shares** (see the facts below) |
| 89 | 8 | Limit price | Paise. For spread orders, the price difference between the legs |
| 97 | 8 | Trigger price | Paise; 0 unless stop-loss |
| 105 | 1 | Market order flag | `Y`, `N` |
| 106 | 1 | Stop-loss flag | `Y`, `N` |
| 107 | 1 | IOC flag | `Y`, `N` |
| 108 | 1 | Combination | `*` plain, `2` 2-leg, `3` 3-leg, `S` spread |
| 109 | 1 | Algo indicator | as CM |
| 110 | 1 | Client type | as CM |
| 111 | 1 | Price sign | `Y` positive, `N` negative (spread orders only). The loader makes the event price negative |

Every contract is its own instrument: (underlying, instrument, expiry, strike, option type).
Names read `HDFCBANK-OPTSTK-25Apr2024-155000-CE` (strike in paise).

## F&O trade record: 124 bytes

| Offset | Length | Field |
| --- | --- | --- |
| 0 | 2 | Record indicator (`PO`, `RM`) |
| 2 | 4 | Segment (`FAOb`) |
| 6 | **17** | Trade number (16 in CM) |
| 23 | 14 | Time (jiffies) |
| 37 | 10 | Symbol |
| 47 | 6 | Instrument |
| 53 | 9 | Expiry |
| 62 | 8 | Strike (paise) |
| 70 | 2 | Option type |
| 72 | 8 | Price (paise) |
| 80 | 8 | Quantity (shares) |
| 88 | 16 | Buy order number |
| 104 | 1 | Buy algo indicator |
| 105 | 1 | Buy client type |
| 106 | 16 | Sell order number |
| 122 | 1 | Sell algo indicator |
| 123 | 1 | Sell client type |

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

## Facts measured from the F&O sample

Produced by `apps/nse_stats --segment fo`. The full output is in
[results/nse-stats-fo.txt](../results/nse-stats-fo.txt) (derived counts only). Percentages are
truncated.

| Fact | Value |
| --- | --- |
| Scope | **One of several files** NSE splits the F&O day into: 28 stock underlyings (HAL … ZYDUSLIFE), **no index contracts** |
| Records | 300,000 orders and 300,000 trades; 230 order and 115 trade lines are test symbols (`…NSETEST`), skipped |
| Sessions | All `RM`: no pre-open records |
| Contracts | 2,288 in both files; 2,209 with order events (FUTSTK 84, OPTSTK 2,204 in all; CE 1,094, PE 1,110, FF 84). Expiries 25 Apr, 30 May, 27 Jun 2024 |
| Events per contract | Median 22, max 10,220 (HDFCBANK April future); 66 contracts have ≥ 1,000, 213 have exactly 1 |
| Orders | 299,770 events, 09:15:00.018 – **09:15:12.524**: 32.9% entries, 47.1% modifies, 19.8% cancels. 11.6% of events are IOC |
| Starting state | 91,501 orders; **every one starts with an entry record**, so all books are empty at 09:15:00. No plain order changes side or contract |
| Combination types | plain 86,087 orders; 2-leg 2,869; 3-leg 1,845; spread 700 (all futures, two legs each). Every 2-leg and 3-leg record is IOC. 30 cancel records of 3-leg orders carry `*`, so an order is classified by its first record |
| Trades in the order window | **1,384** in 234 contracts (FUTSTK 604, OPTSTK 780), all with both orders in the file. 1,285 are between two plain orders; 59 involve a 2-leg and 40 a 3-leg order; 0 a spread order |
| Trades after the window | 298,501, to 10:31:50.835. Their orders are missing, so they can't be replicated |
| Multi-leg fills | 28 2-leg and 13 3-leg orders traded; 40 of the 41 traded the same quantity on every leg |
| Trade price | Between two plain orders: **1,269 at the older order's price**, 0 at any other price; 16 undecidable (both orders last entered or modified in the same jiffy) |
| Trade timestamps | **All 1,384 carry the jiffy of an event of one of their orders** (CM: usually 1–6 jiffies later, [rules/trade-timestamps.md](rules/trade-timestamps.md)) |
| Tick size | 5 paise: every price of all 2,286 contracts with prices is a multiple of 5 |
| Burst | 16,650 – 36,718 order events per wall-clock second; at most 958 in any 1 ms window |
| Load time | 647 ms for both files, fully validated (release build, the committed run) |

### F&O: how the fields behave

1. **Quantities are in shares, not lots.** The spec labels the quantity fields "(In Lots)", but
   every quantity is a multiple of one lot size per underlying (the gcd of all its quantities:
   HDFCBANK 550, SBIN 1,500, SHREECEM 25, …), and futures and options give the same gcd for 28 of
   28 underlyings. 60,266 entries are for 1 lot, 21,429 for 2–5 lots, 17,118 for more (at most 40).
   **Checked by hand (13 Dec 2026)** against NSE's lot-size revision of 26 Apr 2024
   ([repost of the circular](https://tradingqna.com/t/revision-in-lot-size-of-derivative-contracts-on-54-stocks-from-april-26-2024/163072)):
   12 of our 28 underlyings are in its table, and for **all 12 the "Present Market Lot" equals
   our gcd** (e.g. SBIN 1,500, ONGC 3,850, SAIL 8,000, ZEEL 3,000). The revision applies to May
   2024 and later expiries (July for ZEEL), but our gcd covers all three expiries, so on 10 Apr
   the May and June contracts still traded in the present lots. The other 16 underlyings' lots
   remain inferred from the data.
2. **Disclosed volume is not an iceberg.** It is 0 (139,613 records) or equal to the quantity
   (160,149). In the 8 other records, all cancels, it equals the quantity minus what was already
   filled (8 of 8). So the F&O replay ignores it.
3. **Modify quantity: new *remaining* quantity, as in CM.** Of the orders filled both before and
   after their last modify, 2 fit "remaining" and 0 fit "total". Fills in the modify's own jiffy
   count as "after", because F&O trades carry the time of the event that caused them.
4. **Stop-loss trigger: repeated entry record, as in CM.** 53 plain orders have a second entry
   record; all 53 are stop-loss, with every field but the time identical. 19 repeat in the same
   jiffy, 34 more than 20 jiffies later.

The rules these lead to are written up, with tests, in Stage 5's replay PRs.

### F&O: Mode O (NSE's own trades applied to our books)

`replicate --segment fo --mode O`; full output in
[results/fo-oracle-mode-o.txt](../results/fo-oracle-mode-o.txt). The books start empty at
09:15. An order is named by (order number, contract), so each leg of a 2-leg or 3-leg order is
replayed as its own IOC order on its own contract. Spread orders are kept out of the regular
books: their price is the difference between two contracts, and NSE matches them in a
separate spread book. The disclosed-quantity field is ignored (fact 2 above).

- **S2 passes with 0 failures.** All **1,384** in-window trades apply: every order is live, on
  the right side and contract, with enough open quantity, and no book is ever crossed.
- Every trade applies in the jiffy of the event that caused it (largest delay 0 jiffies).
- 17,131 IOC remainders, all cancelled by a later cancel record.
- 11,273 leg entry records. **5,711 times a leg was cancelled while its own book still held
  orders at or better than its limit.** The legs are not separate orders: all 4,714 multi-leg
  orders trade by one rule, the same number of whole-lot units on every leg, the most every
  leg's book can fill ([rules/multi-leg-orders.md](rules/multi-leg-orders.md)).
- 1,460 spread-order records kept out of the books; 0 trades name a spread leg.
- 191 stop-loss orders wait for their trigger; 53 trigger through a repeated entry record.
- The file is cut inside its last jiffy (09:15:12.524), so its 3 events are dropped.

CI never sees NSE's data. Instead, `tests/unit/test_oracle_fo.cpp` writes a synthetic F&O
sample: our engine matches random orders on three contracts, with 2-leg, 3-leg and spread
orders mixed in, and every record goes through the F&O writer and `load_day`. Mode O must then
rebuild each contract's book exactly as the engine left it.
