#!/usr/bin/env bash
# Speed baseline (plan section 10.5): the engine's own work on the 09:15:00-09:15:12 burst,
# replayed from Mode M's engine log (apps/replay_bench). Writes
# results/bench-<date>-<sha>.txt with the machine info and the conditions.
#
# Before running: laptop on the charger, Windows power mode "Best performance", every
# other app closed (browser, IDE, chat). Run from a plain terminal.
#
#   scripts/bench_baseline.sh            (pins to CPU 2; BENCH_CPU=N to choose another)
set -euo pipefail
cd "$(dirname "$0")/.."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null

cpu=${BENCH_CPU:-2}
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
sha=$(git rev-parse --short=12 HEAD)
out="results/bench-$(date -u +%Y-%m-%d)-$sha.txt"
{
  echo "# replay_bench: engine-only replay of the 09:15:00-09:15:12 burst (speed baseline, plan 10.5)"
  echo "# Engine commit: $sha. Build: release preset (-O2, no -march=native, no LTO)."
  echo
  echo "## Machine"
  scripts/machine_info.sh
  echo
  echo "## Conditions"
  echo "- pinned with taskset -c $cpu. This is a WSL2 virtual CPU: Hyper-V may still move it between"
  echo "  the host's performance and efficiency cores, which WSL cannot see."
  echo "- load average before the run: $(cut -d' ' -f1-3 /proc/loadavg)"
  echo "- wall-clock timing (std::chrono::steady_clock) per pass; no per-event timer (Stage 3 adds one)"
  echo
  taskset -c "$cpu" ./build/release/apps/replay_bench --passes 20 --runs 5
} >"$tmp"
mv "$tmp" "$out"
trap - EXIT
cat "$out" | tail -9
echo "wrote $out"
