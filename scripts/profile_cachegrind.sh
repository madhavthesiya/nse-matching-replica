#!/usr/bin/env bash
# Simulated cache and branch profile of one engine pass (Stage 3), per order event.
#
#   scripts/profile_cachegrind.sh [REV]
#
# REV must be prepared by scripts/bench_compare.sh prepare REV (default HEAD).
# Cachegrind simulates the CPU (instruction count, L1/last-level cache, branch
# predictor), so the counts barely depend on what else the machine is doing: no quiet
# machine needed. WSL2 has no hardware counters, so this is the only cache view we have.
# The simulated caches are not the real CPU's caches: compare revisions, not absolutes.
# Writes results/cachegrind-<date>-<sha>.txt.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=${BENCH_DIR:-$HOME/scratch/bench/revs}
sha=$(git rev-parse --short=12 "${1:-HEAD}^{commit}")
bench="$dir/$sha/build/release/apps/replay_bench"
[[ -x $bench && -f $dir/$sha.log ]] || { echo "run scripts/bench_compare.sh prepare $sha first" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
valgrind --tool=cachegrind --instr-at-start=no --cache-sim=yes --branch-sim=yes \
  --cachegrind-out-file="$tmp/cg.out" "$bench" --log "$dir/$sha.log" --mode cachegrind \
  >"$tmp/stdout" 2>"$tmp/stderr"
events=$(sed -n 's/^cachegrind: .* of \([0-9]*\) order events.*/\1/p' "$tmp/stdout")

# valgrind's summary lines look like "==123== D1  misses:   1,234,567  (...)".
total() { grep -m1 -E "== $1:" "$tmp/stderr" | cut -d: -f2 | awk '{gsub(/,/, "", $1); print $1}'; }
row() { awk -v n="$1" -v t="$(total "$2")" -v e="$events" 'BEGIN {printf "%-24s %14s  %9.1f\n", n, t, t / e}'; }
annotate() { cg_annotate --show=Ir,D1mr,D1mw,DLmr,Bcm --sort=Ir "$tmp/cg.out" 2>/dev/null; }

out="results/cachegrind-$(date -u +%Y-%m-%d)-$sha.txt"
{
  echo "# cachegrind: one engine pass of the 09:15:00-09:15:12 burst, $events order events"
  echo "# replay_bench says: $(grep '^cachegrind:' "$tmp/stdout")"
  echo "# Revision $sha: $(git log -1 --format=%s "$sha")"
  echo "# Simulated by $(valgrind --version) (not hardware counters; WSL2 has none)."
  echo
  printf "%-24s %14s  %9s\n" "" total "per event"
  row "instructions" "I +refs"
  row "data reads + writes" "D +refs"
  row "L1 data misses" "D1 +misses"
  row "last-level data misses" "LLd misses"
  row "branches" "Branches"
  row "branch mispredicts" "Mispredicts"
  echo
  echo "## By file and by function (cg_annotate; columns Ir, D1mr, D1mw, DLmr, Bcm)"
  annotate | sed -n '/-- File:function summary/,/-- Annotated source/p' | sed -n "1,80p" | sed "s|$dir/$sha/||"
  echo
  echo "## Machine (the compiler version changes the instruction counts)"
  scripts/machine_info.sh | grep -v -E "git_sha|git_dirty"
} >"$out"
cat "$out"
echo "wrote $out"
