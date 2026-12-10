#!/usr/bin/env bash
# Golden check: replays the sample and compares the derived results with the committed
# golden files in tests/golden/ (auction prices and fills, every 09:15 book, every Mode M
# trade list, as hashes). Any change to a result shows up as a diff.
#
#   scripts/golden_check.sh            exit 0 if identical, 1 if not
#   scripts/golden_check.sh --update   replace the golden files (only for an intended change)
#
# Needs the NSE data (scripts/fetch_data.sh), so it runs locally, not in CI.
set -euo pipefail
cd "$(dirname "$0")/.."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
./build/release/apps/replicate --report "$tmp" >/dev/null || true

if [[ "${1:-}" == "--update" ]]; then
  mkdir -p tests/golden
  cp "$tmp"/golden/*.csv tests/golden/
  echo "golden files updated: review the diff before committing"
  exit 0
fi
if diff -u tests/golden "$tmp/golden" --exclude=README.md; then
  echo "golden check: identical ($(cat tests/golden/*.csv | wc -l) lines)"
else
  echo "golden check: DIFFERENT (see the diff above)"
  exit 1
fi
