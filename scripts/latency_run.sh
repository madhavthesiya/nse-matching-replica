#!/usr/bin/env bash
# Stage 4 latency harness (PR 4.8): one-way latency of the MTBT feed over loopback multicast.
# Measured per message, from the sender taking the packet off its schedule (just before
# sendto on line A) to (1) the receiver's read returning the first copy, from either line,
# and (2) the message applied to the receiver's book. Both ends read CLOCK_MONOTONIC on one
# host (src/net/send_times.hpp). It compares:
#   Version A (one thread) and Version B (receiving thread -> SPSC ring -> applying thread)
#   recv and recvmmsg (batches of 32)
#   busy-polling and blocking in epoll_wait
#   pinned threads and floating ones
# at two loads: a steady 25K msgs/s, and the sample's own timing (realtime:1: the opening
# burst of ~130K orders all stamped 09:15:00, then 12 s of trading). Then full speed, with
# the kernel's default receive buffer and a 32 MB one, for kernel drops and throughput.
# Why 25K: every sendto to loopback multicast also runs the receive side of the kernel's
# path (a softirq on the sender's CPU), for both lines, so the pinned sender's own ceiling is
# low. The committed smoke run (results/stage4-latency-smoke-*) measures it: the full-speed
# "sent/s per line" column, and the "late" column at rate:100000. A 100K schedule runs the
# sender close to that ceiling, and its lateness would shape the tail; 25K leaves headroom.
# The table's "late" column shows whether the sender kept to its schedule. (In realtime,
# "late" is the opening burst itself.)
#
# Method, as in Stage 3 (scripts/bench_compare.sh): REPS repetitions; each runs every
# configuration once, in an order rotated by one each repetition, so a slow patch of the
# machine hits all of them. "A recv busy" runs twice per repetition under two names (an A/A
# pair): the gap between the two is the noise, and smaller differences are not results.
# The lines are lossless. Tick recovery is on, so a packet the kernel drops on both lines
# is recovered (and counted in the table) instead of failing the run. Every run is checked
# message by message against the feed file (--verify).
#
# CPUs (this machine's WSL2 view: CPUs 2k and 2k+1 share a core): the sender on TX_CPU (6);
# Version A on RX_CPU (2); Version B receives on RX_CPU and applies on APPLY_CPU (4).
# The sender's own lateness is reported: the send time is when the packet actually left, so
# a sender running behind schedule would hide queueing (coordinated omission) on its side.
#
# Needs a QUIET machine, and for the 32 MB rows: sudo sysctl -w net.core.rmem_max=33554432
# (without it those rows are skipped, and the file says so).
# Writes results/stage4-latency-<date>-<sha>.csv and .txt (table: scripts/latency_table.py),
# or to OUT_DIR. Needs the feed from scripts/encoder_check.sh. A quick check on a busy
# machine (the file is then named and labelled a smoke run):
#   SMOKE=1 REPS=1 PACES=rate:25000 FULL_SPEED=0 OUT_DIR=~/scratch/res scripts/latency_run.sh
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
reps=${REPS:-3}
paces=${PACES:-"rate:25000 realtime:1"}
full_speed=${FULL_SPEED:-1}
tx_cpu=${TX_CPU:-6}
rx_cpu=${RX_CPU:-2}
apply_cpu=${APPLY_CPU:-4}
port=${RECOVERY_PORT:-33200}
big=33554432
rmem_max=$(cat /proc/sys/net/core/rmem_max)

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts/machine_info.sh >"$tmp/machine.json"
sha=$(git rev-parse --short=12 HEAD)
date=$(date -u +%Y-%m-%d)
smoke=${SMOKE:-0} # 1: a check that the harness works, on a busy machine; named and labelled so
name="stage4-latency-$date-$sha"
if [[ $smoke == 1 ]]; then name="stage4-latency-smoke-$date-$sha"; fi
rx=./build/release/apps/mtbt_receiver
tx=./build/release/apps/mtbt_sender

pin_a=(--apply-cpu "$rx_cpu")
pin_b=(--pipeline --rx-cpu "$rx_cpu" --apply-cpu "$apply_cpu")
# name|receiver arguments
configs=(
  "A recv busy|${pin_a[*]}"
  "A recv busy (A/A)|${pin_a[*]}"
  "A recvmmsg busy|--read recvmmsg ${pin_a[*]}"
  "A recv block|--wait block ${pin_a[*]}"
  "A recvmmsg block|--read recvmmsg --wait block ${pin_a[*]}"
  "B recv busy|${pin_b[*]}"
  "B recvmmsg busy|--read recvmmsg ${pin_b[*]}"
  "B recv block|--wait block ${pin_b[*]}"
  "B recvmmsg block|--read recvmmsg --wait block ${pin_b[*]}"
  "A recv busy floating|"
  "B recv busy floating|--pipeline"
)
full_configs=("A recv busy|${pin_a[*]}" "A recvmmsg busy|--read recvmmsg ${pin_a[*]}" "B recv busy|${pin_b[*]}")
buffers=(212992)
if ((rmem_max >= big)); then buffers+=("$big"); fi

columns="section,pace,config,rep,complete,verify,applied,kernel_drops,recovered,p50_us,p99_us,p999_us,max_us"
columns+=",fc_p50_us,fc_p99_us,fc_p999_us,fc_max_us,calls,empty,datagrams,waits,timeouts,cpu_s,elapsed_s"
columns+=",ring_full,rcvbuf,sent_s,late_max_us,late_mean_us"
csv="$tmp/$name.csv"
echo "$columns" >"$csv"

# key=value from the receiver's "summary:" and "perf:" lines
kv() { sed -n "s/^\(summary\|perf\):.* $1=\([^ ]*\).*/\2/p" "$tmp/rx.txt" | head -1; }

# run SECTION PACE CONFIG REP RECEIVER_ARGS...
run() {
  local section=$1 pace=$2 config=$3 rep=$4
  shift 4
  # shellcheck disable=SC2068 # the arguments are words on purpose
  "$rx" --master "$master" --verify "$feed" --recovery-port "$port" --max-run-s 120 $@ >"$tmp/rx.txt" 2>&1 &
  local pid=$!
  for _ in $(seq 200); do grep -q listening "$tmp/rx.txt" && break; sleep 0.05; done
  taskset -c "$tx_cpu" "$tx" --feed "$feed" --pace "$pace" --recovery-port "$port" --serve-ms 500 >"$tmp/tx.txt" 2>&1
  wait "$pid" || true
  if ! grep -q "^summary:" "$tmp/rx.txt"; then
    echo "no summary from the receiver ($section, $pace, $config, rep $rep):" >&2
    cat "$tmp/rx.txt" >&2
    exit 1
  fi
  local sent_s late_max late_mean
  sent_s=$(sed -n 's/^  sent in \([0-9.]*\) s.*/\1/p' "$tmp/tx.txt")
  late_max=$(sed -n 's/.*latest send \([0-9.]*\) us behind.*/\1/p' "$tmp/tx.txt")
  late_mean=$(sed -n 's/.*behind schedule, mean \([0-9.]*\) us.*/\1/p' "$tmp/tx.txt")
  local row="$section,$pace,$config,$rep"
  for k in complete verify applied kernel_drops recovered p50_us p99_us p999_us max_us fc_p50_us fc_p99_us \
           fc_p999_us fc_max_us calls empty datagrams waits timeouts cpu_s elapsed_s ring_full rcvbuf; do
    row+=",$(kv "$k")"
  done
  row+=",${sent_s:-0},${late_max:-0},${late_mean:-0}"
  echo "$row" >>"$csv"
  echo "$section $pace [$config] rep $rep: p50 $(kv p50_us) p99 $(kv p99_us) us, complete $(kv complete)," \
       "verify $(kv verify), drops $(kv kernel_drops)" >&2
}

# run_rotated SECTION PACE REP CONFIG...: every config once, starting at REP (mod count)
run_rotated() {
  local section=$1 pace=$2 rep=$3
  shift 3
  local list=("$@") n=$#
  for ((i = 0; i < n; i++)); do
    local entry=${list[$(((i + rep) % n))]}
    run "$section" "$pace" "${entry%%|*}" "$rep" ${entry#*|}
  done
}

for ((rep = 1; rep <= reps; rep++)); do
  for pace in $paces; do
    run_rotated paced "$pace" "$rep" "${configs[@]}"
  done
  if [[ $full_speed == 1 ]]; then
    for buffer in "${buffers[@]}"; do
      entries=()
      for c in "${full_configs[@]}"; do entries+=("${c%%|*} rcvbuf=$buffer|--rcvbuf $buffer ${c#*|}"); done
      run_rotated full max "$rep" "${entries[@]}"
    done
  fi
done

{
  echo "# Stage 4 latency harness: scripts/latency_run.sh (derived timings only; no raw NSE records)"
  echo "# Commit: $sha. Feed: mtbt_encode output on NSE's 10 Apr 2024 CM sample (281,825 messages,"
  echo "# 4 streams, lines A and B, B 200 us behind). Release build. Loopback multicast, WSL2."
  echo "# Repetitions: $reps, configurations rotated. CPUs: sender $tx_cpu, Version A $rx_cpu,"
  echo "# Version B receiving $rx_cpu / applying $apply_cpu (\"floating\": receiver not pinned)."
  echo "# net.core.rmem_max = $rmem_max"
  if ((rmem_max < big)); then
    echo "# rmem_max < $big: the 32 MB full-speed rows were skipped."
  fi
  if [[ $smoke == 1 ]]; then
    echo "# A SMOKE RUN on the shared laptop (SMOKE=1): NOT a quiet-machine measurement."
  else
    echo "# Quiet session: every other application closed, laptop on the charger."
  fi
  echo
  echo "## Machine"
  cat "$tmp/machine.json"
  echo
  python3 scripts/latency_table.py "$csv"
} >"$tmp/$name.txt"
cp "$csv" "$tmp/$name.txt" "${OUT_DIR:-results}/"
grep -h '"git_dirty"' "$tmp/machine.json"
sed -n '/^## Paced/,$p' "${OUT_DIR:-results}/$name.txt"
