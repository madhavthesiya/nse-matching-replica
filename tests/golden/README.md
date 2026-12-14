# Golden files

Derived results of replaying NSE's 10 Apr 2024 samples, cash market (CM) and F&O. They contain
prices, counts and hashes, never NSE's records. `scripts/golden_check.sh` regenerates them and
compares them with these copies. Stage 3 runs that check after every speed change, to show the
change altered no result.

| File | One row per instrument with... |
| --- | --- |
| `auction.csv` | an opening auction: our price, volume, number of fills, and a hash of our fill list in allocation order |
| `book-0915.csv` | a non-empty book at 09:15 (Mode O): resting orders and a hash of the book in priority order |
| `mode-m.csv` | NSE trades in the window: NSE's trade count, trades matched (with re-sync and before divergence), differing events, our trade count, and a hash of every fill our engine made, in order |
| `fo-mode-m.csv` | F&O: as `mode-m.csv`, one row per contract |
| `fo-book-end.csv` | F&O: a non-empty book at the window's end (Mode O, NSE's own trades): resting orders and a hash of the book. The F&O books start empty at 09:15, so there is no 09:15 file |

The hashes are FNV-1a 64-bit over each value's 8 little-endian bytes
([src/replay/fnv.hpp](../../src/replay/fnv.hpp)):
- fills: `(buy id, sell id, price, quantity)`;
- books: `(side, price, order id, quantity)`, with side 0 = buy and 1 = sell, bids then asks, best first.

`tools/python_check` computes the same hashes independently.

Update them only for an intended change in results: run `scripts/golden_check.sh --update` and
explain the diff in the commit message.
