# Rule: disclosed quantity (iceberg orders)

**Status:** confirmed on the sample · **Date:** 2026-12-09

## Question
An order can carry a *disclosed quantity* (DQ): only that much is shown in the book, and the rest
is hidden until the shown part trades. What exactly is shown at each moment, and where does the
order stand in the queue when a new part is shown? The engine needs this to choose the same
resting order as NSE for every fill.

## What the documents say
Layout v1.11 has a disclosed-quantity field on every order record. NSE's public FAQ says the
disclosed part is shown and the rest is released "as and when the disclosed quantity is traded".
Nothing says how a slice is counted, how it interacts with fills on entry or a modify, or where
a new slice sits in the queue.

## How it was checked
Icebergs are common: **19,796** of the 66,364 regular-market entries have
`0 < DQ < quantity` (DQ is about 10% of quantity; 29 are a little under 10%, from rounding).

Mode O applies NSE's own trades, so it can test a model of the shown slice: for each fill
against a resting order, the fill must fit inside what the model says was shown. A fill bigger
than the slice while other orders wait at that price means the model is wrong (NSE would have
moved on to the next order). The check was built into the oracle (`fills_over_visible`), and
each rule below was added only after tracing the failures it removed in the raw files.

| Model | Fills that break it |
| --- | --- |
| shown = min(DQ, remaining); a used-up slice goes to the back of the queue | 46 |
| + fills on the way in use up part of the first slice (counted in total) | 38 |
| + a fill that uses up a slice brings a full new one; extra does not carry | 2 |
| + fills on the way in follow the same per-fill rule | 19 (a wrong modify rule) |
| + a modify keeps a partly used slice only if DQ is unchanged | **0** |

## Evidence from the data
Traced orders (all 10 Apr 2024; quantities from the trade file):

- **Requeue (AUROPHARMA 176558, DQ 68, and 178258, DQ 11, same price).** A market buy of 321
  takes 31, 11, 68, 11, 68, 11, 68, 11, 42: the two icebergs take turns. Each new slice is
  behind the other order, so a used-up slice goes to the back of the price queue. BHARTIARTL
  188020 (DQ 96) and 188025 (DQ 74) alternate the same way.
- **Fills on the way in (BHARTIARTL 188020, 957, DQ 96).** It trades 4 as the aggressor; its
  first resting fill is **92**, then 96s.
- **...but only one slice at a time (AUROPHARMA 176558, 674, DQ 68).** It trades 50 then 90 as
  the aggressor (140 in total); its resting fills are 10 + 34 + 24 = **68**, a full slice. The
  90 used up the 18 left after the 50, and a full slice followed. Counting the 140 in total
  (140 mod 68 = 4, so 64 shown) breaks this order.
- **The extra does not carry (BHARTIARTL 205418, 440, DQ 44).** 29 on the way in leaves 15
  shown. Small sellers then take 7 and 15; the 15 is bigger than the 8 left, and the order is
  alone at its price, so it is one trade. The next fill is a full **44**, not 37.
- **Modify, same DQ (AXISBANK 168798, 188, DQ 34).** A fill of 1 leaves 33 shown. A modify moves
  it to a new price (so it loses its place). Its next fill is **33**, then 34s.
- **Modify, new DQ (BALRAMCHIN 186841, DQ 62 then 74; CASTROLIND 192170, 247 then 155).** After
  the modify the next fill is a full new slice (74, 155).

Result with the full model (Mode O, [results/oracle-mode-o.txt](../../results/oracle-mode-o.txt)):
2,270 fills of resting icebergs, 1,318 slices used up and replaced, **0** fills bigger than the
slice while others wait, 255 bigger than the slice while alone at the price. S2 passes.

## Decision
For an order with `0 < DQ < remaining` (otherwise everything is shown):

1. **Shown slice.** A new order shows a slice of DQ (or what is left, if less).
2. **Every fill takes from the current slice**, whether the order is the aggressor (on entry,
   after a modify, after a stop-loss trigger) or resting. If the fill is smaller than the slice,
   the slice shrinks by the fill. If the fill uses the slice up, a **full new slice** of DQ is
   shown; any extra in that fill is **not** taken from the new slice.
3. **Requeue.** When a resting order's slice is used up and it has quantity left, the new slice
   goes to the **back of the queue** at its price, like a new order.
4. **Alone at a price.** A single fill can be bigger than the shown slice only when no other
   order waits at that price; NSE then logs it as one trade (rule 2 still sets the next slice).
5. **Modify.** A resting iceberg that is modified keeps what is left of its slice if its DQ is
   unchanged (even if it moves price and loses its place); with a new DQ it shows a full new
   slice. A modify that keeps its place keeps its slice (capped at the new quantity).

## In the engine
`OrderBook` and `ReferenceBook` implement the same five rules (`NewOrder::disclosed`,
`modify(..., disclosed)`, `shown(id)`; [matching-rules.md](../matching-rules.md) section 5a). The
differential tester gives 20% of random limit orders a disclosed quantity and compares every
order's shown slice as well as the book; `scripts/mutation_check.sh` plants six iceberg bugs, and
each one fails the tests.

Mode M (our engine deciding every trade), before and after:

| | before | after |
| --- | --- | --- |
| NSE trades matched before each instrument's first difference | 49.64% | **98.12%** |
| NSE trades matched with re-sync | 81.87% | **99.72%** |
| instruments never diverged (of 288 with trades) | 214 | **282** |
| events with a difference | 240 | **6** |
| of which involve an iceberg | 237 | 3 |

**Confidence:** high for rules 1-5 (0 exceptions in 2,270 fills, and each traced by hand).
Rule 4 is one fill, not two slice fills merged into one record: merging would leave BHARTIARTL
205418 showing 44 - 7 = 37 after its 15, but NSE's next fill is 44. When fills of slices are
separate events (another order or another aggressor in between), NSE logs separate trades.
Assumed, with no traced case: the slice after a stop-loss trigger is full; a modify that turns
an iceberg into a plain order, or the reverse, shows a full new slice; a modify that keeps its
place and changes DQ keeps its slice, capped at the new DQ.

## F&O (2026-12-14): the field is not an iceberg

In NSE's F&O sample the disclosed-volume field never describes a slice
([results/nse-stats-fo.txt](../../results/nse-stats-fo.txt), section "Disclosed volume field"):

| Records | DQ = 0 | DQ = quantity | 0 < DQ < quantity |
| --- | --- | --- | --- |
| entry | 64,405 | 34,408 | 0 |
| modify | 37,267 | 104,203 | 0 |
| cancel | 37,941 | 21,538 | 8 |

The 8 are all cancels, and in all 8 the field equals the quantity minus what had filled so far:
the unfilled rest, not a slice.

**Decision.** For F&O the NSE adapter ignores the field. Mode O shows every F&O order in full,
and Mode M sends the engine a disclosed quantity of 0 (`MatchingReplay::disclosed` in
`src/replay/matching_replay.cpp`). The engine does not change. On this sample, CM's reading
would give the same trades, because every entry and modify has DQ 0 or the whole quantity. The
adapter ignores the field so that it never invents an iceberg from a field that means
something else in F&O.

**Tests.** "oracle F&O: the disclosed-quantity field is not an iceberg slice" and "Mode M F&O:
the disclosed-quantity field is not an iceberg". In the Mode M test, the same day replayed as CM
gives one iceberg difference. The mutants "F&O: disclosed field is an iceberg" (Mode O) and
"F&O M: disclosed field is an iceberg" (Mode M) each fail the tests.
