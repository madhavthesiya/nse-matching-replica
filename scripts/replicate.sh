#!/usr/bin/env bash
# Regenerates every replication result in results/ from the data that
# scripts/fetch_data.sh downloaded:
#   results/oracle-mode-o.txt, auction-mode-a.txt, matching-mode-m.txt   (readable)
#   results/replication-<date>-<sha>.json                                (every difference classified)
#   results/python-check.txt     (tools/python_check against NSE and this run's golden files)
# The machine info (with git_dirty) is taken before anything is written, and the files are
# built in a temporary folder, so one result file cannot make the next look dirty.
set -euo pipefail
cd "$(dirname "$0")/.."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts/machine_info.sh >"$tmp/machine.json"
sha=$(git rev-parse --short=12 HEAD)
date=$(date -u +%Y-%m-%d)

for run in "O oracle-mode-o" "A auction-mode-a" "M matching-mode-m"; do
  read -r mode name <<<"$run"
  {
    echo "# replicate --mode $mode output (derived counts only; no raw NSE records)"
    echo "# Build: release preset. Data: NSE public CM sample (10 Apr 2024) + bhavcopy, sha256-verified by scripts/fetch_data.sh"
    echo "# Engine commit: $sha"
    echo "# Replay times are wall-clock on a shared laptop (WSL2), not benchmarks."
    echo
    echo "## Machine"
    cat "$tmp/machine.json"
    echo
    ./build/release/apps/replicate --mode "$mode" || true
  } >"$tmp/$name.txt"
done
./build/release/apps/replicate --report "$tmp/report" --machine "$tmp/machine.json" || true
{
  echo "# tools/python_check/check.py --all: an independent Python replication, compared with"
  echo "# NSE's trades and with the C++ golden files of the same run. Engine commit: $sha"
  echo
  python3 -I tools/python_check/check.py --all --golden "$tmp/report/golden" || true
} >"$tmp/python-check.txt"

cp "$tmp"/*.txt results/
cp "$tmp/report/replication.json" "results/replication-$date-$sha.json"
grep -h '"git_dirty"' "$tmp/machine.json"
echo "wrote results/{oracle-mode-o,auction-mode-a,matching-mode-m,python-check}.txt and results/replication-$date-$sha.json"
