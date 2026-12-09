# Matching rules

> **Write this file yourself before writing any engine code** (Stage 1, task 1).
> Answer every question below in your own words, with an example where it helps.
> Where NSE's behaviour is documented, cite the document. Where it isn't, say so and
> point to the `docs/rules/` note that will settle it.

## 1. Priority
- In what order are resting orders matched? What exactly is an order's "priority time"?

## 2. Trade price
- When an incoming order crosses a resting one, at which price does the trade happen, and why?

## 3. Order types
For each one: what happens to the part that can't be filled immediately?
- Limit
- Market (and what if the book is empty?)
- IOC

## 4. Cancel
- What happens when the order is unknown or already filled?

## 5. Modify
- Which changes keep time priority, and which lose it? (NSE source: …)
- When an order loses priority, where does it go?
- What if a modify reduces quantity below what has already been filled?

## 6. Validation
- Quantity, price and tick-size rules. What is rejected, and with what reason?

## 7. Not decided yet (settled in Stage 2 from data)
- Market-order remainder in the regular market
- Stop-loss triggering and the priority of a triggered order
- Disclosed quantity: matching and priority

## 8. Worked examples
Write at least four small examples (a book state, an incoming order, the expected trades and
the final book). These become unit tests.
