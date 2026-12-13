# Rule: how NSE logs a stop-loss order being triggered

**Status:** confirmed · **Date:** 2026-12-09

## Question
A stop-loss (SL) order waits outside the book until the market trades at its trigger price,
then becomes an ordinary limit order. The order file has no "trigger" activity code. How can a
replay tell when an SL order joined the book?

## What the documents say
Layout v1.11 lists only activities 1 (entry), 3 (cancel) and 4 (modify), and a stop-loss flag.
Nothing about triggering.

## Evidence from the data
Mode O first treated every entry record as a new order. It found **180** regular-market entry
records for orders that were already live. Checking the raw file (awk over
`CASH_Orders_DDMMYYYY.txt`):

| Property of the 180 repeated entries | Count |
| --- | --- |
| previous record for the order is its own entry (activity 1) | 180 |
| stop-loss flag set on both records | 180 |
| every field after the symbol identical (quantity, price, trigger, flags) | 180 |
| repeated 1 jiffy after the first entry | 132 |
| repeated more than 20 jiffies later | 48 |

So a repeated, identical entry record is the trigger. The 132 at +1 jiffy were entered with a
trigger the market had already passed, so they triggered at once. The 48 later ones were
triggered by a later trade.

Treating the repeat as the trigger (Mode O, [results/oracle-mode-o.txt](../../results/oracle-mode-o.txt)):
- 0 entries for live orders remain;
- **0** SL orders trade without a trigger record first (every SL fill comes after its repeat);
- S2 passes with 0 failures.

## Decision
A regular-market entry record for an order that is waiting as an untriggered stop-loss, on the
same side, is its **trigger**. From then on the order is an ordinary limit order at its limit
price: it trades, rests, is modified and is cancelled like any other. The engine (Mode M) must
log the same thing when its own SL order triggers.

**Confidence:** high for the logging format (180 of 180, no exceptions). *When* NSE decides an
SL has triggered (which trade, last-traded-price rule) is not settled here; Mode M will test it.

## F&O (2026-12-14): the same format

NSE's F&O sample logs a trigger the same way ([results/nse-stats-fo.txt](../../results/nse-stats-fo.txt),
section "Stop-loss: repeated entry records"):

| Property | Count |
| --- | --- |
| plain orders with more than one entry record | 53 |
| of which stop-loss orders | 53 |
| every field but the time identical | 53 |
| repeated in the same jiffy as the entry | 19 |
| repeated more than 20 jiffies later | 34 |

CM repeats an at-once trigger 1 jiffy after the entry; F&O repeats it in the same jiffy. That
fits F&O stamping follow-up records in the jiffy of the event that caused them
([trade-timestamps.md](trade-timestamps.md), F&O section).

Mode O on F&O ([results/fo-oracle-mode-o.txt](../../results/fo-oracle-mode-o.txt)): 191
stop-loss orders parked, 53 triggered by their repeated entry, **0** traded with no trigger record
first; S2 passes. Mode M ([results/fo-matching-mode-m.txt](../../results/fo-matching-mode-m.txt)):
7 trades involve a stop-loss order, and all 7 match with re-sync, 2 of them before their
contract's first difference. The other 5 come after a multi-leg difference in their contract,
the only difference class left. 0 events fall in the stop-loss class.

**Decision:** the CM rule holds for F&O unchanged, in the same code.
