#!/usr/bin/env bash
# Mutation check for src/mtbt (Stage 4): plant one deliberate bug at a time and confirm
# the [mtbt] tests fail. A mutant that breaks a static_assert in the tests fails to build;
# that counts as caught (BUILD). Needs a configured debug preset. Restores the files at exit.
set -u
cd "$(dirname "$0")/.."
C=src/mtbt/codec.cpp
H=src/mtbt/codec.hpp
M=src/mtbt/master.cpp
B=$(mktemp -d)
cp $C "$B"/codec.cpp; cp $H "$B"/codec.hpp; cp $M "$B"/master.cpp
restore() { cp "$B"/codec.cpp $C; cp "$B"/codec.hpp $H; cp "$B"/master.cpp $M; }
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
  if ./build/debug/tests/unit_tests "[mtbt]" >"$B"/test.log 2>&1; then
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
echo "caught $caught of $total"
