#!/usr/bin/env bash
# Measures several commits against each other in one quiet session (Stage 3).
#
#   scripts/bench_compare.sh prepare REV...          any machine state
#   scripts/bench_compare.sh run [--rounds K] REV... quiet machine only
#
# prepare: builds each REV (release preset) in its own git worktree under
#   $BENCH_DIR (default ~/scratch/bench/revs) and records its engine log there.
#   Slow (a build and one Mode M run per REV) but nothing is timed.
# run: K rounds (default 5). Each round runs every REV once (throughput, 20 passes),
#   in a rotated order, so a slow patch of the machine hits every REV, not just one.
#   Then one latency run per REV. Writes results/bench-compare-<date>-<first>..<last>.txt.
#
# Before "run": laptop on the charger, Windows power mode "Best performance", every
# other app closed. Run from a plain Ubuntu terminal. BENCH_CPU=N pins (default 2).
# Every REV must contain the Stage 3 replay_bench (--log, --mode).
set -euo pipefail
cd "$(dirname "$0")/.."
dir=${BENCH_DIR:-$HOME/scratch/bench/revs}
cpu=${BENCH_CPU:-2}

usage() { sed -n "4,5p" "$0" | sed "s/^# *//" >&2; exit 2; }
[[ $# -ge 1 ]] || usage
cmd=$1; shift
rounds=5
if [[ ${1:-} == --rounds ]]; then rounds=$2; shift 2; fi
[[ $# -ge 1 ]] || usage

shas=()
for rev in "$@"; do shas+=("$(git rev-parse --short=12 "$rev^{commit}")"); done

bench() { echo "$dir/$1/build/release/apps/replay_bench"; }

case $cmd in
prepare)
  mkdir -p "$dir"
  for sha in "${shas[@]}"; do
    echo "== $sha $(git log -1 --format=%s "$sha")"
    [[ -d $dir/$sha ]] || git worktree add --detach "$dir/$sha" "$sha" >/dev/null
    (cd "$dir/$sha" && cmake --preset release >/dev/null && cmake --build --preset release -j --target replay_bench >/dev/null)
    if [[ ! -f $dir/$sha.log ]]; then
      "$(bench "$sha")" --save-log "$dir/$sha.log" --mode throughput --passes 1 --runs 1 | grep -E "^check:"
    fi
  done
  echo "prepared ${#shas[@]} revisions in $dir; next, on a quiet machine:"
  echo "  scripts/bench_compare.sh run $*"
  ;;
run)
  for sha in "${shas[@]}"; do
    [[ -x $(bench "$sha") && -f $dir/$sha.log ]] || { echo "$sha is not prepared: run prepare first" >&2; exit 1; }
  done
  out="results/bench-compare-$(date -u +%Y-%m-%d)-${shas[0]}..${shas[-1]}.txt"
  raw=$(mktemp -d)
  trap "rm -rf $raw" EXIT
  load_before=$(cut -d" " -f1-3 /proc/loadavg)
  n=${#shas[@]}
  for ((r = 0; r < rounds; r++)); do
    for ((k = 0; k < n; k++)); do
      sha=${shas[$(((k + r) % n))]}
      printf "\rround %d/%d  %s " $((r + 1)) "$rounds" "$sha" >&2
      taskset -c "$cpu" "$(bench "$sha")" --log "$dir/$sha.log" --mode throughput --passes 20 --runs 1 >"$raw/$sha.t$r"
    done
  done
  for sha in "${shas[@]}"; do
    printf "\rlatency %s       " "$sha" >&2
    taskset -c "$cpu" "$(bench "$sha")" --log "$dir/$sha.log" --mode latency --runs 5 --passes 20 >"$raw/$sha.lat"
  done
  echo >&2

  median() { sort -g | awk "{a[NR]=\$1} END {print (NR%2 ? a[(NR+1)/2] : (a[NR/2]+a[NR/2+1])/2)}"; }
  {
    echo "# bench_compare: engine-only replay of the 09:15:00-09:15:12 burst, $n revisions, $rounds rounds"
    echo "# Build: release preset (-O2, no -march=native, no LTO), one git worktree per revision."
    echo
    echo "## Machine"
    scripts/machine_info.sh | grep -v -E "git_sha|git_dirty"
    echo
    echo "## Conditions"
    echo "- pinned with taskset -c $cpu (a WSL2 virtual CPU; Hyper-V may still move it between P and E cores)"
    echo "- load average before: $load_before; after: $(cut -d" " -f1-3 /proc/loadavg)"
    echo "- throughput: each round runs every revision once (20 passes) in a rotated order;"
    echo "  ns/event = median, over the rounds, of the median pass in each round"
    echo "- latency: 5 runs x 20 passes per revision, after the rounds; warm = every pass but the first"
    echo "- allocs c/w: heap allocations in the first pass / the worst later pass (older revisions:"
    echo "  one number, the worst pass)"
    echo
    echo "## Summary"
    printf "%-12s %9s %17s %11s %7s %7s %7s %9s  %s\n" revision "ns/event" "round range" "allocs c/w" p50 p99 p99.9 "cold p99" subject
    for sha in "${shas[@]}"; do
      if grep -h "^check:" "$raw/$sha".* | grep -qv PASS; then echo "$sha: CHECK FAILED" ; fi
      vals=$(awk "/median pass, [0-9]+ runs/ {print \$NF}" "$raw/$sha".t*)
      med=$(echo "$vals" | median)
      lo=$(echo "$vals" | sort -g | head -1); hi=$(echo "$vals" | sort -g | tail -1)
      allocs=$(awk "/heap allocations in a pass/ {print \$6}" "$raw/$sha.t0")
      split=$(awk "/first pass \\/ worst later pass/ {print \$7 \"/\" \$9}" "$raw/$sha.t0")
      [[ -n $split ]] && allocs=$split # first pass / worst warm pass
      warm=$(awk "/warm:/ {w=1} w && /all events/ {print \$4, \$6, \$7; exit}" "$raw/$sha.lat")
      cold=$(awk "/cold:/ {c=1} c && /all events/ {print \$6; exit}" "$raw/$sha.lat")
      printf "%-12s %9s %17s %11s %7s %7s %7s %9s  %s\n" "$sha" "$med" "$lo .. $hi" "$allocs" $warm "$cold" "$(git log -1 --format=%s "$sha" | cut -c1-50)"
    done
    for sha in "${shas[@]}"; do
      echo; echo "## $sha: $(git log -1 --format=%s "$sha")"
      echo "round medians (ns/event): $(awk "/median pass, [0-9]+ runs/ {printf \"%s \", \$NF}" "$raw/$sha".t*)"
      echo; sed -n "/^check:/,\$p" "$raw/$sha.lat"
    done
  } >"$raw/out"
  mv "$raw/out" "$out"
  sed -n "/^## Summary/,/^\$/p" "$out"
  echo "wrote $out"
  ;;
*) usage ;;
esac
