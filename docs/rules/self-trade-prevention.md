# Rule: an order that meets its own client's order

**Status:** confirmed for this sample · **Date:** 2026-12-09

## Question
Mode O found 5 limit orders whose remainder would have crossed the book: they should have
traded with a resting order, but NSE logged no trade. What happened?

## What the documents say
The order-file layout does not mention it. Exchanges commonly have self-trade prevention:
orders of the same client must not trade with each other. NSE's own circulars on this
were not reviewed for this note; the data alone settles what happened in this sample.

## Evidence from the data
In every one of these cases, every resting order that would have been hit got a **cancel record
within 3 jiffies after** the new order arrived, and no trade was logged. Example (CPSEETF):

```
09:15:01.7160  buy  176326  471 @ 83.98   (98 fill, 373 rest)
09:15:01.7613  sell 176407    1 @ 83.98   -> no trade
09:15:01.7614  cancel 176326              (the resting buy)
09:15:01.7617  modify 176407 -> 83.93     (the new sell rested, then was moved)
```

The new order rests (it was later modified), so NSE cancelled the **resting** side.

Mode O accepts this explanation only when *every* crossed order is cancelled within 20 jiffies
of the arrival. Otherwise it is still counted as a failure. Both cases have unit tests. Result
([results/oracle-mode-o.txt](../../results/oracle-mode-o.txt)):

| | Count |
| --- | --- |
| self-trade preventions | 7 (5 at first; 2 more appear once those orders rest correctly) |
| resting orders cancelled by them | 11 |
| largest arrival-to-cancel delay | 3 jiffies |
| crosses left unexplained | **0** |

## Decision
When an incoming order would trade with orders that NSE then cancels within a few jiffies, with
no trade, those resting orders are removed at the moment of arrival, and the incoming order
continues as if they were not there.

The files carry no client IDs, so Mode M cannot know in advance which orders are the same
client's. It will treat these as known exceptions: take NSE's cancel records as given, and
report the count rather than score them as mismatches.

**Confidence:** high that this is what NSE did here (7 of 7, strict check). *Which* side NSE
cancels may depend on a per-member setting. In this sample it was always the resting side.
