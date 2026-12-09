#!/usr/bin/env bash
# Downloads NSE's public sample files and the matching bhavcopy, verifies their
# sha256, extracts them, and checks every record's length.
#
# Raw NSE data is never committed to this repo. This script is how anyone
# (including CI-free reproduction) gets the exact same bytes.
#
# Environment:
#   NSE_DATA_DIR    where data goes            (default: ~/data/nse)
#   NSE_LOCAL_COPY  folder holding already-downloaded zips to use instead of
#                   the network, e.g. /mnt/c/Users/<you>/Documents/Quant-Project/nse-samples
set -euo pipefail

DATA_DIR="${NSE_DATA_DIR:-$HOME/data/nse}"
LOCAL_COPY="${NSE_LOCAL_COPY:-}"
UA="Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36"
REFERER="https://www.nseindia.in/static/market-data/eod-historical-data-subscription"

# name | url | sha256
FILES=(
  "Sample_CMsegment.zip|https://nsearchives.nseindia.com/web/sites/default/files/inline-files/Sample_CMsegment.zip|0469792bafa2320814edc526cfb2af50e7144d80c294a535666376b0d647bdb4"
  "Sample_FOsegment.zip|https://nsearchives.nseindia.com/web/sites/default/files/inline-files/Sample_FOsegment.zip|9d3eb704a03935b8a3c831c62a161a6070228dd17cce4f7320f400ab63062f85"
  "cm10APR2024bhav.csv.zip|https://nsearchives.nseindia.com/content/historical/EQUITIES/2024/APR/cm10APR2024bhav.csv.zip|689b130b2bffd5020462f64e403cda89c0c0fa84f5b0d9bfa85a0adf3ad49a16"
)

mkdir -p "$DATA_DIR/zips" "$DATA_DIR/raw"

sha_ok() { [[ -f "$1" ]] && [[ "$(sha256sum "$1" | cut -d' ' -f1)" == "$2" ]]; }

for entry in "${FILES[@]}"; do
  IFS='|' read -r name url sha <<< "$entry"
  dest="$DATA_DIR/zips/$name"
  if sha_ok "$dest" "$sha"; then
    echo "ok       $name (already present, checksum verified)"
    continue
  fi
  if [[ -n "$LOCAL_COPY" && -f "$LOCAL_COPY/$name" ]]; then
    cp "$LOCAL_COPY/$name" "$dest.part"
    src="local copy"
  else
    curl --fail --silent --show-error --location --retry 3 --max-time 300 \
         -A "$UA" -e "$REFERER" -o "$dest.part" "$url"
    src="download"
  fi
  if ! sha_ok "$dest.part" "$sha"; then
    echo "FAILED   $name: checksum mismatch after $src (got $(sha256sum "$dest.part" | cut -d' ' -f1))" >&2
    rm -f "$dest.part"
    exit 1
  fi
  mv "$dest.part" "$dest"
  echo "ok       $name ($src, checksum verified)"
done

# Extract with Python's standard library, so no 'unzip' package is needed.
extract() {  # zip, target dir
  rm -rf "$2"; mkdir -p "$2"
  python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$1" "$2"
}
extract "$DATA_DIR/zips/Sample_CMsegment.zip"     "$DATA_DIR/raw/cm"
extract "$DATA_DIR/zips/Sample_FOsegment.zip"     "$DATA_DIR/raw/fo"
extract "$DATA_DIR/zips/cm10APR2024bhav.csv.zip"  "$DATA_DIR/raw/bhavcopy"

# Every record must have the length layout v1.11 says it has.
check_len() {  # file, expected length
  awk -v want="$2" -v f="$1" '
    { if (length($0) != want) bad++ }
    END {
      if (bad) { printf "FAILED   %s: %d of %d records are not %d bytes\n", f, bad, NR, want; exit 1 }
      printf "ok       %-28s %7d records x %d bytes\n", f, NR, want
    }' "$1"
}
cd "$DATA_DIR/raw"
check_len "cm/CM segment/CASH_Orders_DDMMYYYY.txt" 87
check_len "cm/CM segment/CASH_Trades_DDMMYYYY.txt" 100
check_len "fo/FAO/FAO_Orders_DDMMYYYY_XX.txt"      112
check_len "fo/FAO/FAO_Trades_DDMMYYYY_XX.txt"      124

echo
echo "Data ready in $DATA_DIR/raw"
