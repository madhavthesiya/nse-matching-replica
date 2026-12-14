#!/usr/bin/env bash
# Measures several commits (or build flags) against each other in one quiet session.
#
#   scripts/bench_compare.sh prepare ENTRY...          any machine state
#   scripts/bench_compare.sh run [--rounds K] ENTRY... quiet machine only
#
# ENTRY is REV or REV:PRESET, optionally followed by @fo. PRESET is a CMake configure
# preset of that revision (its CMakePresets.json); REV alone means the release preset
# (-O2). The same REV twice (REV and REV:release) is an A/A pair: the gap between them is
# the noise. @fo replays the F&O sample's engine log (2,288 contracts' books, empty at
# 09:15) instead of the cash market's; only revisions from Stage 5.5 on can record it.
# Compare ns/event only between entries of the same segment: the workloads differ.
#
# prepare: builds each entry in a git worktree per revision under $BENCH_DIR
#   (default ~/scratch/bench/revs), build/PRESET inside it, and records the
#   revision's engine log there. Slow but nothing is timed.
# run: K rounds (default 5). Each round runs every entry once (throughput, 20 passes),
#   in a rotated order, so a slow patch of the machine hits every entry, not just
#   one. Then a latency run per entry (5 runs x 20 passes).
#   Writes results/bench-compare-<date>-<first sha>..<last sha>.txt.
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

# Per entry: the revision, the preset, the segment, and a label (the sha, plus :PRESET
# and @fo if given).
shas=(); presets=(); segs=(); labels=()
for entry in "$@"; do
  seg=cm
  if [[ $entry == *@fo ]]; then seg=fo; entry=${entry%@fo}; fi
  rev=${entry%%:*}
  sha=$(git rev-parse --short=12 "$rev^{commit}")
  preset=release; label=$sha
  if [[ $entry == *:* ]]; then preset=${entry#*:}; label=$sha:$preset; fi
  [[ $seg == fo ]] && label=$label@fo
  shas+=("$sha"); presets+=("$preset"); segs+=("$seg"); labels+=("$label")
done
n=${#labels[@]}

bench() { echo "$dir/${shas[$1]}/build/${presets[$1]}/apps/replay_bench"; }
log() { if [[ ${segs[$1]} == fo ]]; then echo "$dir/${shas[$1]}-fo.log"; else echo "$dir/${shas[$1]}.log"; fi; }

case $cmd in
prepare)
  mkdir -p "$dir"
  for ((i = 0; i < n; i++)); do
    sha=${shas[$i]}; preset=${presets[$i]}
    echo "== ${labels[$i]} $(git log -1 --format=%s "$sha")"
    [[ -d $dir/$sha ]] || git worktree add --detach "$dir/$sha" "$sha" >/dev/null
    (cd "$dir/$sha" && cmake --preset "$preset" >/dev/null && cmake --build "build/$preset" -j --target replay_bench >/dev/null)
    if [[ ! -f $(log "$i") ]]; then
      seg_arg=(); [[ ${segs[$i]} == fo ]] && seg_arg=(--segment fo)
      "$(bench "$i")" "${seg_arg[@]}" --save-log "$(log "$i")" --mode throughput --passes 1 --runs 1 | grep -E "^check:"
    else
      "$(bench "$i")" --log "$(log "$i")" --mode throughput --passes 1 --runs 1 | grep -E "^check:"
    fi
  done
  echo "prepared $n entries in $dir; next, on a quiet machine:"
  echo "  scripts/bench_compare.sh run $*"
  ;;
run)
  for ((i = 0; i < n; i++)); do
    [[ -x $(bench "$i") && -f $(log "$i") ]] || { echo "${labels[$i]} is not prepared: run prepare first" >&2; exit 1; }
  done
  out="results/bench-compare-$(date -u +%Y-%m-%d)-${shas[0]}..${shas[-1]}.txt"
  raw=$(mktemp -d)
  trap 'rm -rf "$raw"' EXIT
  load_before=$(cut -d" " -f1-3 /proc/loadavg)
  for ((r = 0; r < rounds; r++)); do
    for ((k = 0; k < n; k++)); do
      i=$(((k + r) % n))
      printf "\rround %d/%d  %-30s" $((r + 1)) "$rounds" "${labels[$i]}" >&2
      taskset -c "$cpu" "$(bench "$i")" --log "$(log "$i")" --mode throughput --passes 20 --runs 1 >"$raw/$i.t$r"
    done
  done
  for ((i = 0; i < n; i++)); do
    printf "\rlatency %-30s     " "${labels[$i]}" >&2
    taskset -c "$cpu" "$(bench "$i")" --log "$(log "$i")" --mode latency --runs 5 --passes 20 >"$raw/$i.lat"
  done
  echo >&2

  median() { sort -g | awk '{a[NR]=$1} END {print (NR%2 ? a[(NR+1)/2] : (a[NR/2]+a[NR/2+1])/2)}'; }
  {
    echo "# bench_compare: engine-only replay of the 09:15:00-09:15:12 burst, $n entries, $rounds rounds"
    echo "# Build: one git worktree per revision; REV = release preset (-O2 -g), REV:PRESET = that"
    echo "# CMake preset of the revision (see its CMakePresets.json). Entries ending in @fo replay the"
    echo "# F&O sample (2,288 books, empty at 09:15), the others the cash market (607 books from the"
    echo "# auction): compare ns/event only within a segment."
    echo
    echo "## Machine"
    scripts/machine_info.sh | grep -v -E "git_sha|git_dirty"
    echo
    echo "## Conditions"
    echo "- pinned with taskset -c $cpu (a WSL2 virtual CPU; Hyper-V may still move it between P and E cores)"
    echo "- load average before: $load_before; after: $(cut -d" " -f1-3 /proc/loadavg)"
    echo "- throughput: each round runs every entry once (20 passes) in a rotated order;"
    echo "  ns/event = median, over the rounds, of the median pass in each round"
    echo "- latency: 5 runs x 20 passes per entry, after the rounds; warm = every pass but the first"
    echo "- allocs c/w: heap allocations in the first pass / the worst later pass (older revisions:"
    echo "  one number, the worst pass)"
    echo
    echo "## Summary"
    printf "%-29s %9s %17s %11s %7s %7s %7s %9s  %s\n" entry "ns/event" "round range" "allocs c/w" p50 p99 p99.9 "cold p99" subject
    for ((i = 0; i < n; i++)); do
      if grep -h "^check:" "$raw/$i".* | grep -qv PASS; then echo "${labels[$i]}: CHECK FAILED"; fi
      vals=$(awk '/median pass, [0-9]+ runs/ {print $NF}' "$raw/$i".t*)
      med=$(echo "$vals" | median)
      lo=$(echo "$vals" | sort -g | head -1); hi=$(echo "$vals" | sort -g | tail -1)
      allocs=$(awk '/heap allocations in a pass/ {print $6}' "$raw/$i.t0")
      split=$(awk '/first pass \/ worst later pass/ {print $7 "/" $9}' "$raw/$i.t0")
      [[ -n $split ]] && allocs=$split # first pass / worst warm pass
      warm=$(awk '/warm:/ {w=1} w && /all events/ {print $4, $6, $7; exit}' "$raw/$i.lat")
      cold=$(awk '/cold:/ {c=1} c && /all events/ {print $6; exit}' "$raw/$i.lat")
      # shellcheck disable=SC2086 # $warm is three columns
      printf "%-29s %9s %17s %11s %7s %7s %7s %9s  %s\n" "${labels[$i]}" "$med" "$lo .. $hi" "$allocs" $warm "$cold" \
        "$(git log -1 --format=%s "${shas[$i]}" | cut -c1-50)"
    done
    for ((i = 0; i < n; i++)); do
      echo; echo "## ${labels[$i]}: $(git log -1 --format=%s "${shas[$i]}")"
      echo "round medians (ns/event): $(awk '/median pass, [0-9]+ runs/ {printf "%s ", $NF}' "$raw/$i".t*)"
      echo; sed -n '/^check:/,$p' "$raw/$i.lat"
    done
  } >"$raw/out"
  mv "$raw/out" "$out"
  sed -n '/^## Summary/,/^$/p' "$out"
  echo "wrote $out"
  ;;
*) usage ;;
esac
