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

**What it does not prove.** The same person wrote both implementations, from the same rule
notes. A rule misread the same way in both would not show up as a disagreement between them.
What guards against that is the comparison with NSE's trades, which neither implementation
controls.

**How it was checked itself.** Two planted bugs:
- A 4% market-protection band instead of 3% made exactly the three instruments that the rule
  note uses as evidence fail.
- Reversing time priority in the auction made 219 instruments fail.
