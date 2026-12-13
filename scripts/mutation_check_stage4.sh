#!/usr/bin/env bash
# Mutation check for Stage 4 (src/mtbt, src/feed, src/net): plant one deliberate bug at a time
# and confirm the [mtbt], [feed] and [net] tests fail. A mutant that breaks a static_assert in the
# tests fails to build; that counts as caught. Needs a configured debug preset.
#
# Safety: the sources are copied before anything is planted and restored at exit, and the
# script refuses to start unless the unmodified code passes, so a file left mutated by an
# interrupted run can never be saved as the "original".
set -u
cd "$(dirname "$0")/.."
FILES="src/mtbt/codec.cpp src/mtbt/codec.hpp src/mtbt/master.cpp src/feed/book_builder.cpp src/feed/feed_builder.cpp
       src/net/sequencer.cpp src/net/sequencer.hpp src/net/faults.cpp src/net/pacer.cpp src/net/feed_file.cpp
       src/net/send_times.cpp src/net/receiver.cpp src/net/verify.cpp src/net/recovery_server.cpp
       src/net/recovery_client.cpp src/net/snapshot_store.cpp src/net/spsc_ring.hpp
       src/net/socket_reader.hpp src/net/socket_reader.cpp"
C=src/mtbt/codec.cpp
H=src/mtbt/codec.hpp
M=src/mtbt/master.cpp
BB=src/feed/book_builder.cpp
FB=src/feed/feed_builder.cpp
SQ=src/net/sequencer.cpp
SQH=src/net/sequencer.hpp
FA=src/net/faults.cpp
PA=src/net/pacer.cpp
FF=src/net/feed_file.cpp
ST=src/net/send_times.cpp
RX=src/net/receiver.cpp
VF=src/net/verify.cpp
RS=src/net/recovery_server.cpp
RC=src/net/recovery_client.cpp
SS=src/net/snapshot_store.cpp
SR=src/net/spsc_ring.hpp
RD=src/net/socket_reader.hpp
RDC=src/net/socket_reader.cpp
TESTS="[mtbt],[feed],[net]"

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
  # ONLY=pattern runs just the mutants whose name contains it.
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
  if [ $? -ne 0 ]; then echo "SKIP   $name (pattern not found)"; return; fi
  if ! cmake --build --preset debug --target unit_tests >"$B"/build.log 2>&1; then
    if grep -q "static assertion failed" "$B"/build.log; then
      caught=$((caught+1)); echo "CAUGHT $name (a static_assert in the tests)"
    else
      echo "BUILD  $name (the mutant does not compile: fix the mutant)"
    fi
    return
  fi
  # A mutant can make a test hang (a receiver that never finishes): 300 s is a failure.
  timeout 300 ./build/debug/tests/unit_tests "$TESTS" >"$B"/test.log 2>&1
  local status=$?
  if [ $status -eq 0 ]; then
    echo "MISSED $name"
  elif [ $status -eq 124 ]; then
    caught=$((caught+1)); echo "CAUGHT $name (the tests hung: timed out)"
  else
    caught=$((caught+1)); echo "CAUGHT $name ($(grep -c 'FAILED' "$B"/test.log) failures)"
  fi
}

# Memory-ordering mutants: x86 keeps stores in order, so an ordinary test cannot see a
# missing release or acquire. ThreadSanitizer can: it reports the slot access as a data race.
# These build the tsan preset and run the threaded tests there. TSAN=0 skips them.
run_tsan() {
  local name="$1" file="$2" from="$3" to="$4" tests="$5"
  case "$name" in *"${ONLY:-}"*) ;; *) return ;; esac
  [ "${TSAN:-1}" = 0 ] && return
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
  if ! cmake --build --preset tsan --target unit_tests >"$B"/build.log 2>&1; then
    echo "BUILD  $name (the mutant does not compile: fix the mutant)"; return
  fi
  timeout 300 setarch "$(uname -m)" -R ./build/tsan/tests/unit_tests "$tests" >"$B"/test.log 2>&1
  local status=$?
  if [ $status -eq 0 ]; then
    echo "MISSED $name (ThreadSanitizer)"
  else
    caught=$((caught+1))
    echo "CAUGHT $name (ThreadSanitizer: $(grep -c 'WARNING: ThreadSanitizer' "$B"/test.log) reports, $(grep -c 'FAILED' "$B"/test.log) failures)"
  fi
}
if [ "${TSAN:-1}" != 0 ]; then
  cmake --preset tsan >/dev/null 2>&1
  if ! cmake --build --preset tsan --target unit_tests >/dev/null 2>&1 ||
     ! setarch "$(uname -m)" -R ./build/tsan/tests/unit_tests "[spsc],[pipeline]" >/dev/null 2>&1; then
    echo "the unmodified code must pass under ThreadSanitizer first (or run with TSAN=0)"; exit 1
  fi
fi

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
# src/net. Not here, on purpose: mutants that only line B's copies would hide (a sender that
# never releases reordered packets, no line B delay, a receiver that ignores heartbeats or
# the wrong-stream check). The tests cannot see them, and scripts/feed_run.sh is the check.
run "seq: ring one slot bigger"          $SQ '>= static_cast<std::int64_t>(capacity())) {' '> static_cast<std::int64_t>(capacity())) {'
run "seq: old packets held again"        $SQ '    if (seq < expected_) {
        ++counters_.duplicates;' '    if (seq < expected_ - 1) {
        ++counters_.duplicates;'
run "seq: held copy stored twice"        $SQ '    Slot& s = slot(seq);
    if (s.seq == seq) {
        ++counters_.duplicates;
        return Offer::Duplicate;
    }' '    Slot& s = slot(seq);'
run "seq: drain does not advance"        $SQ '    ++counters_.drained;
    ++expected_;' '    ++counters_.drained;'
run "seq: skip keeps covered packets"    $SQ 'if (s.seq != 0 && s.seq <= seq) {' 'if (false) {'
run "seq: gap needs two missing"         $SQH 'return highest_ >= expected_;' 'return highest_ > expected_;'
run "seq: first held found one late"     $SQ 'for (std::int32_t seq = expected_ + 1; seq <= end; ++seq) {' 'for (std::int32_t seq = expected_ + 2; seq <= end; ++seq) {'
run "faults: bursts one short"           $FA 'burst_left_ = config_.burst_length - 1;' 'burst_left_ = config_.burst_length - 2;'
run "faults: half the drops"             $FA 'if (drop < config_.drop) {' 'if (drop < config_.drop / 2) {'
run "faults: seed ignored"               $FA 'state_(config.seed)' 'state_(1)'
run "pacer: long gaps kept"              $PA 'exchange += std::min(gap, config.max_gap);' 'exchange += gap;'
run "pacer: speed ignored"               $PA 'static_cast<double>(exchange) / config.speed' 'static_cast<double>(exchange)'
run "pacer: rate starts late"            $PA 'static_cast<double>(i) * 1e9 / config.rate' 'static_cast<double>(i + 1) * 1e9 / config.rate'
run "feed file: seq gaps accepted"       $FF 'if (p.header.seq != last + 1) {' 'if (p.header.seq <= last) {'
run "send times: slot off by one"        $ST 'base_[2 + stream] + seq - 1;' 'base_[2 + stream] + seq;'
run "send times: past the end read"      $ST '    if (seq > count) {' '    if (seq > count + 1) {'
run "receiver: duplicates applied"       $RX 'if (offer == Offer::Next) {' 'if (offer == Offer::Next || offer == Offer::Duplicate) {'
run "receiver: held never drained"       $RX 'while (seq.drain(held)) {' 'while (false && seq.drain(held)) {'
run "receiver: states not recorded"      $RX 'r.states.push_back(book_.stream_hash(stream));' 'r.states.push_back(0);'
run "receiver: done one message early"   $RX 'if (sequencers_[s].expected() <= want) {' 'if (sequencers_[s].expected() < want) {'
run "verify: mismatches not counted"     $VF '            if (report.streams[s].states[at] != reference.stream_hash(r.stream)) {' '            if (false) {'
run "verify: final books not compared"   $VF 'reference.token_hash(token) != receiver_book.token_hash(token) ||' ''
# Tick recovery. Not here: asking before the gap timeout (the only effect is extra requests
# for gaps line B would have filled, which no test can tell from timing noise).
run "server: one message over the limit"  $RS '> limits_.max_messages) {' '> limits_.max_messages + 1) {'
run "server: future messages served"      $RS '} else if (r.end_seq > published_' '} else if (r.start_seq > published_'
run "server: spacing not enforced"        $RS '} else if (!first && since < limits_.min_request_gap) {' '} else if (!first && since < 0) {'
run "server: no request deadline"         $RS '} else if (now - c.connected_at >= limits_.request_deadline) {' '} else if (now < c.connected_at - 1) {'
run "server: one connection too many"     $RS 'if (p.connections >= limits_.max_connections ||' 'if (p.connections > limits_.max_connections ||'
run "server: always says S"               $RS 'mtbt::ResponseMsg{kind, !refusal.has_value()}' 'mtbt::ResponseMsg{kind, true}'
run "server: last message not sent"       $RS 'for (std::int32_t seq = r.start_seq; seq <= r.end_seq; ++seq) {' 'for (std::int32_t seq = r.start_seq; seq < r.end_seq; ++seq) {'
run "client: cap one too big"             $RC 'policy_.max_messages - 1;' 'policy_.max_messages;'
run "client: spacing ignored"             $RC '(!requested_before_ || now - last_request_ >= policy_.min_request_gap)' '(!requested_before_ || now >= 0)'
run "client: E taken as S"                $RC '    if (!r->success) {' '    if (false) {'
run "client: no response timeout"         $RC 'if (now - slot.started >= policy_.response_timeout) {' 'if (now < slot.started - 1) {'
run "receiver: recovered packets dropped" $RX 'on_data(stream, p, packet, send_times_ ? now_ns() : 0, true);' '(void)p;'
# Snapshots.
run "store: header one message ahead"     $SS 'mtbt::encode_snapshot(stream, applied_[s], orders)' 'mtbt::encode_snapshot(stream, applied_[s] + 1, orders)'
run "store: tokens with no messages unmapped" $SS 'stream_of.resize(static_cast<std::size_t>(token) + 1, 1);' 'stream_of.resize(static_cast<std::size_t>(token) + 1, 0);'
run "store: first boundary not rounded"   $SS '        if (next_boundary_[s] == 0) {
            next_boundary_[s] = (t / interval_ + 1) * interval_;' '        if (next_boundary_[s] == 0) {
            next_boundary_[s] = t;'
run "server: snapshot answered with S"    $RS 'const mtbt::MsgType kind = snapshot ? mtbt::MsgType::SnapshotResponse : mtbt::MsgType::RecoveryResponse;' 'const mtbt::MsgType kind = mtbt::MsgType::RecoveryResponse;'
run "client: B not accepted"              $RC 'const mtbt::MsgType want = slot.snapshot ? mtbt::MsgType::SnapshotResponse : mtbt::MsgType::RecoveryResponse;' 'const mtbt::MsgType want = mtbt::MsgType::RecoveryResponse;'
run "client: no backoff after refusal"    $RC 'slot.snapshot_backoff_until = slot.started + policy_.snapshot_backoff;' 'slot.snapshot_backoff_until = 0;'
run "receiver: late join not noticed"     $RX 'const bool late_join = seq.expected() == 1;' 'const bool late_join = false;'
run "receiver: never too far behind"      $RX '(late_join || behind >= config_.snapshot_behind)' '(late_join || behind < 0)'
run "receiver: stale snapshot loaded"     $RX 'if (header.last_seq < seq.expected()) {' 'if (header.last_seq < 0) {'
run "receiver: skipped range one short"   $RX 'r.skipped_ranges.emplace_back(first, header.last_seq - 1);' 'r.skipped_ranges.emplace_back(first, header.last_seq - 2);'
run "verify: skipped not counted"         $VF '            ++v.states_skipped;
            continue;' '            continue;'
# The SPSC ring and Version B. Not here: a receiving thread that drops a datagram when the
# ring is full (instead of waiting). In a test the ring is almost never full at 20K msgs/s,
# and line B's copy or recovery would hide the loss anyway.
run "ring: full not noticed"              $SR '            if (tail - refresh_head() == capacity_) {
                return false;' '            if (false) {
                return false;'
run "ring: empty not noticed"             $SR '            if (head == refresh_tail()) {
                return nullptr;' '            if (false) {
                return nullptr;'
run "ring: two slots share one index"     $SR 'mask_(capacity - 1)' 'mask_(capacity - 2)'
run "pipeline: datagram length lost"      $RX 'd.length = static_cast<std::uint8_t>(bytes.size());' 'd.length = 0;'
run "pipeline: every datagram on socket 0" $RX 'd.socket = static_cast<std::uint16_t>(socket);' 'd.socket = 0; (void)socket;'
run "pipeline: not stamped"               $RX 'd.received = received;' 'd.received = 0; (void)received;'
run "pipeline: reader not asked to stamp" $RX 'reader.pass(true, kBlockTimeoutMs, push);' 'reader.pass(false, kBlockTimeoutMs, push);'
# How the sockets are read (PR 4.8): recv / recvmmsg, busy-polling / blocking.
run "reader: recv, one datagram per pass" $RD '            on(socket, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(got)), received);' '            on(socket, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(got)), received);
            return n;'
run "reader: recv, not stamped"           $RD '            const std::int64_t received = stamp ? now_ns() : 0;' '            const std::int64_t received = 0;'
run "reader: recv, oversize passed on"    $RD 'if (static_cast<std::size_t>(got) > buffer.size()) {' 'if (false) {'
run "reader: recvmmsg, truncation missed" $RD 'if ((h.msg_hdr.msg_flags & MSG_TRUNC) != 0) {' 'if (false) {'
run "reader: recvmmsg, one batch a pass"  $RD 'if (static_cast<std::size_t>(got) < headers_.size()) {' 'if (true) {'
run "reader: recvmmsg, short batch read again" $RD 'if (static_cast<std::size_t>(got) < headers_.size()) {' 'if (false) {'
run "reader: block, wrong socket read"    $RDC 'ready_.push_back(events_[static_cast<std::size_t>(k)].data.u32);' 'ready_.push_back(0);'
run "reader: block never sleeps"          $RDC 'static_cast<int>(events_.size()), timeout_ms);' 'static_cast<int>(events_.size()), 0); (void)timeout_ms;'
run "receiver: Version A ignores --wait"  $RX 'SocketReader reader(socket_fds(), config_.read_call, config_.wait, config_.read_batch);
    const bool stamp' 'SocketReader reader(socket_fds(), config_.read_call, WaitMode::BusyPoll, config_.read_batch);
    const bool stamp'
run "receiver: read counters not reported" $RX '    report_.reads = reader.counters();
    return finish(clock);' '    return finish(clock);'
run "pipeline: caller left pinned"        $RX '            pthread_setaffinity_np(pthread_self(), sizeof old_, &old_);' '            (void)old_;'
run "pipeline: caller pinned before the receiving thread starts" $RX '        return run_pipeline(); // pins the caller itself' '        const ScopedPin early(config_.apply_cpu);
        return run_pipeline(); // pins the caller itself'
run_tsan "ring: slot published relaxed"   $SR 'tail_.store(tail + 1, std::memory_order_release);' 'tail_.store(tail + 1, std::memory_order_relaxed);' "[spsc]"
run_tsan "ring: slot freed relaxed"       $SR 'head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_release);' 'head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);' "[spsc]"
run_tsan "ring: consumer reads tail relaxed" $SR 'tail_cache_ = tail_.load(std::memory_order_acquire);' 'tail_cache_ = tail_.load(std::memory_order_relaxed);' "[spsc]"
run_tsan "ring: producer reads head relaxed" $SR 'head_cache_ = head_.load(std::memory_order_acquire);' 'head_cache_ = head_.load(std::memory_order_relaxed);' "[spsc]"
run_tsan "pipeline: slot freed before it is read" $RX '            on_datagram(d->socket, std::span<const std::byte>(d->bytes, d->length), d->received);
            ring.pop(); // the slot was read in place: free it only now' '            const Datagram copy = *d;
            ring.pop();
            on_datagram(d->socket, std::span<const std::byte>(d->bytes, d->length), copy.received);' "[pipeline]"
echo "caught $caught of $total"
# Exit 1 unless every mutant was caught (a SKIP, BUILD or MISSED counts against it).
[ "$caught" -eq "$total" ]
