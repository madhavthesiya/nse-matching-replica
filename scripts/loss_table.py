#!/usr/bin/env python3
"""Summarises scripts/loss_sweep.sh's CSV: one row per (loss, mode), medians over seeds."""
import csv
import statistics
import sys
from collections import defaultdict


def main(path):
    runs = defaultdict(list)
    order = []
    with open(path) as f:
        for row in csv.DictReader(f):
            key = (float(row["loss"]), row["mode"])
            if key not in runs:
                order.append(key)
            runs[key].append(row)

    def med(rows, name):
        return statistics.median(float(r[name]) for r in rows)

    print("## Results")
    print()
    print("Medians over seeds. pass: complete and every state verified. sent: the sender's own")
    print("time for the feed (2.8 s on schedule); more means the machine fell behind.")
    print("resent: messages the server sent again, as a share of the feed. both-lost: the")
    print("expected share of messages lost on both lines (loss squared).")
    print()
    print("| loss per line | both-lost | mode | pass | requests | resent | snapshots | skipped | p50 applied | p99 applied | time | sent |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|")
    for key in order:
        loss, mode = key
        rows = runs[key]
        passed = sum(1 for r in rows if r["complete"] == "1" and r["verify"] == "pass")
        applied = med(rows, "applied") or 1
        print(f"| {loss:.2%} | {loss * loss:.4%} | {mode} | {passed}/{len(rows)} | {med(rows, 'requests'):.0f} "
              f"| {med(rows, 'resent') / applied:.1%} | {med(rows, 'snapshots'):.0f} | {med(rows, 'skipped'):.0f} "
              f"| {fmt_us(med(rows, 'p50_us'))} | {fmt_us(med(rows, 'p99_us'))} | {med(rows, 'elapsed_s'):.2f} s "
              f"| {med(rows, 'sent_s'):.2f} s |")
    print()
    print("## Where it breaks")
    print()
    print("The whole sample fits in one 300,000-message recovery request, so the span policy can")
    print("always fall back to resending everything: completion alone is not where it breaks on")
    print("this sample (a full day would be another matter). Latency is. First loss rate (per line)")
    print("at which the median over seeds crosses each line:")
    print()
    print("| mode | a failed run | p50 applied > 1 ms | p99 applied > 100 ms | resent > 10% of the feed |")
    print("|---|---|---|---|---|")
    for mode in ("ticks", "snapshots"):
        keys = [k for k in order if k[1] == mode]

        def first(test):
            for k in keys:
                if test(runs[k]):
                    return f"{k[0]:.2%}"
            return "none"

        failed = first(lambda rows: any(r["complete"] != "1" or r["verify"] != "pass" for r in rows))
        p50 = first(lambda rows: med(rows, "p50_us") > 1_000)
        p99 = first(lambda rows: med(rows, "p99_us") > 100_000)
        resent = first(lambda rows: med(rows, "resent") > 0.1 * (med(rows, "applied") or 1))
        print(f"| {mode} | {failed} | {p50} | {p99} | {resent} |")


def fmt_us(us):
    if us >= 1e6:
        return f"{us / 1e6:.2f} s"
    return f"{us / 1000:.1f} ms" if us >= 1000 else f"{us:.1f} µs"


if __name__ == "__main__":
    main(sys.argv[1])
