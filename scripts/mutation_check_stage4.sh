#!/usr/bin/env bash
# Mutation check for Stage 4 (src/mtbt, src/feed): plant one deliberate bug at a time and
# confirm the [mtbt] and [feed] tests fail. A mutant that breaks a static_assert in the
# tests fails to build; that counts as caught. Needs a configured debug preset.
#
# Safety: the sources are copied before anything is planted and restored at exit, and the
# script refuses to start unless the unmodified code passes, so a file left mutated by an
# interrupted run can never be saved as the "original".
set -u
cd "$(dirname "$0")/.."
FILES="src/mtbt/codec.cpp src/mtbt/codec.hpp src/mtbt/master.cpp src/feed/book_builder.cpp src/feed/feed_builder.cpp"
C=src/mtbt/codec.cpp
H=src/mtbt/codec.hpp
M=src/mtbt/master.cpp
BB=src/feed/book_builder.cpp
FB=src/feed/feed_builder.cpp
TESTS="[mtbt],[feed]"

if ! cmake --build --preset debug --target unit_tests >/dev/null 2>&1 ||
   ! ./build/debug/tests/unit_tests "$TESTS" >/dev/null 2>&1; then
  echo "the unmodified code must build and pass first"; exit 1
fi
B=$(mktemp -d)
for f in $FILES; do mkdir -p "$B/$(dirname "$f")"; cp "$f" "$B/$f"; done
restore() { for f in $FILES; do cp "$B/$f" "$f"; done; }
# Restore, then rebuild so the build tree matches the real sources again.
trap 'restore; cmake --build --preset debug --target unit_tests >/dev/null 2>&1' EXIT

caught=0; total=0
run() {
  local name="$1" file="$2" from="$3" to="$4"
  restore; total=$((total+1))
  python3 - "$file" "$from" "$to" <<'PY'
import sys
path, old, new = sys.argv[1:4]
text = open(path).read()
if old not in text:
    sys.exit(3)
open(path, "w").write(text.replace(old, new, 1))
PY
  if [ $? -ne 0 ]; then echo "SKIP   $name (pattern not found)"; return; fi
  if ! cmake --build --preset debug --target unit_tests >"$B"/build.log 2>&1; then
    if grep -q "static assertion failed" "$B"/build.log; then
      caught=$((caught+1)); echo "CAUGHT $name (a static_assert in the tests)"
    else
      echo "BUILD  $name (the mutant does not compile: fix the mutant)"
    fi
    return
  fi
  if ./build/debug/tests/unit_tests "$TESTS" >"$B"/test.log 2>&1; then
    echo "MISSED $name"
  else
    caught=$((caught+1)); echo "CAUGHT $name ($(grep -c 'FAILED' "$B"/test.log) failures)"
  fi
}

run "big-endian writes"           $C 'bits >> (8 * i)'  'bits >> (8 * (sizeof(T) - 1 - i))'
run "sides swapped"               $C "side == Side::Buy ? 'B' : 'S'" "side == Side::Buy ? 'S' : 'B'"
run "price written over qty"      $C 'put(at + 22, o.price);' 'put(at + 26, o.price);'
run "buy and sell ids swapped"    $C 'get_order_id(at + 9, t.buy_id) && get_order_id(at + 17, t.sell_id)' 'get_order_id(at + 17, t.buy_id) && get_order_id(at + 9, t.sell_id)'
run "-0.0 accepted"               $C 'std::signbit(value) || ' ''
run "fractional id accepted"      $C 'value != std::floor(value)' 'false'
run "id 2^53+1 encoded"           $C 'if (id > kMaxExactOrderId) {' 'if (id > kMaxExactOrderId + 1) {'
run "data seq 0 accepted"         $C 'if (header.seq < 1) {' 'if (header.seq < 0) {'
run "heartbeat seq not checked"   $C 'if (header.seq != 0 || heartbeat.last_seq < 0) {' 'if (heartbeat.last_seq < 0) {'
run "longer packet accepted"      $C 'if (bytes.size() != size) {' 'if (bytes.size() < size) {'
run "msg_len not checked"         $C 'static_cast<std::size_t>(header.msg_len) != bytes.size()' 'false'
run "spread G unknown"            $C "c == 'G' || " ''
run "status letters swapped"      $C "response.success ? 'S' : 'E'" "response.success ? 'E' : 'S'"
run "snapshot size off by one"    $C 'if (header.size != expected) {' 'if (header.size != expected && header.size != expected + 1) {'
run "snapshot record M accepted"  $C 'if (type != static_cast<char>(MsgType::NewOrder)) {' "if (type != 'N' && type != 'M') {"
run "framing reads 1 byte"        $C 'if (bytes.size() < 2) {' 'if (bytes.size() < 1) {'
run "ns->jiffies floors"          $H '+ 1'"'"'953'"'"'124) / 1'"'"'953'"'"'125; // ceil' ') / 1'"'"'953'"'"'125;'
run "master: no trailing comma"   $M 'out += ",\n";' 'out += "\n";'
run "master: count not checked"   $M 'master.contracts.size() != static_cast<std::size_t>(expected)' 'false'
run "streams: last block bigger"  $M '1 + i * s / contracts' '1 + i * s / (contracts + 1)'
run "book: overfill keeps the order"     $BB 'if (e->order.qty <= m.qty) {' 'if (e->order.qty < m.qty) {'
run "book: unknown modify ignored"       $BB '    insert(image);
    ++(m.type' '    if (m.type == mtbt::MsgType::NewOrder) insert(image);
    ++(m.type'
run "book: unknown trade side crashes"   $BB '            ++counters_.trade_side_unknown; // e.g. a market order, never sent (FAQ 6)
            continue;' '            ++counters_.trade_side_unknown;
            break;'
run "book: zero id looked up"            $BB '        if (id == 0) {
            ++counters_.trade_side_zero;
            continue;
        }' ''
run "book: hash ignores side"            $BB '(o.side == Side::Sell ? 1U : 0U)' '0U'
run "book: hash ignores qty"             $BB '(u64(o.price) << 32) | u64(o.qty)' 'u64(o.price) << 32'
run "book: clear_stream clears 1 token"  $BB '        while (t.head != nullptr) {
            erase(t.head);
        }' '        if (t.head != nullptr) {
            erase(t.head);
        }'
run "book: list keeps newest first"      $BB '    e->prev = t.tail;
    e->next = nullptr;
    if (t.tail != nullptr) {
        t.tail->next = e;
    } else {
        t.head = e;
    }
    t.tail = e;' '    e->prev = nullptr;
    e->next = t.head;
    if (t.head != nullptr) {
        t.head->prev = e;
    } else {
        t.tail = e;
    }
    t.head = e;'
run "feed: no reconcile"                 $FB '                reconcile();' ''
run "feed: N sent after matching"        $FB '            book.add(c.order);
            break;' '            break;'
run "feed: trade sides swapped"          $FB 'm.buy_id = t.aggressor_side == Side::Buy ? t.aggressor_id : t.resting_id;' 'm.buy_id = t.aggressor_side == Side::Sell ? t.aggressor_id : t.resting_id;'
run "feed: IOC remainder not cancelled"  $FB '            emit_order(mtbt::MsgType::CancelOrder, *o);
        }
    }

private:' '        }
    }

private:'
run "feed: market orders published"      $FB '            if (c.order.type == OrderType::Market ||
                std::binary_search(in_.unpublished.begin(), in_.unpublished.end(), c.order.id)) {' '            if (c.order.type == OrderType::Market) {'
run "feed: iceberg shows its full size"  $FB 'to_i32(iceberg::shown(c.order.disclosed, c.order.qty), "quantity")' 'to_i32(c.order.qty, "quantity")'
run "feed: re-sync keeps stale orders"   $FB '                for (const BookOrder& o : held) {
                    emit_order(mtbt::MsgType::CancelOrder, o);' '                for (const BookOrder& o : held) {
                    (void)o; continue;'
run "feed: refill sent as N"             $FB 'emit_order(seen ? mtbt::MsgType::ModifyOrder : mtbt::MsgType::NewOrder, want);' 'emit_order(mtbt::MsgType::NewOrder, want);'
run "feed: one sequence for all streams" $FB 'const std::int32_t seq = ++feed_.last_seq[static_cast<std::size_t>(stream)];' 'const std::int32_t seq = static_cast<std::int32_t>(++feed_.messages); --feed_.messages; ++feed_.last_seq[static_cast<std::size_t>(stream)];'
run "feed: opening stamped at event 1"   $FB '            now_ = mtbt::jiffies_to_nanos(in_.open_time);' '            now_ = mtbt::jiffies_to_nanos(in_.event_times.empty() ? in_.open_time : in_.event_times[0]);'
echo "caught $caught of $total"
