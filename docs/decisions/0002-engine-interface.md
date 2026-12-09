# 0002: Matching engine interface and data structures (Stage 1)

**Status:** accepted, 2026-12-09.

## Context

Stage 1 builds a price-time matching engine that later replays NSE's order log (Stage 2) and is
optimised (Stage 3). The design has to be:
- easy to prove correct now
- able to absorb NSE-specific rules later without rewrites
- easy to measure and replace piece by piece

## Decisions

### 1. Plain type aliases, not strong types
`Price`, `Qty` and `OrderId` are aliases (`using Price = std::int64_t`).

- **Alternative:** a small wrapper struct per type, so the compiler rejects passing a quantity where a price is expected.
- **Why not (yet):** it adds boilerplate (operators, hashing, printing) to every line of a small codebase, and the differential tester and unit tests catch swapped arguments quickly.
- **Revisit** if a mix-up bug ever gets past the tests.

### 2. Prices and quantities are int64; no floating point
- Paise as integers make equality and tick checks exact.
- `Qty` is signed so that invalid negative input can be rejected rather than wrapping around.
- int64 headroom for price × quantity is checked in `tests/unit/test_assumptions.cpp`.

### 3. Events go out through a listener with virtual methods
The book never returns containers; it calls `Listener` methods in a fixed order
(see [matching-rules.md](../matching-rules.md), section 6).

- **Alternative:** make the listener a template parameter, so calls can be inlined with no virtual dispatch.
- **Why virtual now:**
  - it's simple
  - tests can plug in a recorder
  - the cost is one indirect call per event
- Changing it is a candidate Stage 3 optimisation, made **with before/after measurements**, not assumed.

### 4. Modify quantity means the new *remaining* quantity
Every value > 0 is valid, and there's no "new total below the filled quantity" case to define.
NSE's modify records are translated into this meaning by the NSE adapter in Stage 2, so the
engine stays independent of NSE's record format.

### 5. Book data structures

| Piece | Choice | Cost |
|---|---|---|
| Price levels | `std::map<Price, Level>` per side, one comparator type with a direction flag, so the best price is `begin()` on both sides | best price O(1); new level O(log L) |
| Queue at a price | Intrusive doubly linked list: `prev`/`next` live inside `Order` | append, unlink O(1); no allocation per link |
| Order lookup | `std::unordered_map<OrderId, std::unique_ptr<Order>>` | O(1) average |
| Level erase on cancel | Each order stores its level's map iterator | erase O(1) amortised, no search |

- **Why one comparator type for both sides:** bids and asks are then the *same* map type, so an order can store an iterator into either one. That is what makes cancel O(1), including removing a level that has become empty.
- **Known costs, left for Stage 3:**
  - `std::map` nodes and orders are separate heap allocations scattered in memory, which is cache-unfriendly.
  - Every order is a `new`/`delete`.

  Stage 3 replaces these one at a time (flat arrays of levels, an order pool) and measures each change.

### 6. Correctness strategy
- **Reference model** (`ReferenceBook`): a flat vector scanned linearly, written to be obviously correct.
- **Differential tester:** the same random commands go to both books. It compares every event, the best prices after every command, and the full book periodically.
- **Invariant checker:** walks the whole book after every command in debug builds. It checks:
  - FIFO order
  - level totals and counts
  - links and iterators
  - index consistency
  - the book is never crossed
- **Limitation:** one author wrote both books, so a shared misunderstanding of a rule could pass. The worked examples in `matching-rules.md` were written before the code and are unit tests on both books, which guards against that.

## Consequences
- NSE-specific rules (market-order remainder, stop-loss, disclosed quantity) can be added as explicit switches without changing the interface.
- Stage 3 has clean, separately replaceable parts and a "before" benchmark for each.
