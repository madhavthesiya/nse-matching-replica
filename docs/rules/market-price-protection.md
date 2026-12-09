# Rule: how far a market order may trade, and what happens to the rest

**Status:** confirmed for this sample (the percentage); bounded, not pinned (the minimum) ·
**Date:** 2026-12-10

## Question
Stage 1 cancelled whatever a market order could not fill at once. Mode M found market orders
that NSE stopped **before** the opposite side ran out (AGRITECH, ARIHANTCAP), and 21 market
remainders that NSE never cancelled: they had no later record, or a later modify or trade. What
limits a market order on NSE, and where does its remainder go?

## What the documents say
NSE circular **NSE/CMTR/54851 (16 Dec 2022), "Market Price Protection"**, for the cash market:

- A buy market order trades only up to **LTP × (1 + X%)** and a sell only down to
  **LTP × (1 − X%)**, where LTP is the last traded price. X is "subject to a minimum absolute
  value", given in rupees.
- At the open, the LTP is the equilibrium price of the pre-open call auction.
- If counter orders are still outstanding beyond the band, the rest of the order is
  **cancelled**.
- Otherwise the rest of a market **day** order is **converted to a limit order** at the best
  price on its own side (or the LTP, or the base price, if that side is empty). It keeps its time
  priority.
- The same applies to stop-loss market orders (LTP at the trigger) and to orders modified to
  market.

The value of X was not in the copy of the circular that could be read, so it comes from the data
below.

## Hypotheses
1. No protection: a market order sweeps until the opposite side is empty, and the rest is
   cancelled (Stage 1).
2. Protection at ±X% of the LTP, with the rest cancelled while counter orders remain, and rested
   at the best same-side price otherwise (the circular).

## Evidence from the data

**The percentage.** The two orders NSE stopped early fit X = 3%, and no other order breaks it.

```
AGRITECH  09:15:02.1449  market buy 270
          LTP 215.10 (trade at 09:15:01.154)  ->  3% cap 221.55
          NSE fills: 215.10 ... 221.00, then stops with 148 left
          next ask: 222.00, above the cap  ->  rest cancelled (cancel record 1 jiffy after the last fill)

ARIHANTCAP 09:15:02.2826  market sell 4545
          LTP 59.95 (the opening auction price)  ->  3% floor 58.20 (rounded up to the tick)
          NSE fills: 58.65, 58.65, 58.60, 58.50, then stops with 1479 left
          next bid: 58.05, below the floor  ->  rest cancelled
```

Mode M sends every regular-market market order (2,491 of them) to the engine as an IOC limited
to the band. Every one of them then matches NSE's fills.

**The minimum absolute value.** For cheap stocks, 3% is only a few paise. Two orders bound the
minimum:

- **At least 35 paise.** AXISBPSETF (LTP 11.40, so 3% = 34 paise): NSE filled a market buy at
  11.75, which is 35 paise above.
- **Under 190 paise.** ARIHANTCAP: 3% of 59.95 is 180 paise. NSE did not trade the bid at 58.05,
  which is 190 paise below.

Mode M uses 50 paise. Any value from 35 to 185 (on the 5-paise grid) gives the same result on
this sample.

**The remainder.** In the oracle (Mode O), a market remainder now:
- **is cancelled** if counter orders are still left, as the circular says. This applied to 3
  remainders, and NSE logged a cancel record for all 3.
- **rests otherwise** at the best price on its own side, else the last traded price. This
  applied to 21 remainders, and NSE logged no cancel for any of them. The lockstep S2 check
  passes with them in the book, so no later record or trade contradicts them resting there.

This answers the question left open in Stage 2.2: the 17 market remainders with no later record
were never dropped; they were resting.

**What each part is worth** (Mode M, `replicate --mode M --without RULE`):

| Rules on | Trades matched before first difference | With re-sync | Instruments never diverged | Events that differ |
| --- | --- | --- | --- | --- |
| all | **98.55%** | **99.89%** | **287 / 288** | **1** |
| no price protection (no band, no resting remainder) | 98.16% | 99.80% | 281 | 25 |
| band, but no minimum absolute value | 98.48% | 99.88% | 286 | 2 (AXISBPSETF) |

The one difference left is not a market order (see
[self-trade-prevention.md](self-trade-prevention.md)).

## Decision
In Mode M, a market order is sent to the engine as an IOC limit order at the band:
- buy: `max(LTP × 1.03, LTP + 0.50)`, rounded down to the tick;
- sell: `min(LTP × 0.97, LTP − 0.50)`, rounded up to the tick, and at least one tick.

LTP is NSE's last trade in that instrument before the order, or the previous close if there is
none yet. If a market **day** order still has quantity left and the opposite side is empty, the
rest is put in the book at the best price on its own side, else at the LTP.

This lives in the NSE adapter (`src/replay/matching_replay.cpp`), not in the engine. The
engine's `Market` type keeps its exchange-neutral meaning: sweep, cancel the rest. The band is a
venue setting, and the engine already has the pieces to express it (an IOC with a limit, and
`insert_resting`).

**Confidence:** high for the 3% figure and for the remainder rule. Each fits every market order
in the sample, and both are written in the circular. The minimum absolute value is only bounded,
to 35–185 paise. The circular also applies the band to stop-loss market orders at their trigger;
Mode M does this too, through the same `submit` path. The sample has no stop-loss case that
tests it.

A related fix: a modify that **drops** a stop-loss order's trigger (a parked stop-loss modified
into a plain order) makes it an ordinary order at once. Before this fix, Mode M kept it parked,
and that caused the one stop-loss difference.
