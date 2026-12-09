# 0003: No binary event file (`events.bin`); load text into memory instead

**Status:** accepted, 2026-12-09. Replaces the "parse once into `events.bin`" plan item.

## Context
The plan called for an `nse_load` tool that converts NSE's text files into a fixed-size binary
`events.bin`. Replay and benchmarks would read that file, keeping text-parsing cost out of
matching measurements.

## Measurement
`nse_stats` (release build) parses and loads **all 600,000 order and trade lines in about
350 ms**, with every field validated ([results/nse-stats.txt](../../results/nse-stats.txt)).

## Decision
**No binary file.** Every tool calls `load_day()` and works on the in-memory
`std::vector<OrderEvent>` / `std::vector<TradeEvent>`.

## Why
- The goal (no parsing inside timed regions) is met just as well by loading first and then
  timing only the replay over the in-memory vectors.
- **A binary format is a second source of truth.** It needs versioning and its own tests, and
  a stale `events.bin` could silently disagree with the text.
- 350 ms once per run is irrelevant next to a replay or a benchmark run.

## Revisit if
Load time starts to dominate a workflow, for example a full-day file with tens of millions of
records, or a benchmark harness that reloads per iteration.
