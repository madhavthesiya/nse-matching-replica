# Rule: how NSE matches a 2-leg or 3-leg F&O order

**Status:** confirmed (4,714 of 4,714 orders) · **Date:** 2026-12-14

## Question
NSE's F&O sample has 4,714 multi-leg orders: 2,869 with 2 legs and 1,845 with 3. Each leg is
its own record, on its own contract, with its own side, limit price and quantity, and all legs
share one order number. NSE's trades show that the legs are not matched as separate orders.
What decides how much each leg trades?

## What the documents say
The trade-by-trade layout (v1.19 §3.1.3) defines the field "combination type" (`2`, `3`) and
nothing about matching. We have no NSE document in this repo that describes how 2L/3L orders
match, so the rule below is inferred from the data alone.

## What the records look like
From the order file and Mode O ([results/fo-oracle-mode-o.txt](../../results/fo-oracle-mode-o.txt)):
- All 11,273 leg entries are limit IOC orders: no market legs and no stop-loss legs.
- Every order's leg entries come **back to back, in one jiffy**, and no order has two legs on
  one contract (4,714 of 4,714, from a one-off dump of the oracle's legs, not in the repo).
  Nothing else happens between an order's legs.
- Each leg's trades carry that same jiffy, and so does the cancel record of what a leg did not
  trade. 6 orders traded every leg in full and have no cancel records.
- 41 orders traded, in 99 trades. Mode M counts 98 of those as multi-leg trades. The other
  one has a stop-loss order on its other side, so it is counted as a stop-loss trade.

## Hypotheses
1. **Independent legs:** each leg is an ordinary IOC order.
2. **All-or-none:** every leg fills completely, or the whole order is cancelled.
3. **Ratio, in shares:** the order trades the largest quantity that every leg's book can fill at
   its limit, keeping the legs' quantity ratio (1:1, 1:2:1, ...), counted in shares.
4. **Ratio, in whole lots:** as 3, but in units of one lot: a unit is each leg's share of the
   ratio times one lot (the lot is inferred per underlying, [data-format.md](../data-format.md)).

## Evidence from the data
Mode O checks every order at its first leg. For each leg it adds up what the oracle's book
holds at or better than the leg's limit, works out what each hypothesis predicts, and compares
that with NSE's trades. These counts are printed by `replicate --segment fo --mode O`:

| Count (Mode O) | Value | Rules out |
| --- | --- | --- |
| multi-leg orders | 4,714 | |
| a leg could have traded alone, but the order traded less there | 4,047 | 1 |
| traded some units, not all | 35 | 2 |
| whole lots decide the fills (3 predicts trades, NSE made none) | 8 | 3 |
| **fills differ from rule 4** | **0** | |

Rule 4 fits all 4,714 orders: 6 traded every unit, 35 traded some, and 4,673 traded nothing.

Leg quantities are equal in 4,403 orders. The other 311 use ratios: 303 are 1:2:1 and 8 are
2:1:1 (counted from the order file with a one-off script, not in the repo). Examples, with the
book each leg met:

| Order (contracts) | Leg quantities | Books could fill | NSE traded | Shows |
| --- | --- | --- | --- | --- |
| ONGC 27250 CE / 27500 CE | 3,850 / 3,850 | 3,850 / 3,850 | 3,850 / 3,850 | the plain case |
| KOTAKBANK fut / 175000 CE / 175000 PE | 8,000 each | 800 / 4,000 / 400 | 400 each | not 2 (partial) |
| HINDALCO fut / 59000 CE / 59000 PE | 1,400 each | 1,400 / 1,400 / 0 | nothing | not 1 |
| SBICARD 79000 / 80000 / 81000 CE (1:2:1, lot 800) | 1,600 / 3,200 / 1,600 | 1,600 / 1,600 / 800 | 800 / 1,600 / 800 | the ratio is kept |
| HINDALCO 59000 / 61000 / 63000 CE (1:2:1, lot 1,400) | 2,800 / 5,600 / 2,800 | 1,400 / 1,400 / 2,800 | nothing | not 3: in shares, 700 / 1,400 / 700 would trade |

**Mode M** ([results/fo-matching-mode-m.txt](../../results/fo-matching-mode-m.txt)), our engine
deciding every trade:

| Mode M on the F&O sample | Trades matched before first difference | With re-sync | Differences |
| --- | --- | --- | --- |
| rule 4 (the default) | 1,384 of 1,384 | 1,384 | 0 |
| `--without multi-leg` (rule 1) | 513 of 1,384 | 1,362 | 5,711 multi-leg events |

With rule 4, every one of the 299,767 events gives NSE's fills and NSE's book, and all 98
multi-leg trades match in order, at NSE's prices. So a leg trades like any IOC order once its
share is fixed: best price first, oldest order first.

## Decision
Rule 4. The engine has one generic operation for it (`src/matching/multi_leg.hpp`):
- `multi_leg_units(legs, units)` asks each leg's book, read-only, how much the leg could fill
  (`fillable`), and returns the units every leg can fill completely, at most `units`;
- `add_leg(order, max_fill)` executes one leg as an IOC order that trades at most its share and
  cancels the rest;
- `execute_multi_leg(legs, units)` does both. With `units = 1` it is all-or-none.

The engine knows nothing about lots or NSE. The NSE adapter (Mode M) works out `units` as
gcd(leg quantities) / lot. It asks the engine for the units at an order's first leg, then sends
each leg's share at that leg's own record, because NSE logs, and Mode M compares, one record per
leg. Mode O checks the rule with its own code, from the oracle's books, not the engine's.

Tests: `tests/unit/test_multi_leg.cpp` (both books, the sample's cases above), the multi-book
differential fuzz (`differential: multi-leg orders across several books`; `diff_fuzz --books 4
--multi-leg-pct 10`), Mode O and Mode M tests in `test_oracle_fo.cpp` and
`test_matching_replay_fo.cpp`, and the synthetic F&O sample, whose 2-leg and 3-leg orders are
executed by the rule. Mutants in `scripts/mutation_check.sh`: legs fill on their own,
all-or-none, ratio ignored, units in shares (oracle and Mode M), legs sent as lone IOCs.

**Confidence:** high for this sample: 4,714 of 4,714 orders, and each other hypothesis is
contradicted by orders that rule 4 explains. The sample cannot show:
- legs on one contract (none), or market or stop-loss legs (none);
- a price condition on the whole order beyond each leg's own limit: every outcome is explained
  by the legs' own limits;
- a book that changes between the legs: nothing happens between an order's legs, so whether
  NSE checks every leg before executing any is not visible. The engine checks first.
