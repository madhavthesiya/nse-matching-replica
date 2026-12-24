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
cancels may depend on a per-member setting: see the last section.

## Update (2026-12-10): two more forms, found by Mode M

**1. Skip and continue.** Mode O only sees a self-trade when something is left over that crosses
the book. Mode M sees more: an incoming order that **skips** one resting order, trades with the
orders *behind* it, and NSE cancels the skipped order moments later. Mode M models this as:

> Walking the orders an incoming order would reach, in priority order: one that NSE cancels
> within 20 jiffies of the arrival, and that NSE did not trade in this event, is removed, and the
> incoming order carries on past it.

That covers 30 events (41 resting orders) in Mode M. NSE's cancel came 1–3 jiffies after the
arrival for 37 of the 41, and after 4, 4, 5 and 10 jiffies for the other four. The walk uses each
resting order's **full** quantity, not an iceberg's shown slice. Using the slice let the walk
reach further and found 36 more "self-trades". Their cancels came 6–20 jiffies later, and they
matched no extra trades, so they were coincidences.

Without this rule (`replicate --mode M --without self-trade`), trades matched before each
instrument's first difference drop from 98.55% to **78.24%**, and 31 events differ instead of
1.

**2. IOC orders that NSE stopped early.** Mode O now checks every IOC remainder: was the book
still crossing the IOC's price when NSE stopped it? This happened **12 times**:

| What happened to the orders the IOC could still have traded with | Count | Explanation |
| --- | --- | --- |
| NSE cancelled all of them within the self-trade window | 11 | resting side cancelled, as above |
| they stayed in the book | **1** | the **incoming** order was cancelled |

The single case is BHARTIARTL:

```
09:15:04.8491  buy  190404   921 @ 1216.35  (disclosed 93)
09:15:04.9079  IOC sell 190494  3770 @ 1216.35
               17 fills, down to 44 @ 1216.35 with 188096 (ahead of 190404 in the queue)
09:15:04.9082  cancel 190494, with 2410 left
                 ... although 190404 at 1216.35 was next in line
09:15:07.4490  cancel 190404    (2.5 s later: not a self-trade cancel)
```

The IOC stopped exactly at 190404, which then stayed in the book for 2.5 seconds. The
explanation that fits is NSE's "cancel active" choice: the two orders are the same client's, and
this member chose to have the **incoming** order cancelled. NSE lets each member choose cancel
passive or cancel active (NSE FAQ on self-trade prevention). Its default is cancel passive,
which fits the other 18 cases (7 + 11).

## Decision (updated)
- **Cancel passive** (18 cases: 7 found by Mode O, 11 IOC cases; 30 events in Mode M, including
  the skip-and-continue form): Mode M removes the resting order on arrival, as described above.
- **Cancel active** (1 case): Mode M cannot predict it. The files carry no client IDs, and here
  no quick cancel record gives the pair away, as it does for cancel passive.
  Mode M reports it as its own class, "self-trade, incoming cancelled (inferred)", and re-syncs
  the book. It is not counted as an unexplained difference. The oracle prints it as a note.

**Confidence:** cancel passive: high (18 of 18 fit the strict check). Cancel active: medium. It
is the only explanation in the documents that fits, but it rests on a single case, and client
IDs would be needed to prove it.

## What this rule reads from NSE's files (2026-12-24)

This rule is not a prediction. Without client IDs the engine cannot know that two orders are the
same client's, so for each arriving order the replay looks ahead in NSE's own files at two things:

1. NSE's **later cancel records**: was this resting order cancelled within 20 jiffies?
2. NSE's **trades for this same arrival**: did NSE fill this resting order in it?

The second is the more serious one, because it is part of the answer Mode M is scored on. It can only
stop the rule from removing an order; it never adds a trade or sets a quantity. What each input is
worth, in trades matched before each instrument's first difference:

| Version of the rule | Trades matched | Events that differ | Orders removed |
| --- | --- | --- | --- |
| off (`--without self-trade`) | 78.24% | 31 | 0 |
| cancel records only, 20 jiffies | 69.44% | 67 | 111 |
| cancel records only, 6 jiffies | 98.37% | 2 | 40 |
| cancel records only, 3 jiffies | 96.13% | 4 | 37 |
| **both, 20 jiffies (what Mode M uses)** | **98.55%** | **1** | **41** |
| both, 6 jiffies | 98.37% | 2 | 40 |
| both, 3 jiffies | 96.13% | 4 | 37 |

Without the trades, a 20-jiffy window is too wide: it also removes orders that NSE filled in that
arrival and whose cancel came soon after. At 6 or 3 jiffies the trades make no difference. A
6-jiffy window gets close to the full result, but 6 was picked by looking at this same sample, so
it is not evidence that 6 is right on another day.

The rows other than the first and the bold one were measured on 24 December 2026 by editing the
condition in a copy of commit `a9ac117`; the repository has no switch for them.

So the 98.55% means: given which resting orders NSE's self-trade check removed, the engine
matches 98.55% of trades. An exchange that sees client IDs would not need the look-ahead.
No other rule in Mode M reads NSE's later cancels or the trades it is scored on: price protection
uses only NSE's trades from before the order.

## F&O (2026-12-14): no case in the sample

NSE's F&O sample shows no self-trade prevention:

- Mode O ([results/fo-oracle-mode-o.txt](../../results/fo-oracle-mode-o.txt)): 0 self-trade
  preventions, and 0 plain IOCs stopped while their book still crossed.
- Mode M ([results/fo-matching-mode-m.txt](../../results/fo-matching-mode-m.txt)): 0
  self-trade preventions applied, and `replicate --segment fo --mode M --without self-trade`
  gives the same result.

The rule stays on for F&O, so it would apply as in CM, but this sample does not test it.

**Multi-leg legs are kept out of the walk.** NSE stops 5,711 legs of 2-leg and 3-leg orders
while their own book still crosses; Mode O counts them apart (`legs_stopped_crossing`). That is
the multi-leg rule ([multi-leg-orders.md](multi-leg-orders.md)), not a self-trade. If Mode M
walked a leg like a plain order, a resting order that NSE happened to cancel within 20 jiffies
would be taken for a self-trade, and with `--without multi-leg` the leg's difference would be
hidden. The test "Mode M F&O: a leg that can't fill stops the whole multi-leg order" and the
mutant "F&O M: self-trade walk on legs" cover it.
