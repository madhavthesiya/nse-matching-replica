# Independent check in Python

`check.py` is a second implementation of the whole replication, kept slow and simple on
purpose. It was written from the rule notes in [docs/](../../docs), not from the C++ code, and
shares nothing with it: it has its own parser for NSE's fixed-width files, its own auction, its
own carry-over to 09:15, and its own order book and matching (icebergs, self-trade prevention,
market price protection, stop-loss triggers).

For each instrument it checks three things against NSE's own trade file:
1. the opening auction: price, volume and the fill list in order;
2. the 09:15 book after carry-over;
3. every continuous-trading trade, in order, to the end of the sample.

It also checks that each of those results equals the C++ engine's, through the golden files
in [tests/golden/](../../tests/golden). Both sides compute the same FNV-1a hashes
independently.

```bash
python3 -I tools/python_check/check.py                 # 5 instruments (ACC, BAJFINANCE, CPSEETF, BHARTIARTL, AXISBANK)
python3 -I tools/python_check/check.py --all           # every instrument in the golden files
python3 -I tools/python_check/check.py ACC-EQ BEL-EQ   # chosen ones
```

Standard library only, Python 3.8+. With `--all` it takes about 15 s.

**Result:** all 430 instruments agree with NSE and with the C++ engine
([results/](../../results)). BHARTIARTL is the one exception. Like the C++ engine, the check
departs from NSE in the event classified as an inferred self-trade with the incoming order
cancelled ([docs/rules/self-trade-prevention.md](../../docs/rules/self-trade-prevention.md)).
There the check confirms that it leaves NSE in the same event as the C++ engine.

## F&O (`--segment fo`)

```bash
python3 -I tools/python_check/check.py --segment fo    # every F&O contract, about 30 s
```

The same idea on NSE's F&O sample, again written from the rule notes: its own parser for the
112- and 124-byte F&O records, its own lot sizes (the gcd of each underlying's quantities), and
its own multi-leg rule ([docs/rules/multi-leg-orders.md](../../docs/rules/multi-leg-orders.md)):
every leg trades the same number of whole-lot units, the most every leg's book can fill. A
multi-leg order spans two or three contracts, so it replays every contract at once, in file
order. It checks:
1. every contract's trades, in order, against NSE's trades in the window;
2. the same trades against the C++ engine's (`tests/golden/fo-mode-m.csv`);
3. every book at the window's end against NSE's own (Mode O, `tests/golden/fo-book-end.csv`).

**Result:** all 234 contracts with trades agree with NSE and with the C++ engine (1,384 trades),
and all 2,177 non-empty books at the window's end equal NSE's
([results/python-check-fo.txt](../../results/python-check-fo.txt)).

**How it was checked itself.** Three planted bugs, each in the multi-leg rule:
- all-or-none instead of whole units: 42 contracts fail, 12 end books differ;
- units counted in shares instead of lots: 9 contracts fail, 2 end books differ;
- every leg as its own IOC order: 315 contracts fail, 237 end books differ.

**What it does not prove.** The same person wrote both implementations, from the same rule
notes. A rule misread the same way in both would not show up as a disagreement between them.
What guards against that is the comparison with NSE's trades, which neither implementation
controls.

**How it was checked itself.** Two planted bugs:
- A 4% market-protection band instead of 3% made exactly the three instruments that the rule
  note uses as evidence fail.
- Reversing time priority in the auction made 219 instruments fail.
