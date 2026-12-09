# Rule: what quantity a modify record carries

**Status:** confirmed · **Date:** 2026-12-09

## Question
An NSE modify record (activity `4`) carries a quantity. After an order has been partly filled,
is that quantity the order's new **total** (including what already traded) or its new
**remaining** open quantity? 44% of regular-market events are modifies, so getting this wrong
would corrupt most books.

## What the documents say
Layout v1.11 and spec v1.19 only call the field "Volume Original". Neither says what it
means after a partial fill. Nothing else found.

## Hypotheses
1. **Total:** fills after the modify use up `modify qty − fills before it`.
2. **Remaining:** fills after the modify use up `modify qty`.

## Evidence from the data
`nse_stats`, section "Modify quantity" ([results/nse-stats.txt](../../results/nse-stats.txt)).

**Which orders were tested:** orders that
- were filled both before and after their last modify, and
- were never cancelled.

Fills come from NSE's trade records up to the end of the order file (09:15:12.026), with
trade time compared with modify time.

| Hypothesis | Orders where later fills exactly use up the quantity | Contradicted |
| --- | --- | --- |
| 1. Total | **0** of 432 | 432 |
| 2. Remaining | **422** of 432 | **0** |

The other 10 orders were still resting when the file ends. Their later fills are smaller
than the modify quantity, which is consistent with "remaining" (the rest was still open).

Example: an order for 50 shares was filled 21, then modified at the same price with quantity
**29** (= 50 − 21).

## Decision
**Remaining.** The engine's modify already takes the new remaining quantity
(docs/matching-rules.md, section 5), so NSE modify records go to the engine unchanged.

**Confidence:** high. The two hypotheses make clearly different predictions, and only one is
ever supported.
