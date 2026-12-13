#!/usr/bin/env bash
# Stage 4 loss sweep: how much loss can the feed handler take, and what does recovery cost?
# Sends the sample's MTBT feed over loopback multicast at 100K msgs/s while BOTH lines lose
# packets independently at each rate below (plus 1% duplicates and 1% reordering on each),
# with tick recovery only ("ticks") and with snapshots as well ("snapshots": a stream that
# falls 2,000 messages behind loads a snapshot). Several seeds per point.
#
# Snapshots are taken every 1 s of exchange time: the sample spans only 12 s of it, so
# NSE's 30 s would mean no snapshot at all (docs/recovery.md). The sweep stops if the server
# took none, so the "snapshots" mode cannot quietly turn into "ticks".
#
# A run passes if the receiver completes and verifies every state. The recovery server keeps
# serving SERVE_MS after the feed's last packet; a receiver still missing messages then goes
# idle and fails. (A first version cut every receiver off at a fixed time from its start:
# on a loaded laptop the sender itself ran late, and runs failed on the clock, not on
# recovery. MAX_RUN_S is now only a safety net.) sent_s, the sender's own send time, shows
# how far the machine kept up with the 100K msgs/s schedule.
#
# Writes results/stage4-loss-sweep.csv (one row per run) and results/stage4-loss-sweep.txt
# (medians per point, scripts/loss_table.py). Needs the feed from scripts/encoder_check.sh.
#   LOSSES="0 0.01" SEEDS="1" scripts/loss_sweep.sh   # a quick subset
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
losses=${LOSSES:-"0 0.0001 0.001 0.01 0.05 0.1 0.2 0.3 0.5"}
seeds=${SEEDS:-"1 2 3"}
port=${RECOVERY_PORT:-33100}
serve_ms=${SERVE_MS:-3000}
rate=100000
behind=2000

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts/machine_info.sh >"$tmp/machine.json"
sha=$(git rev-parse --short=12 HEAD)
rx=./build/release/apps/mtbt_receiver
tx=./build/release/apps/mtbt_sender
budget=${MAX_RUN_S:-60} # a safety net only: a stuck receiver goes idle long before this

columns="loss,mode,seed,complete,verify,applied,requests,refused,failed,recovered,snapshots,stale,skipped,kernel_drops,p50_us,p99_us,p999_us,max_us,elapsed_s,resent,sent_s"
csv="$tmp/stage4-loss-sweep.csv"
echo "$columns" >"$csv"
for loss in $losses; do
  for mode in ticks snapshots; do
    for seed in $seeds; do
      faults="drop=$loss,dup=0.01,reorder=0.01x4"
      extra=()
      [[ $mode == snapshots ]] && extra=(--snapshot-behind "$behind")
      "$rx" --master "$master" --verify "$feed" --recovery-port "$port" --max-run-s "$budget" "${extra[@]}" \
        >"$tmp/rx.txt" 2>&1 &
      pid=$!
      for _ in $(seq 100); do grep -q listening "$tmp/rx.txt" && break; sleep 0.05; done
      "$tx" --feed "$feed" --pace "rate:$rate" --recovery-port "$port" --serve-ms "$serve_ms" --snapshot-interval-ms 1000 \
        --faults-a "$faults,seed=$seed" --faults-b "$faults,seed=$((seed + 100))" >"$tmp/tx.txt" 2>&1
      wait "$pid" || true
      summary=$(sed -n 's/^summary: //p' "$tmp/rx.txt")
      if [[ -z $summary ]]; then
        echo "no summary from the receiver (loss $loss, $mode, seed $seed):" >&2
        cat "$tmp/rx.txt" >&2
        exit 1
      fi
      if ! grep -Eq "snapshots: [1-9][0-9]* taken" "$tmp/tx.txt"; then
        echo "the recovery server took no snapshots (loss $loss, $mode, seed $seed):" >&2
        cat "$tmp/tx.txt" >&2
        exit 1
      fi
      resent=$(sed -n 's/.* \([0-9]*\) messages resent.*/\1/p' "$tmp/tx.txt")
      sent_s=$(sed -n 's/^  sent in \([0-9.]*\) s.*/\1/p' "$tmp/tx.txt")
      values=$(echo "$summary" | tr ' ' '\n' | cut -d= -f2 | paste -sd,)
      echo "$loss,$mode,$seed,$values,${resent:-0},${sent_s:-0}" >>"$csv"
      echo "loss $loss $mode seed $seed: $summary resent=${resent:-0} sent_s=${sent_s:-0}" >&2
    done
  done
done

{
  echo "# Stage 4 loss sweep: scripts/loss_sweep.sh (derived counts only; no raw NSE records)"
  echo "# Commit: $sha. Feed: mtbt_encode output on NSE's 10 Apr 2024 CM sample, $rate msgs/s."
  echo "# Both lines lose packets independently at the given rate, plus 1% duplicates and 1%"
  echo "# reordering (depth 4) on each. Recovery server serves $serve_ms ms past the feed's end."
  echo "# Seeds: $seeds. Loopback on a shared laptop (WSL2): latencies include scheduler noise."
  echo
  echo "## Machine"
  cat "$tmp/machine.json"
  echo
  python3 scripts/loss_table.py "$csv"
} >"$tmp/stage4-loss-sweep.txt"
cp "$csv" "$tmp/stage4-loss-sweep.txt" results/
grep -h '"git_dirty"' "$tmp/machine.json"
sed -n '/^## Results/,$p' results/stage4-loss-sweep.txt
