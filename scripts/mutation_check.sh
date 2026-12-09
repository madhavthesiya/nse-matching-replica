#!/usr/bin/env bash
# Mutation check: plant one deliberate bug at a time in the order book (order_book.cpp
# / .hpp) or the NSE replay rules (oracle.cpp, matching_replay.cpp), and confirm the
# test suite fails for each. Restores the originals at the end.
set -u
cd "$(dirname "$0")/.."   # repo root; needs a configured release preset
SRC=src/matching/order_book.cpp
HDR=src/matching/order_book.hpp
ORACLE=src/replay/oracle.cpp
MODE_M=src/replay/matching_replay.cpp
cp "$SRC" /tmp/ob.cpp.bak
cp "$HDR" /tmp/ob.hpp.bak
cp "$ORACLE" /tmp/oracle.cpp.bak
cp "$MODE_M" /tmp/mode_m.cpp.bak
restore() {
  cp /tmp/ob.cpp.bak "$SRC"; cp /tmp/ob.hpp.bak "$HDR"
  cp /tmp/oracle.cpp.bak "$ORACLE"; cp /tmp/mode_m.cpp.bak "$MODE_M"
}
trap restore EXIT

run_mutant() {
  local name="$1" file="$2" from="$3" to="$4"
  restore
  if ! grep -qF -- "$from" "$file"; then echo "SKIP  $name (pattern not found)"; return; fi
  python3 - "$file" "$from" "$to" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(path).read()
assert text.count(old) >= 1
open(path, "w").write(text.replace(old, new, 1))
PY
  if ! cmake --build --preset release --target unit_tests >/tmp/mut-build.log 2>&1; then
    echo "BUILD $name (did not compile)"; return
  fi
  local out
  out=$(./build/release/tests/unit_tests 2>&1 | tail -3 | tr '\n' ' ')
  if echo "$out" | grep -q "All tests passed"; then
    echo "MISSED $name"
  else
    local failed
    failed=$(./build/release/tests/unit_tests --list-tests >/dev/null 2>&1; ./build/release/tests/unit_tests 2>&1 | grep -c "FAILED:" )
    echo "CAUGHT $name  ($failed failing assertions)"
  fi
}

run_mutant "bids sorted lowest-first"            "$HDR" "LevelMap bids_{PriceOrder{true}};" "LevelMap bids_{PriceOrder{false}};"
run_mutant "trade at the aggressor's price"      "$SRC" "Trade{in.id, resting->id, in.side, level_price, fill}" "Trade{in.id, resting->id, in.side, in.is_market ? level_price : in.limit, fill}"
run_mutant "equal price doesn't cross"           "$SRC" "limit >= resting_price : limit <= resting_price" "limit > resting_price : limit < resting_price"
run_mutant "increase keeps priority"             "$SRC" "if (new_price == o.price && new_qty <= o.qty) {" "if (new_price == o.price) {"
run_mutant "level total not updated on fill"     "$SRC" "            level.total_qty -= fill;" "            // level.total_qty -= fill;"
run_mutant "modified order never re-matches"     "$SRC" "    listener_.on_modified(id, new_price, new_qty, false);
    match(in);" "    listener_.on_modified(id, new_price, new_qty, false);"
run_mutant "new orders join the front of queue"  "$SRC" "    o.prev = level.tail;
    o.next = nullptr;" "    o.prev = nullptr; o.next = level.head; if (level.head) level.head->prev = &o; else level.tail = &o; level.head = &o; ++level.count; level.total_qty += o.qty; return;"
run_mutant "empty level left after cancel"       "$SRC" "        levels(o.side).erase(level_it);" "        (void)level_it;"
run_mutant "IOC remainder rests"                 "$SRC" "        case OrderType::Ioc:
            listener_.on_cancelled(o.id, in.qty, CancelReason::IocRemainder);
            break;" "        case OrderType::Ioc:
            rest(o.id, o.side, o.price, in.qty, 0, in.qty);
            break;"
run_mutant "duplicate IDs accepted"              "$SRC" "    if (index_.contains(o.id)) {" "    if (false) {"
# Disclosed quantity (docs/rules/disclosed-quantity.md)
run_mutant "iceberg shows everything"            "$SRC" "const Qty available = level.count == 1 ? resting->qty : resting->shown;" "const Qty available = resting->qty;"
run_mutant "iceberg alone still stops at slice"  "$SRC" "const Qty available = level.count == 1 ? resting->qty : resting->shown;" "const Qty available = resting->shown;"
run_mutant "used-up slice keeps its place"       "$SRC" "                unlink(*resting);
                link_back(*resting);" "                (void)0;"
run_mutant "extra fill carries into next slice"  "$SRC" "resting->shown = iceberg::shown(resting->disclosed, resting->qty);" "resting->shown = iceberg::shown(std::max<Qty>(1, resting->disclosed - (fill - resting->shown)), resting->qty);"
run_mutant "fills on the way in use no slice"    "$SRC" "in.slice = iceberg::slice_after_fill(in.disclosed, in.slice, fill);" "(void)fill;"
run_mutant "modify always starts a full slice"   "$SRC" "const bool keeps_slice = o.shown < o.qty && new_is_iceberg && new_disclosed == o.disclosed;" "const bool keeps_slice = false;"

# Market price protection (docs/rules/market-price-protection.md)
run_mutant "band ignores the minimum value"      "$MODE_M" "std::max(ltp * (100 + pct) / 100, ltp + min)" "ltp * (100 + pct) / 100"
run_mutant "band is 4%, not 3%"                  "$MODE_M" "std::max(ltp * (100 + pct) / 100, ltp + min)" "ltp * (100 + pct + 1) / 100"
run_mutant "Mode M: market remainder never rests" "$MODE_M" "if (qty <= 0 || counter_left) {" "if (qty <= 0 || counter_left || qty > 0) {"
run_mutant "oracle: market remainder never rests" "$ORACLE" "} else if ((e.market || e.price == 0) && !counter_orders_left(me)) {" "} else if (false) {"
# Stop-loss modify, self-trade prevention (docs/rules/self-trade-prevention.md)
run_mutant "SL modified to plain stays parked"   "$MODE_M" "if (!e.stop_loss) {" "if (false) {"
run_mutant "inferred self-trade left unclassified" "$MODE_M" "c = MismatchClass::SelfTradeIncoming;" "c = MismatchClass::Other;"
run_mutant "every stopped IOC is resting-side"   "$ORACLE" "!left.empty() && all_cancelled_soon" "!left.empty() && (all_cancelled_soon || !left.empty())"
restore
cmake --build --preset release --target unit_tests >/dev/null 2>&1
cmp /tmp/ob.cpp.bak "$SRC" && cmp /tmp/ob.hpp.bak "$HDR" && cmp /tmp/oracle.cpp.bak "$ORACLE" &&
  cmp /tmp/mode_m.cpp.bak "$MODE_M" && echo "originals restored"
