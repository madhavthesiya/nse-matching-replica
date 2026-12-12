#!/usr/bin/env bash
# Stage 4 encoder check: encodes the engine's run on NSE's sample as an MTBT feed and checks
# the feed from its bytes alone (apps/mtbt_encode). Writes results/stage4-encoder-check.txt.
# The feed itself goes to $FEED_DIR (default ~/scratch/feed), never into the repository:
# it is derived from NSE's records.
# The machine info (with git_dirty) is taken before anything is written.
set -euo pipefail
cd "$(dirname "$0")/.."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts/machine_info.sh >"$tmp/machine.json"
sha=$(git rev-parse --short=12 HEAD)
feed_dir=${FEED_DIR:-$HOME/scratch/feed}
status=0
{
  echo "# apps/mtbt_encode output (derived counts and hashes only; no raw NSE records)"
  echo "# Build: release preset. Data: NSE public CM sample (10 Apr 2024) + bhavcopy, sha256-verified by scripts/fetch_data.sh"
  echo "# Engine commit: $sha"
  echo "# Times are wall-clock on a shared laptop (WSL2), not benchmarks."
  echo
  echo "## Machine"
  cat "$tmp/machine.json"
  echo
  ./build/release/apps/mtbt_encode --out "$feed_dir" || status=$?
} >"$tmp/stage4-encoder-check.txt"
cp "$tmp/stage4-encoder-check.txt" results/
grep -h '"git_dirty"' "$tmp/machine.json"
tail -3 results/stage4-encoder-check.txt
exit "$status"
