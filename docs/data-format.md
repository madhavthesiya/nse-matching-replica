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

## Facts measured from the CM sample (9 Dec 2026)

| Fact | Value |
| --- | --- |
| Date | 10 Apr 2024 |
| Records | 300,000 orders and 300,000 trades (the files are cut at exactly this count) |
| Real stocks | 561, plus 2,826 order records for test symbols |
| Pre-open orders | 157,376, from 09:00:00.019 to 09:07:42.949 |
| Auction trades | 15,086 in 344 stocks, each stock at a single price |
| Regular-market orders | 139,798, from 09:15:00.019 to 09:15:12.026 |
| Regular-market trades in that window | 15,313 |
| Trades whose two orders are both in the file (inside the window) | 100% |
| Trade time minus the aggressor's last entry/modify time | Usually 1 jiffy, often 2 to 6 |

## Open questions (answer these with `nse_stats`, then update this file)

1. **Disclosed quantity.** In regular-market orders, about 42% have disclosed = quantity, 35%
   have 0, and 23% have 0 < disclosed < quantity. Which orders are really partly hidden? Does it
   differ between entry and modify records?
2. **Modify records.** After a partial fill, is the quantity in a modify record the new total or
   the new remaining quantity?
3. **Order numbers.** What is their range and density? Do the digits encode anything?
4. **Pre-open close.** At what time does each stock's pre-open order entry close?
