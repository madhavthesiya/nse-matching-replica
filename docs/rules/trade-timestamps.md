# Rule: how trade and cancel timestamps relate to the event that caused them

**Status:** confirmed · **Date:** 2026-12-09

## Question
A replay must know which order event caused each trade, and when NSE's own follow-up records
(IOC cancels, self-trade cancels) arrive. Trade records carry their own timestamps, not the
causing event's. How are they related?

## What the documents say
Nothing. Timestamps are only described as jiffies (1/65536 s) since 1980.

## Evidence from the data
Mode O attaches each regular-market trade to the later of its two orders' most recent
entry/modify (never earlier than the previous trade's event in that instrument). With that
attachment ([results/oracle-mode-o.txt](../../results/oracle-mode-o.txt)):

| Delay | Largest seen |
| --- | --- |
| event → its first fill | **6 jiffies** (0.09 ms) |
| event → its last fill | 215 jiffies (3.3 ms) |
| IOC entry → NSE's cancel record for its remainder | ≤ 20 jiffies (602 of 602) |
| order arrival → self-trade cancel of the resting order | 3 jiffies |

The long last-fill delays are **sweeps**. One aggressive order fills against many resting
orders, and NSE stamps each successive fill 1 jiffy later. For example, an AXISBANK sell had
fills at +3, +4, … +215 jiffies.

## Decision
- **Timestamps can't attach trades to events; order IDs can.** Mode O attaches by order ID.
- **The file cut:** the trade file continues long after the order file ends (09:15:12.026), so
  trades are considered up to 20 jiffies after the cut, plus the tail of any sweep already under
  way (same instrument and aggressor, ≤ 2 jiffies after its previous fill). In this sample no
  sweep crossed the horizon.
- **The last jiffy of the order file is dropped**, with its trades: the file is cut inside it.
- For Mode M, our engine's fill timestamps are not compared with NSE's, only the fills.

**Confidence:** high for this sample.

## F&O (2026-12-14): trades carry the causing event's own jiffy

In NSE's F&O sample, all **1,384** in-window trades are stamped with the jiffy of an event of
one of their two orders ([results/nse-stats-fo.txt](../../results/nse-stats-fo.txt), section
"Trades inside the order window"). With the same attachment by order ID, Mode O on F&O
([results/fo-oracle-mode-o.txt](../../results/fo-oracle-mode-o.txt)) measures:

| Delay | Largest seen (CM) | Largest seen (F&O) |
| --- | --- | --- |
| event → its first fill | 6 jiffies | **0 jiffies** |
| event → its last fill | 215 jiffies | **0 jiffies** |

So the fills of an F&O sweep all share the aggressor's jiffy, where CM stamps them 1 jiffy
apart. One consequence: a fill in a modify's own jiffy was caused by that modify. A first count
for the modify rule treated such fills as coming before the modify, and so wrongly suggested
"total" ([modify-quantity.md](modify-quantity.md), F&O section).

**Decision:** unchanged. Trades are attached by order ID, and Mode M compares fills, not
timestamps. The 20-jiffy horizon after the file cut also covers F&O, which needs 0.
