# Rule: tick size per instrument

**Status:** confirmed for replication purposes · **Date:** 2026-12-09

## Question
The engine rejects prices that aren't a multiple of the book's tick size. Which tick applied
to each instrument on 10 Apr 2024? A tick that is too large would reject real NSE orders.

## What the documents say
In April 2024 NSE equities generally traded in ₹0.05 steps, while ETFs and some debt
instruments used ₹0.01. No per-instrument list ships with the sample.

## Hypotheses
1. 5 paise for every instrument.
2. Infer per instrument: 5 paise if every observed price is a multiple of 5, else 1 paisa.

## Evidence from the data
`nse_stats`, section "Tick size" ([results/nse-stats.txt](../../results/nse-stats.txt)). It
takes the gcd of every non-zero order price and every trade price per instrument.

| Result | Instruments |
| --- | --- |
| Every price a multiple of 5 paise | 516 |
| Some price not a multiple of 5, so the tick must be 1 paisa | **91** |

The 91 are mostly treasury bills (49 of 84 `TB`), government securities (5 of 20 `GS`),
ETFs (21 of 352 `EQ`) and InvIT/REIT units (`IV`, `RR`). This matches NSE's practice. So
hypothesis 1 would reject real orders in 91 instruments.

## Decision
**Hypothesis 2.** Each book is created with the tick inferred from that instrument's prices.

**Limit:** an instrument whose real tick is 1 paisa could, by chance, show only multiples of 5.
That costs nothing for replication, because no observed order is rejected either way. It only
matters if the engine were used to validate new, unseen orders.
