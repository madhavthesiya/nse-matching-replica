#!/usr/bin/env bash
# Stage 4 UDP run: sends the sample's MTBT feed over loopback multicast (apps/mtbt_sender) to
# a receiver (apps/mtbt_receiver, Version A) and checks the receiver's book after every
# message against the feed file. Tick recovery over TCP (docs/recovery.md) is on in every
# scenario but 4, as it would be in production: the kernel may drop packets on a busy
# machine, on both lines at once, and the report says how much recovery was needed.
# Writes results/stage4-udp-run.txt.
#
# Needs the feed from scripts/encoder_check.sh in $FEED_DIR (default ~/scratch/feed).
# Scenarios:
#   1 lossless                       must complete, every state equal
#   2 line A faulty, line B clean    must complete: B repairs the losses on A
#   3 line A silent, line B clean    must complete from B (recovery only for kernel drops)
#   4 both lines lose 1%, no         must NOT complete: a message lost on both lines needs
#     recovery                       recovery; what was applied must still be right
#   5 both lines lose 1%, recovery   must complete: tick recovery fills every gap
#   6 heavy loss on both lines,      must complete: 5% drops, bursts of 16, duplicates and
#     recovery                       reordering on BOTH lines
#   7 full speed, recovery           reported only: on a busy laptop with the default
#                                    receive buffer, the kernel may drop packets
#   8 late join, snapshots           must complete AND load snapshots: the receiver starts
#                                    2 s after the sender, loads snapshots, recovers the
#                                    ticks since them, and checks every state after that
#   9 as 6, with snapshots           must complete: a stream that falls 2000 messages
#                                    behind asks for a snapshot instead of every tick
#  10 as 9, Version B                must complete: two threads (receiving on CPU 2,
#                                    applying on CPU 4) joined by the SPSC ring
#  11 full speed, Version B          reported only, like 7
# Snapshots are taken every 1 s of exchange time, not NSE's 30 s: the sample's feed spans
# only 12 s of exchange time (the pre-open book is stamped 09:15:00, then 12 s of trading),
# so at 30 s there would never be a snapshot. Before the first 1 s boundary (the first
# ~100K messages share one timestamp) a snapshot request is refused and tick recovery
# does the work.
# The machine info (with git_dirty) is taken before anything is written.
set -euo pipefail
cd "$(dirname "$0")/.."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null

feed_dir=${FEED_DIR:-$HOME/scratch/feed}
feed="$feed_dir/feed.mtbt"
master="$feed_dir/cm_contract_stream_info.csv"
if [[ ! -f $feed || ! -f $master ]]; then
  echo "no feed in $feed_dir: run scripts/encoder_check.sh first" >&2
  exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts/machine_info.sh >"$tmp/machine.json"
sha=$(git rev-parse --short=12 HEAD)
rx=./build/release/apps/mtbt_receiver
tx=./build/release/apps/mtbt_sender
failed=0
port=${RECOVERY_PORT:-33000}
rec_rx=(--recovery-port "$port")
rec_tx=(--recovery-port "$port" --serve-ms 1500 --snapshot-interval-ms 1000)
late_s=0 # when not 0, the sender starts first and the receiver joins this many seconds later

# run NAME EXPECT RECEIVER_ARGS -- SENDER_ARGS; EXPECT is pass, stuck or report.
run() {
  local name=$1 expect=$2
  shift 2
  local rx_args=() tx_args=()
  while [[ $1 != -- ]]; do rx_args+=("$1"); shift; done
  shift
  tx_args=("$@")
  local out="$tmp/rx.txt" status=0
  echo "### $name"
  echo "\$ mtbt_sender ${tx_args[*]}"
  if [[ $late_s == 0 ]]; then
    "$rx" --master "$master" --verify "$feed" "${rx_args[@]}" >"$out" 2>&1 &
    local pid=$!
    for _ in $(seq 100); do grep -q listening "$out" && break; sleep 0.05; done
    "$tx" --feed "$feed" "${tx_args[@]}"
    wait "$pid" || status=$?
  else
    "$tx" --feed "$feed" "${tx_args[@]}" >"$tmp/tx.txt" 2>&1 &
    local pid=$!
    sleep "$late_s"
    echo "(receiver started $late_s s after the sender)"
    "$rx" --master "$master" --verify "$feed" "${rx_args[@]}" >"$out" 2>&1 || status=$?
    wait "$pid"
    cat "$tmp/tx.txt"
  fi
  echo "\$ mtbt_receiver --verify feed.mtbt ${rx_args[*]}"
  cat "$out"
  local verdict
  case $expect in
    pass) [[ $status == 0 ]] && verdict=PASS || verdict=FAIL ;;
    stuck) [[ $status != 0 ]] && grep -q "STUCK" "$out" && grep -q " 0 mismatched" "$out" &&
             verdict="PASS (stuck as expected, nothing applied wrongly)" || verdict=FAIL ;;
    snapshots) [[ $status == 0 ]] && grep -Eq "missing, [1-9][0-9]* skipped by snapshots" "$out" &&
                 verdict="PASS (snapshots loaded)" || verdict=FAIL ;;
    report) verdict="REPORTED (exit $status; not a pass/fail check)" ;;
  esac
  [[ $verdict == FAIL ]] && failed=1
  echo "scenario: $verdict"
  echo
}

{
  echo "# Stage 4 UDP run: scripts/feed_run.sh (derived counts only; no raw NSE records)"
  echo "# Build: release preset. Feed: mtbt_encode output on NSE's 10 Apr 2024 CM sample."
  echo "# Commit: $sha"
  echo "# Loopback multicast on a shared laptop (WSL2). Latencies here are NOT a quiet-machine"
  echo "# measurement: they include scheduler noise. PR 4.8 does the controlled runs."
  echo
  echo "## Machine"
  cat "$tmp/machine.json"
  echo "net.core.rmem_max = $(cat /proc/sys/net/core/rmem_max)"
  echo
  run "1 lossless, 100k msgs/s" pass "${rec_rx[@]}" -- --pace rate:100000 "${rec_tx[@]}"
  run "2 line A faulty (5% drop, bursts of 16, 2% dup, 2% reorder), line B clean" pass "${rec_rx[@]}" -- \
    --pace rate:100000 --faults-a drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=7 "${rec_tx[@]}"
  run "3 line A silent, line B clean" pass "${rec_rx[@]}" -- --pace rate:100000 --faults-a drop=1 "${rec_tx[@]}"
  run "4 both lines lose 1% (independently), no recovery" stuck --idle-ms 1000 -- \
    --pace rate:100000 --faults-a drop=0.01,seed=1 --faults-b drop=0.01,seed=2
  run "5 both lines lose 1% (independently), tick recovery" pass "${rec_rx[@]}" -- \
    --pace rate:100000 --faults-a drop=0.01,seed=1 --faults-b drop=0.01,seed=2 "${rec_tx[@]}"
  run "6 both lines: 5% drop, bursts of 16, 2% dup, 2% reorder; tick recovery" pass "${rec_rx[@]}" -- \
    --pace rate:100000 --faults-a drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=7 \
    --faults-b drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=8 "${rec_tx[@]}"
  run "7 lossless, full speed, tick recovery" report "${rec_rx[@]}" -- --pace max "${rec_tx[@]}"
  late_s=2
  run "8 late join (2 s after the sender), snapshots" snapshots "${rec_rx[@]}" --snapshot-behind 2000 -- \
    --pace rate:100000 "${rec_tx[@]}"
  late_s=0
  run "9 as 6, with snapshots when 2000 messages behind" pass "${rec_rx[@]}" --snapshot-behind 2000 -- \
    --pace rate:100000 --faults-a drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=7 \
    --faults-b drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=8 "${rec_tx[@]}"
  run "10 as 9, Version B (receiving thread on CPU 2, applying on CPU 4)" pass "${rec_rx[@]}" \
    --snapshot-behind 2000 --pipeline --rx-cpu 2 --apply-cpu 4 -- \
    --pace rate:100000 --faults-a drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=7 \
    --faults-b drop=0.05,burst=0.002x16,dup=0.02,reorder=0.02x4,seed=8 "${rec_tx[@]}"
  run "11 lossless, full speed, Version B, tick recovery" report "${rec_rx[@]}" --pipeline --rx-cpu 2 --apply-cpu 4 -- \
    --pace max "${rec_tx[@]}"
  if [[ $failed == 0 ]]; then echo "ALL SCENARIOS PASS"; else echo "SOME SCENARIOS FAILED"; fi
} >"$tmp/stage4-udp-run.txt"
cp "$tmp/stage4-udp-run.txt" results/
grep -h '"git_dirty"' "$tmp/machine.json"
grep -E "^(### |scenario:|ALL|SOME)" results/stage4-udp-run.txt
exit "$failed"
