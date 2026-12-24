# Matching rules (Stage 1 engine)

This is the specification for `nse::OrderBook` and its reference model, `nse::ReferenceBook`.
Every rule here has a unit test, and the two implementations must agree on all of them.

**Scope:** one order book per stock, continuous trading only. NSE-specific behaviour that isn't
documented (market-order remainder, stop-loss, disclosed quantity, the meaning of NSE's modify
records) is settled from data in Stage 2. Section 7 lists those rules and where each will be decided.

**Units:**
- Prices are whole **paise** in `int64` (₹100.05 is stored as `10005`). There is no floating point anywhere.
- Quantities are whole shares in `int64`. Signed, so a negative quantity can be detected and rejected instead of wrapping around.
- Tick size is a parameter of the book. The default is 5 paise.

## 1. Priority

Resting orders are matched in **price-time priority**:
1. **Better price first.** Among buyers, the highest price; among sellers, the lowest price.
2. **At the same price, earlier first** (first in, first out).

An order's **priority time** is the moment it *entered the book*: when it first rested, or when it
last lost priority through a modify (section 5). The engine doesn't store a clock time. Each
price level keeps its orders in a queue, and position in the queue *is* the priority. The
reference model stores an increasing sequence number instead, which gives the same order.

A partly filled resting order **keeps** its place in the queue.

## 2. Trade price

A trade always happens at the **resting order's price**.

The resting order was there first and displayed that price. The incoming order said it would
accept *at least* that good a price, so it gets the price that was already on offer. Example: the
best ask is ₹100.05 and a buy limit at ₹100.20 arrives. The trade is at **₹100.05**.

## 3. Order types

An incoming order **crosses** the book when:
- **buy:** its limit price ≥ the best ask price
- **sell:** its limit price ≤ the best bid price

A market order crosses any non-empty opposite side. An incoming order keeps matching (level by
level, and in queue order within a level) while it has quantity left and still crosses.

| Type | Matching | Unfilled remainder |
|---|---|---|
| **Limit** | While the price crosses | **Rests** in the book at its limit price, at the back of that price's queue |
| **Market** | Against any price, best first | **Cancelled** (event reason `MarketRemainder`). The engine keeps this exchange-neutral meaning. NSE's price band and resting remainder are applied by the NSE adapter: [rules/market-price-protection.md](rules/market-price-protection.md) |
| **IOC** | While the price crosses | **Cancelled** (event reason `IocRemainder`). Never rests |

- A market order into an **empty** opposite side matches nothing, so its whole quantity is cancelled.
- The `price` field of a market order is **ignored** and not validated.

## 4. Cancel

- A resting order is removed. Event: `cancelled(id, remaining quantity, User)`.
- If the price level is now empty, it is removed too.
- An **unknown** ID, or an order that is already fully filled or cancelled, is **rejected** with reason `UnknownId`. It never crashes and is never silently ignored.

Finding and unlinking the order costs O(1): a hash lookup finds it, and it holds a pointer to
its level and its own links in that level's doubly linked list. Removing a level that becomes
empty is O(1) at the best price. Elsewhere the level is searched for in the side's sorted array
(the 32 levels nearest the best price first, then a binary search), and the entries on the
best-price side of it move down by one.

## 5. Modify

`modify(id, new_price, new_qty)`.

**Decision: `new_qty` is the new *remaining* (open) quantity, not the new total.**
- **Why:** with "remaining", every value > 0 is meaningful and there are no impossible states.
- **The alternative and its problem:** with "total", a new total ≤ the quantity already filled would need a special rule.
- **NSE:** whatever NSE's modify records actually mean is translated into this meaning by the NSE adapter in Stage 2. That keeps NSE's quirks out of the engine. See [decision 0002](decisions/0002-engine-interface.md).

| Change | Priority | What happens |
|---|---|---|
| Same price, quantity **reduced** | **Kept** | Updated in place; stays in its queue position |
| Same price, same quantity | **Kept** | No change (still reported as `modified`, kept = true) |
| Same price, quantity **increased** | **Lost** | Removed, then re-entered at the back of the same price's queue |
| **Price changed** (any quantity) | **Lost** | Removed, then re-entered like a new limit order at the new price |

**Why reducing keeps priority but increasing doesn't:** if growing an order kept its place,
anyone could place a tiny order early to "reserve" a spot and grow it later, jumping ahead of
people who committed real size on time. Reducing harms nobody behind you.

**An order that loses priority is re-entered as an incoming limit order**, so it **can trade
immediately** if its new price crosses. Example: a buy at ₹99.00 is modified to ₹101.00 while the
best ask is ₹100.05, so it trades at ₹100.05 straight away.

Events: `modified(id, new_price, new_qty, kept_priority)`, followed by any trades, in matching order.

## 5a. Disclosed quantity (icebergs)

`NewOrder::disclosed` and `modify(id, price, qty, disclosed)`. An order with
`0 < disclosed < qty` shows only a **slice** at a time; `0` (or `qty` or more) shows everything.
The rule was found in NSE's data: [rules/disclosed-quantity.md](rules/disclosed-quantity.md).

1. A new order shows a slice of `disclosed` (or what is left, if less).
2. **Every fill takes from the current slice**, whether the order is incoming or resting. A fill
   smaller than the slice shrinks it. A fill that uses it up brings a **full** new slice; any
   extra in that fill does not carry over.
3. When a resting order's slice is used up, the new slice goes to the **back of the queue** at
   its price, like a new order (in the code it moves to the tail of its level with a new
   sequence number).
4. While other orders wait at its price, a resting iceberg gives at most its slice per fill.
   **Alone at its price**, it can fill past the slice in one trade.
5. Modify: in place (same price, not larger), an iceberg keeps its slice, cut to the new
   disclosed size; a modify that makes it a plain order shows everything. When it loses its
   place, it keeps what is left of its slice if `disclosed` is unchanged, and otherwise starts a
   full one.

`shown(id)` reports what a resting order shows now. Example: sells A (100, showing 10) and
B (50, showing 5) at ₹100.00; a buy of 25 gets A 10, B 5, A 10, and the queue is then B, A.

## 5b. Multi-leg orders (several books)

One order over several books, each **leg** with its own side, limit price and quantity
(`src/matching/multi_leg.hpp`). The order is `units` equal units: one unit is
`qty / units` of every leg, so the legs keep their quantity ratio. The rule was found in NSE's
F&O data: [rules/multi-leg-orders.md](rules/multi-leg-orders.md).

1. **Every leg trades the same number of units**: the largest number that every leg's book can
   fill completely at the leg's limit right now (at most `units`). The rest of every leg is
   cancelled (`IocRemainder`). Nothing rests. With `units = 1` this is all-or-none.
2. Each book is asked first, without changing anything: `fillable(order)` is what the order
   would trade if added now, all of every level it crosses, iceberg or not (an iceberg's next
   slice stays at the same price, so an incoming order keeps trading with it). It is 0 for an
   order `add` would reject.
3. Then each leg, in the order given, runs as `add_leg(order, share)`: validated like `add`,
   then an IOC order that trades at most `share`, by sections 1 and 2, and cancels the rest.
   Events per leg: accepted (or rejected), its trades, the cancel of what is left.
4. Legs whose quantities don't divide into `units`, or two legs in one book, trade nothing.

## 6. Validation

Checks run in this order; the **first** failure is reported:

| Command | Check | Reason |
|---|---|---|
| New order | quantity ≤ 0 | `NonPositiveQty` |
| New limit or IOC | price ≤ 0 | `NonPositivePrice` |
| New limit or IOC | price not a multiple of the tick size | `OffTick` |
| New order | disclosed quantity < 0 | `NegativeDisclosedQty` |
| New order | ID belongs to an order **currently resting** in the book | `DuplicateId` |
| Cancel | ID not resting | `UnknownId` |
| Modify | ID not resting | `UnknownId` |
| Modify | new quantity ≤ 0 | `NonPositiveQty` |
| Modify | new price ≤ 0 | `NonPositivePrice` |
| Modify | new price off tick | `OffTick` |
| Modify | new disclosed quantity < 0 | `NegativeDisclosedQty` |

- Only **live** (resting) IDs collide. An ID whose order has finished may be reused. NSE order numbers are unique anyway, and this keeps the engine from remembering every ID ever seen.
- A rejected command changes nothing.

### Event order

For one command, events come out in this order:
1. `accepted` (or `modified`, or a single `rejected`, which ends the command)
2. every `trade`, in matching order
3. `cancelled`, if an IOC or market remainder is dropped

A limit remainder that rests produces no extra event. The book contents show it.

The listener must not call back into the book while handling an event.

## 7. Not decided yet (settled in Stage 2 from data)

| Rule | Stage 1 behaviour | Settled by |
|---|---|---|
| Market-order remainder in the normal market | Cancelled | **Settled:** a ±3% band around the last price; the rest is cancelled while counter orders remain, else rests ([rules/market-price-protection.md](rules/market-price-protection.md)) |
| What quantity NSE's modify record carries (total or remaining) | The engine takes remaining; the NSE adapter translates | `docs/rules/` note (44% of events are modifies, so this is critical) |
| Stop-loss triggering and the priority of a triggered order | Not supported | `docs/rules/` note |
| Disclosed (iceberg) quantity: matching and priority | **Settled:** section 5a | [rules/disclosed-quantity.md](rules/disclosed-quantity.md) |
| Tick size per stock on 10 Apr 2024 | A parameter, default 5 paise | Checked against prices in the data |

## 8. Worked examples

Prices in paise. `A 10@10000` means order A, 10 shares at ₹100.00. Each example is a unit test in
[tests/unit/test_order_book.cpp](../tests/unit/test_order_book.cpp) and runs on both implementations.

**Example 1: a limit order that rests.**
- Book: empty.
- In: buy `A 10@10000`.
- Events: `accepted(A)`.
- Book after: bids `A 10@10000`; asks empty. Best bid 10000.

**Example 2: a multi-level sweep with a partial fill.**
- Book: asks `B 7@10005`, `E 20@10005` (B first), `F 3@10010`.
- In: buy limit `G 35@10010`.
- Events:
  1. `accepted(G)`
  2. `trade(G, B, 10005, 7)`
  3. `trade(G, E, 10005, 20)`
  4. `trade(G, F, 10010, 3)`
- Book after: bids `G 5@10010`; asks empty. G's remaining 5 rests.

**Example 3: a partial fill of the resting order.**
- Book: asks `B 7@10005`, `E 20@10005`.
- In: buy `G 10@10005`.
- Events:
  1. `accepted(G)`
  2. `trade(G, B, 10005, 7)`
  3. `trade(G, E, 10005, 3)`
- Book after: asks `E 17@10005`. E keeps its place.

**Example 4: a modify that reduces quantity keeps priority.**
- Book: bids `A 10@10000`, then `D 10@10000`.
- Modify `A` → price 10000, quantity 5.
  - Events: `modified(A, 10000, 5, kept=true)`.
- Then sell `S 5@10000` arrives.
  - Events: `accepted(S)`, then `trade(S, A, 10000, 5)`. A was still first.
- Book after: bids `D 10@10000`.

**Example 5: a modify that increases quantity loses priority.**
- Book: bids `A 10@10000`, then `D 10@10000`.
- Modify `A` → 10000, quantity 15.
  - Events: `modified(A, 10000, 15, kept=false)`. A goes behind D.
- Then sell `S 5@10000`.
  - Trades `trade(S, D, 10000, 5)`.

**Example 6: a modify that changes price and crosses.**
- Book: bids `A 10@9900`; asks `B 5@10005`.
- Modify `A` → price 10010, quantity 10.
- Events:
  1. `modified(A, 10010, 10, kept=false)`
  2. `trade(A, B, 10005, 5)`, at B's price
- Book after: bids `A 5@10010`; asks empty.

**Example 7: an IOC that doesn't cross.**
- Book: asks `B 5@10010`.
- In: IOC buy `I 5@10000`.
- Events: `accepted(I)`, then `cancelled(I, 5, IocRemainder)`.
- Book after: unchanged.

**Example 8: a market order into an empty book.**
- Book: empty.
- In: market buy `M 10`.
- Events: `accepted(M)`, then `cancelled(M, 10, MarketRemainder)`.
- Book after: empty.

**Example 9: better price beats earlier time.**
- Book: bids `A 10@9995` (first), `C 10@10000` (later).
- In: sell `S 10@9990`.
- Events: `accepted(S)`, then `trade(S, C, 10000, 10)`. The better price wins, and the trade is at C's price.
