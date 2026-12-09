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
