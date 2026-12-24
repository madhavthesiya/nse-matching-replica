#!/usr/bin/env bash
# Mutation check: plant one deliberate bug at a time in the order book
# (order_book_impl.hpp, price_levels.hpp, multi_leg.hpp) or the NSE replay rules (oracle.cpp,
# oracle.hpp, matching_replay.cpp), and confirm the test suite fails for each. Restores the
# originals at the end. Needs a configured release preset.
#
# Every mutant must be CAUGHT. A mutant whose pattern is no longer in the source
# (SKIP), that does not compile (BUILD) or that the tests miss (MISSED) makes the
# script exit 1: a stale pattern must fail loudly, not shrink the check silently.
# ONLY=pattern runs just the mutants whose name contains it. LIMIT=seconds sets
# the test timeout (default 60).
#
# Mutants run against the release preset. One needs the debug preset (run_mutant_debug,
# configured here if it is selected): only NSE_INVARIANTS builds wipe a released slot.
set -u
cd "$(dirname "$0")/.."   # repo root
IMPL=src/matching/order_book_impl.hpp
LEVELS=src/matching/price_levels.hpp
MULTI=src/matching/multi_leg.hpp
ORACLE=src/replay/oracle.cpp
ORACLE_H=src/replay/oracle.hpp
MODE_M=src/replay/matching_replay.cpp
FILES="$IMPL $LEVELS $MULTI $ORACLE $ORACLE_H $MODE_M"
LIMIT=${LIMIT:-60}

if ! cmake --build --preset release --target unit_tests >/dev/null 2>&1; then
  echo "the unmodified code must build first"; exit 1
fi
start=$SECONDS
if ! ./build/release/tests/unit_tests >/dev/null 2>&1; then
  echo "the unmodified tests must pass first"; exit 1
fi
# A timeout counts as caught, so the unmodified tests must finish well inside
# LIMIT, or a slow machine would mark every mutant caught.
took=$((SECONDS - start))
if [ $((took * 3)) -gt "$LIMIT" ]; then
  echo "the unmodified tests took $took s: set LIMIT to at least $((took * 3))"; exit 1
fi
B=$(mktemp -d)
for f in $FILES; do mkdir -p "$B/$(dirname "$f")"; cp "$f" "$B/$f"; done
# Copy back only a file that differs: copying them all bumps their times, and
# every mutant would then rebuild the code of every file.
restore() { for f in $FILES; do cmp -s "$B/$f" "$f" || cp "$B/$f" "$f"; done; }
# Restore, then rebuild so the build tree matches the real sources again.
debug_used=0
finish() {
  restore
  cmake --build --preset release --target unit_tests >/dev/null 2>&1
  [ $debug_used = 0 ] || cmake --build --preset debug --target unit_tests >/dev/null 2>&1
  rm -rf "$B"
}
trap finish EXIT

caught=0; total=0
run_mutant() { run_in release "" "$@"; }
# Runs only the given tests, to keep the debug build's share of the run short.
run_mutant_debug() {
  local tests="$1"; shift
  case "$1" in *"${ONLY:-}"*) ;; *) return ;; esac
  restore; debug_used=1
  if ! cmake --preset debug >/dev/null 2>&1 ||
     ! cmake --build --preset debug --target unit_tests >/dev/null 2>&1 ||
     ! timeout "$LIMIT" ./build/debug/tests/unit_tests "$tests" >/dev/null 2>&1; then
    echo "the unmodified code must pass $tests in the debug preset first"; exit 1
  fi
  run_in debug "$tests" "$@"
}
run_in() {
  local preset="$1" tests="$2" name="$3" file="$4" from="$5" to="$6"
  case "$name" in *"${ONLY:-}"*) ;; *) return ;; esac
  restore; total=$((total+1))
  python3 - "$file" "$from" "$to" <<'PY'
import sys
path, old, new = sys.argv[1:4]
text = open(path).read()
if old not in text:
    sys.exit(3)
open(path, "w").write(text.replace(old, new, 1))
PY
  if [ $? -ne 0 ]; then echo "SKIP   $name (pattern not found: update the mutant)"; return; fi
  if ! cmake --build --preset "$preset" --target unit_tests >"$B"/build.log 2>&1; then
    echo "BUILD  $name (the mutant does not compile: fix the mutant)"; return
  fi
  # A mutant can make the tests loop forever ("duplicate IDs accepted" ran for
  # 43 minutes without ending): a timeout counts as caught. The unmodified tests
  # take about 10 s, so 60 s leaves room on a busy machine.
  timeout "$LIMIT" "./build/$preset/tests/unit_tests" ${tests:+"$tests"} >"$B"/test.log 2>&1
  local rc=$?
  if [ $rc -eq 0 ]; then
    echo "MISSED $name"
  elif [ $rc -eq 124 ]; then
    caught=$((caught+1)); echo "CAUGHT $name (the tests hung: timed out after $LIMIT s)"
  else
    caught=$((caught+1)); echo "CAUGHT $name ($(grep -c 'FAILED:' "$B"/test.log) failing assertions)"
  fi
}

# Order book (src/matching/order_book_impl.hpp, price_levels.hpp)
run_mutant "bids sorted lowest-first"            "$LEVELS" "return side_ == Side::Buy ? static_cast<std::int64_t>(price) : -static_cast<std::int64_t>(price);" "return -static_cast<std::int64_t>(price);"
run_mutant "trade at the aggressor's price"      "$IMPL" "Trade{in.id, resting->id, in.side, level_price, fill}" "Trade{in.id, resting->id, in.side, in.is_market ? level_price : in.limit, fill}"
run_mutant "equal price doesn't cross"           "$IMPL" "limit >= resting_price : limit <= resting_price" "limit > resting_price : limit < resting_price"
run_mutant "increase keeps priority"             "$IMPL" "if (new_price == o.level->price && new_qty <= o.qty) {" "if (new_price == o.level->price) {"
run_mutant "level total not updated on fill"     "$IMPL" "            level.total_qty -= fill;" "            // level.total_qty -= fill;"
run_mutant "modified order never re-matches"     "$IMPL" "    listener_.on_modified(id, new_price, new_qty, false);
    match(in);" "    listener_.on_modified(id, new_price, new_qty, false);"
run_mutant "new orders join the front of queue"  "$IMPL" "    o.prev = level.tail;
    o.next = nullptr;" "    o.prev = nullptr; o.next = level.head; if (level.head) level.head->prev = &o; else level.tail = &o; level.head = &o; ++level.count; level.total_qty += o.qty; return;"
run_mutant "empty level left after cancel"       "$IMPL" "        levels(o.level->side).erase(*o.level);" "        (void)0;"
run_mutant "IOC remainder rests"                 "$IMPL" "        case OrderType::Ioc:
            listener_.on_cancelled(o.id, in.qty, CancelReason::IocRemainder);
            break;" "        case OrderType::Ioc:
            rest(o.id, o.side, o.price, in.qty, 0, in.qty);
            break;"
run_mutant "duplicate IDs accepted"              "$IMPL" "    if (index_.contains(o.id)) {" "    if (false) {"
# Disclosed quantity (docs/rules/disclosed-quantity.md)
run_mutant "iceberg shows everything"            "$IMPL" "const Qty available = level.count == 1 ? resting->qty : resting->shown;" "const Qty available = resting->qty;"
run_mutant "iceberg alone still stops at slice"  "$IMPL" "const Qty available = level.count == 1 ? resting->qty : resting->shown;" "const Qty available = resting->shown;"
run_mutant "used-up slice keeps its place"       "$IMPL" "                unlink(*resting);
                link_back(*resting);" "                (void)0;"
run_mutant "extra fill carries into next slice"  "$IMPL" "resting->shown = iceberg::shown(resting->disclosed, resting->qty);" "resting->shown = iceberg::shown(std::max<Qty>(1, resting->disclosed - (fill - resting->shown)), resting->qty);"
run_mutant "fills on the way in use no slice"    "$IMPL" "in.slice = iceberg::slice_after_fill(in.disclosed, in.slice, fill);" "(void)fill;"
run_mutant "modify always starts a full slice"   "$IMPL" "const bool keeps_slice = o.shown < o.qty && new_is_iceberg && new_disclosed == o.disclosed;" "const bool keeps_slice = false;"

# Market price protection (docs/rules/market-price-protection.md)
run_mutant "band ignores the minimum value"      "$MODE_M" "std::max(ltp * (100 + pct) / 100, ltp + min)" "ltp * (100 + pct) / 100"
run_mutant "band is 4%, not 3%"                  "$MODE_M" "std::max(ltp * (100 + pct) / 100, ltp + min)" "ltp * (100 + pct + 1) / 100"
run_mutant "Mode M: market remainder never rests" "$MODE_M" "if (qty <= 0 || counter_left) {" "if (qty <= 0 || counter_left || qty > 0) {"
run_mutant "oracle: market remainder never rests" "$ORACLE" "} else if ((e.market || e.price == 0) && !counter_orders_left(me)) {" "} else if (false) {"
# Stop-loss modify, self-trade prevention (docs/rules/self-trade-prevention.md)
run_mutant "SL modified to plain stays parked"   "$MODE_M" "if (!e.stop_loss) {" "if (false) {"
run_mutant "inferred self-trade left unclassified" "$MODE_M" "c = MismatchClass::SelfTradeIncoming;" "c = MismatchClass::Other;"
run_mutant "every stopped IOC is resting-side"   "$ORACLE" "!left.empty() && all_cancelled_soon" "!left.empty() && (all_cancelled_soon || !left.empty())"
# F&O in Mode O (docs/data-format.md)
run_mutant "F&O: an order is its number alone"   "$ORACLE_H" "    friend bool operator==(const OrderKey&, const OrderKey&) = default;
};

struct OrderKeyHash {
    std::size_t operator()(const OrderKey& k) const noexcept {
        return std::hash<std::uint64_t>{}(k.id * 0x9E3779B97F4A7C15ULL ^ k.symbol);" "    friend bool operator==(const OrderKey& a, const OrderKey& b) { return a.id == b.id; }
};

struct OrderKeyHash {
    std::size_t operator()(const OrderKey& k) const noexcept {
        return std::hash<std::uint64_t>{}(k.id);"
run_mutant "F&O: spread legs enter the books"    "$ORACLE" "if (e.combination == Combination::Spread) {" "if (false) {"
run_mutant "F&O: disclosed field is an iceberg"  "$ORACLE" "const Qty disclosed = fo_ ? 0 : e.disclosed;" "const Qty disclosed = e.disclosed;"
run_mutant "F&O: stopped legs counted as IOCs"   "$ORACLE" "if (!left.empty() && leg) {" "if (!left.empty() && leg && false) {"
# F&O in Mode M: the NSE adapter (src/replay/matching_replay.hpp)
run_mutant "F&O M: disclosed field is an iceberg" "$MODE_M" "Qty disclosed(const OrderEvent& e) const { return fo_ ? 0 : e.disclosed; }" "Qty disclosed(const OrderEvent& e) const { return e.disclosed; }"
run_mutant "F&O M: spread legs sent to the engine" "$MODE_M" "if (spread_.contains(key)) {" "if (false) {"
run_mutant "F&O M: self-trade walk on legs"      "$MODE_M" "if (!rules_.self_trade_prevention || current_leg_) {" "if (!rules_.self_trade_prevention) {"
run_mutant "F&O M: stopped leg left unclassified" "$MODE_M" "c = MismatchClass::MultiLeg;" "c = MismatchClass::Other;"
run_mutant "F&O M: CM band applied to F&O"       "$MODE_M" "const bool band = rules_.market_protection_pct > 0 && (!fo_ || rules_.market_protection_fo);" "const bool band = rules_.market_protection_pct > 0;"
# Multi-leg orders (docs/rules/multi-leg-orders.md): engine, oracle check, Mode M adapter
run_mutant "add_leg trades past its share"       "$IMPL" "const Qty to_fill = std::clamp<Qty>(max_fill, 0, o.qty);" "const Qty to_fill = std::clamp<Qty>(o.qty, 0, std::max<Qty>(max_fill, o.qty));"
run_mutant "fillable sees the best level only"   "$IMPL" "for (std::size_t i = 0; i < book.size() && total < o.qty; ++i) {" "for (std::size_t i = 0; i < 1 && i < book.size() && total < o.qty; ++i) {"
run_mutant "multi-leg legs fill on their own"    "$MULTI" "leg.book->add_leg(o, done * unit);" "leg.book->add_leg(o, o.qty + 0 * done * unit);"
run_mutant "multi-leg is all-or-none"            "$MULTI" "can = std::min(can, leg.book->fillable(o) / (o.qty / units));" "can = leg.book->fillable(o) < o.qty ? 0 : can;"
run_mutant "multi-leg ignores the leg ratio"     "$MULTI" "can = std::min(can, leg.book->fillable(o) / (o.qty / units));" "can = std::min(can, leg.book->fillable(o) / (legs[0].order.qty / units));"
run_mutant "two legs in one book allowed"        "$MULTI" "if (legs[j].book == leg.book) {" "if (false) {"
run_mutant "oracle: multi-leg units in shares"   "$ORACLE" "const Qty units = lot > 0 && g % lot == 0 ? g / lot : 0;" "const Qty units = g;"
run_mutant "F&O M: multi-leg units in shares"    "$MODE_M" "const Qty units = lot > 0 && g % lot == 0 ? g / lot : 0;" "const Qty units = g;"
run_mutant "F&O M: legs sent as lone IOCs"       "$MODE_M" "} else if (current_leg_ && rules_.multi_leg) {" "} else if (false) {"
# F&O report (Stage 5.5): the end-of-window books behind tests/golden/fo-book-end.csv
run_mutant "F&O: end books never hashed"         "$ORACLE" "hash_each_book(r_.book_hash_at_end_by_instrument, r_.resting_at_end_by_instrument);" "/* end books not hashed */"

# Use after release: the slot keeps its old contents, so only builds that wipe it can tell.
run_mutant_debug "[book]" "trade reported after its order is released" "$IMPL" \
"            // Report the trade before anything can free the resting order.
            listener_.on_trade(Trade{in.id, resting->id, in.side, level_price, fill});
            in.qty -= fill;
            if (in.disclosed > 0) {
                in.slice = iceberg::slice_after_fill(in.disclosed, in.slice, fill);
            }
            resting->qty -= fill;
            level.total_qty -= fill;
            if (resting->qty == 0) {
                unlink(*resting);
                index_.erase(resting->id);
                pool_.release(resting);" \
"            in.qty -= fill;
            if (in.disclosed > 0) {
                in.slice = iceberg::slice_after_fill(in.disclosed, in.slice, fill);
            }
            resting->qty -= fill;
            level.total_qty -= fill;
            if (resting->qty != 0) {
                listener_.on_trade(Trade{in.id, resting->id, in.side, level_price, fill});
            }
            if (resting->qty == 0) {
                unlink(*resting);
                index_.erase(resting->id);
                pool_.release(resting);
                listener_.on_trade(Trade{in.id, resting->id, in.side, level_price, fill});"

restore
ok=1
for f in $FILES; do cmp -s "$B/$f" "$f" || ok=0; done
if [ $ok = 1 ]; then echo "originals restored"; else echo "ORIGINALS NOT RESTORED: check git diff"; fi
echo "caught $caught of $total"
[ "$caught" -eq "$total" ] && [ $ok = 1 ]
