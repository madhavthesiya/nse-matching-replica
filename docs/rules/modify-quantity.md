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

## F&O (2026-12-14): also remaining

The same test on NSE's F&O sample (`nse_stats --segment fo`, section "Modify quantity",
[results/nse-stats-fo.txt](../../results/nse-stats-fo.txt)) finds **2** plain orders that were
filled both before and after their last modify and never cancelled: **2** fit "remaining", **0**
fit "total". Fills in the modify's own jiffy count as "after", because F&O trades carry the
jiffy of the event that caused them ([trade-timestamps.md](trade-timestamps.md), F&O section).
Counting them as "before" had first suggested "total".

| Order | Before the modify | Modify | Later fills | "Total" would allow |
| --- | --- | --- | --- | --- |
| SBIN-FUTSTK-25Apr2024-0-FF, 2400000000019185 | 1,500 filled (of 3,000) at 09:15:06.908 | to 1,500 at 09:15:06.931 | 1,500 at 09:15:08.356 | 0 |
| SBIN-OPTSTK-25Apr2024-80000-CE, 2400000000024812 | 3,000 filled (of 7,500) at 09:15:06.908 | to 7,500 at 09:15:07.441 | 7,500 by 09:15:09.952 | 4,500 |

**Mode M** (our engine deciding every trade; [results/fo-matching-mode-m.txt](../../results/fo-matching-mode-m.txt))
has 0 differences in the "modify" class. Since the multi-leg rule
([multi-leg-orders.md](multi-leg-orders.md), 2026-12-14) Mode M has no difference at all on
F&O, so no book is ever re-synced: the engine's own state, built with "remaining", produced
NSE's later fills for both orders. (Before that rule, the option's book was re-synced at
09:15:08.464 for a multi-leg leg, and only the future's match was independent evidence.)

**Decision:** remaining, as in CM. F&O modify records go to the engine unchanged.
**Confidence:** consistent, but small: 2 orders of 2, both confirmed by Mode M on its own state.
