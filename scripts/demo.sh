#!/usr/bin/env bash
# The headline results in one command. Builds the release preset, then replays NSE's sample:
#   1. the opening auction (Mode A) against NSE's auction trades and the bhavcopy open,
#   2. continuous trading on the cash market (Mode M), trade by trade against NSE's,
#   3. the same on the F&O sample, multi-leg orders included,
#   4. a short differential fuzz of the engine against its reference model.
# It prints the summary lines only and writes nothing; scripts/replicate.sh writes the full
# result files. Needs the data from scripts/fetch_data.sh ($NSE_DATA_DIR, else ~/data/nse).
set -euo pipefail
cd "$(dirname "$0")/.."
data=${NSE_DATA_DIR:-$HOME/data/nse}
if [ ! -f "$data/raw/cm/CM segment/CASH_Orders_DDMMYYYY.txt" ] ||
   [ ! -f "$data/raw/fo/FAO/FAO_Orders_DDMMYYYY_XX.txt" ]; then
  echo "No NSE data in $data: run ./scripts/fetch_data.sh first (it downloads NSE's free sample)."
  exit 1
fi
start=$SECONDS
echo "Building (release preset)..."
cmake --preset release >/dev/null
cmake --build --preset release -j >/dev/null
bin=./build/release/apps

# show TITLE PATTERN COMMAND...: run, print the lines matching PATTERN, fail if the run fails.
show() {
  local title="$1" pattern="$2"; shift 2
  local out
  echo
  echo "== $title"
  out=$("$@") || { echo "$out"; echo "FAILED: $*"; exit 1; }
  # Summary lines only: not section headers (==) or the example lines (fields split by " | ").
  grep -E "$pattern" <<<"$out" | grep -vE '^==| \| ' | sed -E 's/^ {2}//'
}

show "Opening auction, 09:00-09:08 pre-open (cash market)" \
  "NSE auctions|same price as NSE|bhavcopy open|orders NSE filled|same filled quantity|identical fill list|^S3:" \
  "$bin/replicate" --data-dir "$data" --mode A
show "Continuous trading, 09:15:00-09:15:12 (cash market)" \
  "NSE trades in the window|matched before|matched with re-sync|never diverged|identical \(fills|incoming cancelled|unexplained|oracle S2" \
  "$bin/replicate" --data-dir "$data" --mode M
show "Futures and options, 09:15:00-09:15:12.5 (2- and 3-leg orders included)" \
  "NSE trades in the window|matched before|never diverged|identical \(fills|unexplained|oracle S2" \
  "$bin/replicate" --data-dir "$data" --segment fo --mode M
show "Engine against its reference model (random commands)" \
  "ALL OK|differ" \
  "$bin/diff_fuzz" --seeds 2 --commands 500000

echo
echo "Done in $((SECONDS - start)) s. Full results: ./scripts/replicate.sh (writes results/)."
