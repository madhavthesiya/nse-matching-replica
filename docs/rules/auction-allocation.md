# Rule: the opening auction's price and who gets filled

**Status:** confirmed · **Date:** 2026-12-09

## Question
At the end of pre-open, NSE matches every instrument's collected orders at one price.
1. Does NSE's documented price rule (max volume, then min unmatched quantity, then nearest the
   previous close) reproduce its auction prices?
2. When there are more shares on one side than the other at that price, **which orders get
   filled**, and in what order? The documents we had described the price, not the allocation
   (see the update at the end: SEBI's circular does give the order).

## What the documents say
NSE's pre-open FAQ gives the price rule and its two tie-breaks. Nothing we found at the time
said where market orders stand in the allocation queue. A natural guess, and the plan's first
hypothesis, was "market orders first" (as in continuous matching, where a market order is the
most aggressive).

## Method
Mode A ([results/auction-mode-a.txt](../../results/auction-mode-a.txt)):
1. For each instrument, rebuild the pre-open book just before its first auction trade. A modify
   that changes the price, or raises the quantity, takes a new priority time.
2. Compute the price and allocate the volume under each candidate rule.
3. Compare with NSE's auction trades. NSE writes an instrument's fills in allocation order, 1
   jiffy apart, so the comparison is fill by fill, not just totals.

## Evidence

**Price:** our price = NSE's for **344 of 344** instruments with an auction. The traded volume
also matches for 344 of 344, and so does the bhavcopy open. 78 instruments with pre-open orders
but no auction trades: we find no price for any of them either. The tie-breaks matter:
- 173 instruments had several prices with the largest volume, settled by the smallest unmatched
  quantity;
- 64 more were still tied and needed the previous close;
- the "exactly midway, use the previous close" case never occurred.

**Allocation**, for the 344 instruments and the 15,600 orders NSE filled:

| Market orders are queued... | Orders with NSE's quantity | Instruments with NSE's exact fill list |
| --- | --- | --- |
| first, ahead of all limits | 15,251 (1,701 wrong) | 72 |
| as limits at the auction price, by time | 15,353 (1,276 wrong) | 118 |
| **last, behind every limit order** | **15,600 (0 wrong)** | **344** |

Example (ACC, auction at 2,524.30):
- **Sell side:** the two market sells are filled after the limit sells at 2,524.30, even though
  one market sell was entered earlier than one of those limits.
- **Buy side:** volume ran out partway through the last limit buy at 2,524.30 (130 of 200), so
  none of ACC's market buys got any shares.

## Decision
**Market orders are allocated last.** Each side's queue is:
1. limit orders, best price first;
2. at the same price, earliest priority time first;
3. then market orders, by time.

Fills pair the two queues in order. Market orders that miss out are converted by NSE to limit
orders at the auction price (docs/data-format.md) and carried into the normal market.

With this rule, replaying the day with *our* auction fills in place of NSE's gives a 09:15 book
identical to Mode O's (same hash over every order's side, price, quantity and queue position),
and the rest of the replay passes S2 with 0 failures.

**Confidence:** high. 344 of 344 fill lists match exactly, fill by fill, and both alternatives
fail on hundreds of orders. The pre-open priority model (a new time on a price change or a
quantity increase) is confirmed along with it: a wrong model would reorder some queue.

## Update (2026-12-14): the allocation order is documented

The order was published after all. SEBI's master circular for stock exchanges (July 2021,
chapter 1 "Trading", section 18.1.11) says that once the price is discovered, "limit orders
shall be given priority over market orders", in this sequence:
1. eligible limit orders matched with eligible limit orders;
2. residual eligible limit orders matched with market orders;
3. market orders matched with market orders.

On each side that puts every limit order that accepts the price ahead of every market order,
which is the rule the data picked. So this note confirms a documented rule, fill by fill; it
did not find an undocumented one. The data adds details the circular does not spell out: the
pre-open priority model above (a new time on a price change or a quantity increase), market
orders queued by time, and NSE's fills written in allocation order.

NSE reversed the order from 7 September 2026: market orders first, then residual market orders
against limit orders, then limit against limit (NSE, "FAQs on Pre-open Session in Equity (CM)
Segment", July 2026). The sample (10 April 2024) predates the change, so the rule here is the
old one. On data from 7 September 2026 on, "market orders first" is the rule to test.
