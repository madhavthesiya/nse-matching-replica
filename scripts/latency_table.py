#!/usr/bin/env python3
"""Summarises scripts/latency_run.sh's CSV: one row per configuration, medians over repetitions."""
import csv
import statistics
import sys
from collections import defaultdict

AA = ("A recv busy", "A recv busy (A/A)")


def main(path):
    runs = defaultdict(list)
    order = []
    with open(path) as f:
        for row in csv.DictReader(f):
            key = (row["section"], row["pace"], row["config"])
            if key not in runs:
                order.append(key)
            runs[key].append(row)

    def med(rows, name):
        return statistics.median(float(r[name]) for r in rows)

    def ok(rows):
        return sum(1 for r in rows if r["complete"] == "1" and r["verify"] == "pass")

    def cores(rows):
        return statistics.median(float(r["cpu_s"]) / float(r["elapsed_s"]) if float(r["elapsed_s"]) > 0 else 0
                                 for r in rows)

    def per_datagram(rows):
        return statistics.median(float(r["calls"]) / float(r["datagrams"]) if float(r["datagrams"]) > 0 else 0
                                 for r in rows)

    def spread(rows, name):
        values = [float(r[name]) for r in rows]
        return f"{min(values):.1f}–{max(values):.1f}" if len(values) > 1 else "—"

    paces = [p for p in dict.fromkeys(k[1] for k in order if k[0] == "paced")]
    for pace in paces:
        keys = [k for k in order if k[0] == "paced" and k[1] == pace]
        print(f"## Paced: {pace}")
        print()
        print("Microseconds, medians over repetitions. applied: send -> applied to the book. first copy:")
        print("send -> the first copy read, from either line. p50 range: lowest and highest run median.")
        print("syscalls/dgram: read system calls per datagram, empty ones included. cores: process CPU")
        print("time over the run's active time. drops: kernel drops, all runs. late: the sender's worst")
        print("lateness against its schedule, median over runs: at a fixed rate, more than a few hundred")
        print("µs means the sender could not hold the rate; in realtime it is the opening burst (every")
        print("message of the pre-open book is due at once). Latency starts when a packet actually left.")
        print()
        print("| configuration | ok | p50 applied | p50 range | p99 applied | p99.9 applied | max applied "
              "| p50 first copy | p99 first copy | syscalls/dgram | cores | drops | recovered | late |")
        print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
        for key in keys:
            rows = runs[key]
            print(f"| {key[2]} | {ok(rows)}/{len(rows)} | {med(rows, 'p50_us'):.1f} | {spread(rows, 'p50_us')} "
                  f"| {med(rows, 'p99_us'):.1f} | {med(rows, 'p999_us'):.1f} | {med(rows, 'max_us'):.1f} "
                  f"| {med(rows, 'fc_p50_us'):.1f} | {med(rows, 'fc_p99_us'):.1f} | {per_datagram(rows):.2f} "
                  f"| {cores(rows):.2f} | {sum(int(r['kernel_drops']) for r in rows)} "
                  f"| {sum(int(r['recovered']) for r in rows)} | {med(rows, 'late_max_us'):.1f} |")
        a = runs.get(("paced", pace, AA[0]))
        b = runs.get(("paced", pace, AA[1]))
        if a and b:
            print()
            print("A/A pair (the same configuration twice per repetition): the noise floor.")
            for name, label in (("p50_us", "p50"), ("p99_us", "p99"), ("p999_us", "p99.9")):
                x, y = med(a, name), med(b, name)
                gap = abs(x - y)
                print(f"- {label}: {x:.1f} vs {y:.1f} µs, gap {gap:.1f} µs ({gap / max(x, y, 1e-9):.0%})")
        print()

    full = [k for k in order if k[0] == "full"]
    if full:
        print("## Full speed (pace max)")
        print()
        print("rcvbuf: bytes requested (the kernel grants double, capped at 2 × rmem_max). msgs/s: messages")
        print("applied ÷ the receiver's active time. sent/s: packets per line per second the sender managed.")
        print("Latency at full speed is queueing behind the burst, not a per-message cost.")
        print()
        print("| configuration | ok | msgs/s applied | sent/s per line | drops (median) | drops (max) | recovered "
              "| p50 applied | p99 applied | cores |")
        print("|---|---|---|---|---|---|---|---|---|---|")
        for key in full:
            rows = runs[key]
            rate = statistics.median(float(r["applied"]) / float(r["elapsed_s"]) if float(r["elapsed_s"]) > 0 else 0
                                     for r in rows)
            sent = statistics.median(float(r["applied"]) / float(r["sent_s"]) if float(r["sent_s"]) > 0 else 0
                                     for r in rows)
            print(f"| {key[2]} | {ok(rows)}/{len(rows)} | {rate:,.0f} | {sent:,.0f} | {med(rows, 'kernel_drops'):.0f} "
                  f"| {max(int(r['kernel_drops']) for r in rows)} | {med(rows, 'recovered'):.0f} "
                  f"| {med(rows, 'p50_us'):.1f} | {med(rows, 'p99_us'):.1f} | {cores(rows):.2f} |")
        print()

    failed = sum(len(rows) - ok(rows) for rows in runs.values())
    total = sum(len(rows) for rows in runs.values())
    print(f"Runs complete and verified message by message: {total - failed} of {total}.")


if __name__ == "__main__":
    main(sys.argv[1])
