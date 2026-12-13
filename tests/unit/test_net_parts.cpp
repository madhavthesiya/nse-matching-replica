// The Stage 4 network parts that need no network: the sequencer, fault injection, the
// pacer, the feed-file index and the send-time table.

#include "mtbt/codec.hpp"
#include "net/faults.hpp"
#include "net/feed_file.hpp"
#include "net/pacer.hpp"
#include "net/send_times.hpp"
#include "net/sequencer.hpp"
#include "net/verify.hpp"
#include "testkit/order_generator.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <variant>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

// A distinct packet per seq, so a drained packet can be checked against what was offered.
std::array<std::byte, mtbt::kOrderPacketSize> packet(std::int32_t seq) {
    mtbt::OrderMsg o;
    o.timestamp = 1'000'000 + seq;
    o.order_id = static_cast<OrderId>(seq) * 7;
    o.token = 1;
    o.price = 100;
    o.qty = seq;
    return mtbt::encode_order(1, seq, o);
}

std::int32_t seq_of(std::span<const std::byte> bytes) {
    mtbt::Packet p;
    REQUIRE(mtbt::decode_packet(bytes, p) == mtbt::DecodeError::Ok);
    return p.header.seq;
}

// Offers one packet and applies whatever comes out; returns the seqs applied, in order.
std::vector<std::int32_t> deliver(StreamSequencer& s, std::int32_t seq) {
    std::vector<std::int32_t> out;
    const auto bytes = packet(seq);
    if (s.offer(seq, bytes) == Offer::Next) {
        out.push_back(seq);
        s.advance();
        std::span<const std::byte> held;
        while (s.drain(held)) {
            out.push_back(seq_of(held));
        }
    }
    return out;
}

} // namespace

TEST_CASE("sequencer: in-order packets go straight through", "[net]") {
    StreamSequencer s(8);
    for (std::int32_t seq = 1; seq <= 20; ++seq) {
        CHECK(deliver(s, seq) == std::vector<std::int32_t>{seq});
        CHECK_FALSE(s.has_gap());
    }
    CHECK(s.expected() == 21);
    CHECK(s.counters().next == 20);
    CHECK(s.counters().held == 0);
}

TEST_CASE("sequencer: early packets wait for the gap, then drain in order", "[net]") {
    StreamSequencer s(8);
    CHECK(deliver(s, 3).empty());
    CHECK(s.has_gap());
    CHECK(s.first_held_after_gap() == 3);
    CHECK(deliver(s, 2).empty());
    CHECK(s.first_held_after_gap() == 2);
    CHECK(s.held() == 2);
    CHECK(deliver(s, 1) == std::vector<std::int32_t>{1, 2, 3}); // drained bytes are 2 and 3's own
    CHECK(s.held() == 0);
    CHECK_FALSE(s.has_gap());
    CHECK(s.counters().drained == 2);
    CHECK(s.counters().held_peak == 2);
}

TEST_CASE("sequencer: the second copy of anything is a duplicate", "[net]") {
    StreamSequencer s(8);
    const auto p1 = packet(1);
    const auto p3 = packet(3);
    CHECK(s.offer(3, p3) == Offer::Held);
    CHECK(s.offer(3, p3) == Offer::Duplicate); // already held
    CHECK(deliver(s, 1) == std::vector<std::int32_t>{1});
    CHECK(s.offer(1, p1) == Offer::Duplicate); // already applied
    CHECK(deliver(s, 2) == std::vector<std::int32_t>{2, 3});
    CHECK(s.offer(3, p3) == Offer::Duplicate);
    CHECK(s.counters().duplicates == 3);
}

TEST_CASE("sequencer: the expected packet is a duplicate while its copy is held", "[net]") {
    // Held 2, then 1 is applied: 2 is now `expected` and sits in the ring until drained.
    StreamSequencer s(8);
    const auto p1 = packet(1);
    const auto p2 = packet(2);
    CHECK(s.offer(2, p2) == Offer::Held);
    CHECK(s.offer(1, p1) == Offer::Next);
    s.advance();
    CHECK(s.offer(2, p2) == Offer::Duplicate);
    std::span<const std::byte> held;
    REQUIRE(s.drain(held));
    CHECK(seq_of(held) == 2);
}

TEST_CASE("sequencer: packets beyond the ring are refused", "[net]") {
    StreamSequencer s(8);
    const auto far = packet(9); // expected 1, capacity 8: seqs 1..8 fit
    CHECK(s.offer(9, far) == Offer::TooFar);
    const auto last = packet(8);
    CHECK(s.offer(8, last) == Offer::Held);
    CHECK(s.counters().too_far == 1);
    CHECK(s.highest_known() == 9); // it still says the stream got that far
}

TEST_CASE("sequencer: a heartbeat reveals a lost tail", "[net]") {
    StreamSequencer s(8);
    CHECK(deliver(s, 1).size() == 1);
    CHECK_FALSE(s.has_gap());
    s.note_last_seq(2); // 2 was lost: one message missing is already a gap
    CHECK(s.has_gap());
    CHECK(s.first_held_after_gap() == 3);
    s.note_last_seq(3); // and 3
    CHECK(s.has_gap());
    CHECK(s.first_held_after_gap() == 4); // nothing held: missing 2..3
    s.note_last_seq(1);                   // an older heartbeat changes nothing
    CHECK(s.highest_known() == 3);
}

TEST_CASE("sequencer: skip_to discards what a snapshot covers and keeps the rest", "[net]") {
    StreamSequencer s(8);
    CHECK(deliver(s, 3).empty());
    CHECK(deliver(s, 6).empty());
    s.skip_to(4);
    CHECK(s.expected() == 5);
    CHECK(s.held() == 1); // 3 dropped, 6 kept
    CHECK(s.counters().skipped == 4);
    CHECK(deliver(s, 5) == std::vector<std::int32_t>{5, 6});
    s.skip_to(2); // behind: nothing happens
    CHECK(s.expected() == 7);
}

TEST_CASE("sequencer: last_missing finds the end of the holes, past the ring too", "[net]") {
    StreamSequencer s(8);
    CHECK(s.last_missing(100) == 0); // nothing missing: expected - 1
    CHECK(deliver(s, 3).empty());
    CHECK(deliver(s, 5).empty());
    CHECK(s.last_missing(100) == 4); // 1, 2 and 4 are missing; 5 is held
    CHECK(s.last_missing(3) == 2);   // the limit caps the search
    CHECK(deliver(s, 1) == std::vector<std::int32_t>{1});
    CHECK(s.last_missing(100) == 4);
    CHECK(deliver(s, 2) == std::vector<std::int32_t>{2, 3});
    CHECK(s.last_missing(100) == 4);
    CHECK(deliver(s, 4) == std::vector<std::int32_t>{4, 5});
    CHECK(s.last_missing(100) == 5); // expected 6, nothing known past 5
    s.note_last_seq(9);
    CHECK(s.last_missing(100) == 9);
    const auto far = packet(20);
    CHECK(s.offer(20, far) == Offer::TooFar); // dropped, so missing
    CHECK(s.last_missing(100) == 20);
    CHECK(s.last_missing(15) == 15);
}

TEST_CASE("sequencer: capacity must be a power of two", "[net]") {
    CHECK_THROWS_AS(StreamSequencer(0), std::invalid_argument);
    CHECK_THROWS_AS(StreamSequencer(1), std::invalid_argument);
    CHECK_THROWS_AS(StreamSequencer(12), std::invalid_argument);
    CHECK(StreamSequencer(16).capacity() == 16);
}

TEST_CASE("sequencer: two lossy, reordering lines deliver every message exactly once, in order", "[net]") {
    // Line A loses and reorders packets; line B is a lossless copy that arrives later. The
    // merged arrival order is what a receiver sees.
    for (const std::uint64_t seed : {1U, 2U, 3U, 4U, 5U}) {
        testkit::Rng rng(seed);
        constexpr std::int32_t n = 5'000;
        constexpr std::int32_t lag = 40; // B's copy of seq k arrives after A's copy of k + lag
        std::vector<std::int32_t> line_a;
        for (std::int32_t seq = 1; seq <= n; ++seq) {
            if (rng.below(100) >= 10) { // A loses 10%
                line_a.push_back(seq);
            }
        }
        for (std::size_t i = 0; i + 1 < line_a.size(); ++i) { // and swaps neighbours 5% of the time
            if (rng.below(100) < 5) {
                std::swap(line_a[i], line_a[i + 1]);
            }
        }
        std::vector<std::int32_t> arrivals;
        std::size_t b = 1;
        for (const std::int32_t a : line_a) {
            arrivals.push_back(a);
            while (static_cast<std::int32_t>(b) + lag <= a) {
                arrivals.push_back(static_cast<std::int32_t>(b++));
            }
        }
        while (static_cast<std::int32_t>(b) <= n) {
            arrivals.push_back(static_cast<std::int32_t>(b++));
        }

        StreamSequencer s(256);
        std::vector<std::int32_t> applied;
        for (const std::int32_t seq : arrivals) {
            const std::vector<std::int32_t> out = deliver(s, seq);
            applied.insert(applied.end(), out.begin(), out.end());
        }
        INFO("seed " << seed);
        REQUIRE(applied.size() == static_cast<std::size_t>(n));
        for (std::int32_t i = 0; i < n; ++i) {
            REQUIRE(applied[static_cast<std::size_t>(i)] == i + 1);
        }
        CHECK(s.held() == 0);
        CHECK_FALSE(s.has_gap());
        CHECK(s.counters().too_far == 0);
        CHECK(s.counters().duplicates == arrivals.size() - static_cast<std::size_t>(n));
    }
}

TEST_CASE("faults: none configured, none happen", "[net]") {
    FaultInjector f(FaultConfig{});
    for (int i = 0; i < 10'000; ++i) {
        REQUIRE(f.next() == Fault::None);
    }
}

TEST_CASE("faults: the same seed repeats the same faults; another seed does not", "[net]") {
    FaultConfig c;
    c.drop = 0.1;
    c.duplicate = 0.05;
    c.reorder = 0.05;
    c.burst_start = 0.01;
    c.burst_length = 4;
    c.seed = 42;
    FaultInjector a(c);
    FaultInjector b(c);
    c.seed = 43;
    FaultInjector other(c);
    int differ = 0;
    for (int i = 0; i < 10'000; ++i) {
        const Fault x = a.next();
        REQUIRE(x == b.next());
        differ += x != other.next() ? 1 : 0;
    }
    CHECK(differ > 500);
}

TEST_CASE("faults: rates come out as configured", "[net]") {
    FaultConfig c;
    c.drop = 0.10;
    c.duplicate = 0.05;
    c.reorder = 0.02;
    c.seed = 9;
    FaultInjector f(c);
    constexpr int n = 200'000;
    int drop = 0;
    int dup = 0;
    int reorder = 0;
    for (int i = 0; i < n; ++i) {
        const Fault x = f.next();
        drop += x == Fault::Drop ? 1 : 0;
        dup += x == Fault::Duplicate ? 1 : 0;
        reorder += x == Fault::Reorder ? 1 : 0;
    }
    // Checked in order: drop wins over duplicate, duplicate over reorder.
    CHECK(std::abs(drop / double(n) - 0.10) < 0.005);
    CHECK(std::abs(dup / double(n) - 0.90 * 0.05) < 0.005);
    CHECK(std::abs(reorder / double(n) - 0.90 * 0.95 * 0.02) < 0.003);
}

TEST_CASE("faults: a burst drops exactly burst_length packets in a row", "[net]") {
    FaultConfig c;
    c.burst_start = 0.01;
    c.burst_length = 6;
    c.seed = 3;
    FaultInjector f(c);
    int run = 0;
    int bursts = 0;
    for (int i = 0; i < 100'000; ++i) {
        if (f.next() == Fault::BurstDrop) {
            ++run;
        } else if (run > 0) {
            // Two bursts can start back to back, so a run is a whole number of bursts.
            REQUIRE(run % 6 == 0);
            bursts += run / 6;
            run = 0;
        }
    }
    CHECK(bursts > 500);
}

TEST_CASE("faults: bad settings are refused", "[net]") {
    FaultConfig c;
    c.drop = 1.5;
    CHECK_THROWS_AS(FaultInjector(c), std::invalid_argument);
    c = FaultConfig{};
    c.burst_start = 0.1;
    c.burst_length = 0;
    CHECK_THROWS_AS(FaultInjector(c), std::invalid_argument);
    c = FaultConfig{};
    c.reorder = 0.1;
    c.reorder_depth = 0;
    CHECK_THROWS_AS(FaultInjector(c), std::invalid_argument);
}

TEST_CASE("pacer: max, fixed rate, and real time with long gaps cut", "[net]") {
    const std::vector<mtbt::Nanos> times{1'000, 1'000, 3'000, 1'000'003'000, 1'000'004'000};
    PaceConfig c;
    CHECK(schedule(times, c) == std::vector<std::int64_t>{0, 0, 0, 0, 0});

    c.mode = PaceMode::Rate;
    c.rate = 1'000; // one per ms
    CHECK(schedule(times, c) == std::vector<std::int64_t>{0, 1'000'000, 2'000'000, 3'000'000, 4'000'000});

    c.mode = PaceMode::RealTime;
    c.speed = 2.0;
    c.max_gap = 10'000; // the 1 s gap becomes 10 us
    CHECK(schedule(times, c) == std::vector<std::int64_t>{0, 0, 1'000, 6'000, 6'500});

    const std::vector<mtbt::Nanos> backwards{5, 4};
    CHECK_THROWS_AS(schedule(backwards, c), std::invalid_argument);
    c.mode = PaceMode::Rate;
    c.rate = 0;
    CHECK_THROWS_AS(schedule(times, c), std::invalid_argument);
}

TEST_CASE("feed file: indexes packets and refuses broken feeds", "[net]") {
    const auto append = [](std::vector<std::byte>& v, std::span<const std::byte> p) { v.insert(v.end(), p.begin(), p.end()); };
    mtbt::OrderMsg o;
    o.order_id = 5;
    o.token = 2;
    o.price = 10;
    o.qty = 1;
    mtbt::TradeMsg t;
    t.buy_id = 5;
    t.token = 2;
    t.price = 10;
    t.qty = 1;
    std::vector<std::byte> bytes;
    o.timestamp = 100;
    append(bytes, mtbt::encode_order(2, 1, o));
    o.timestamp = 200;
    append(bytes, mtbt::encode_order(1, 1, o));
    t.timestamp = 300;
    append(bytes, mtbt::encode_trade(2, 2, t));

    const FeedFile f(bytes);
    REQUIRE(f.size() == 3);
    CHECK(f.streams() == 2);
    CHECK(f.last_seq(1) == 1);
    CHECK(f.last_seq(2) == 2);
    CHECK(f.ref(2).offset == 2 * mtbt::kOrderPacketSize);
    CHECK(f.ref(2).length == mtbt::kTradePacketSize);
    CHECK(f.ref(2).stream == 2);
    CHECK(f.ref(2).seq == 2);
    CHECK(f.times() == std::vector<mtbt::Nanos>{100, 200, 300});
    CHECK(seq_of(f.packet(2)) == 2);

    std::vector<std::byte> gap = bytes;
    append(gap, mtbt::encode_order(1, 3, o)); // stream 1 jumps 1 -> 3
    CHECK_THROWS_AS(FeedFile(gap), std::runtime_error);
    std::vector<std::byte> heartbeat = bytes;
    append(heartbeat, mtbt::encode_heartbeat(1, mtbt::HeartbeatMsg{1}));
    CHECK_THROWS_AS(FeedFile(heartbeat), std::runtime_error);
    std::vector<std::byte> cut(bytes.begin(), bytes.end() - 1);
    CHECK_THROWS_AS(FeedFile(cut), std::runtime_error);
}

TEST_CASE("send times: a shared table, written by one side and read by the other", "[net]") {
    const std::string path =
        (std::filesystem::temp_directory_path() / ("nse-send-times-test-" + std::to_string(::getpid()))).string();
    const std::vector<std::int32_t> last{0, 3, 2};
    {
        SendTimes writer = SendTimes::create(path, last);
        SendTimes reader = SendTimes::open(path);
        CHECK(reader.get(1, 1) == 0); // not sent yet
        writer.set(1, 1, 111);
        writer.set(1, 3, 333);
        writer.set(2, 2, 222);
        writer.set(2, 3, 999); // outside the table: ignored
        writer.set(1, 4, 444); // past stream 1: must not land in stream 2
        CHECK(reader.get(1, 1) == 111);
        CHECK(reader.get(1, 3) == 333);
        CHECK(reader.get(2, 2) == 222);
        CHECK(reader.get(2, 1) == 0);
        CHECK(reader.get(2, 3) == 0);
        CHECK(reader.get(3, 1) == 0);
        CHECK(reader.get(0, 1) == 0);
        CHECK(reader.get(1, 0) == 0);

        // A new table replaces the file; a reader of the old one keeps its own.
        SendTimes again = SendTimes::create(path, last);
        CHECK(reader.get(1, 1) == 111);
        CHECK(SendTimes::open(path).get(1, 1) == 0);
    }
    std::filesystem::remove(path);
    const std::string junk = path + "-junk";
    {
        std::FILE* f = std::fopen(junk.c_str(), "wb");
        REQUIRE(f != nullptr);
        std::fputs("not a table, but long enough to map", f);
        std::fclose(f);
    }
    CHECK_THROWS(SendTimes::open(junk));
    std::filesystem::remove(junk);
}

TEST_CASE("verify: catches a wrong state, a missing message and a wrong final book", "[net]") {
    // Token 1 on stream 1, token 2 on stream 2.
    const std::vector<std::int16_t> streams{0, 1, 2};
    const auto append = [](std::vector<std::byte>& v, std::span<const std::byte> p) { v.insert(v.end(), p.begin(), p.end()); };
    std::vector<std::byte> bytes;
    mtbt::OrderMsg o;
    o.price = 10;
    o.qty = 5;
    o.order_id = 1;
    o.token = 1;
    append(bytes, mtbt::encode_order(1, 1, o));
    o.order_id = 2;
    o.token = 2;
    append(bytes, mtbt::encode_order(2, 1, o));
    mtbt::TradeMsg t;
    t.buy_id = 1;
    t.token = 1;
    t.price = 10;
    t.qty = 2;
    append(bytes, mtbt::encode_trade(1, 2, t));
    const FeedFile feed(bytes);

    // What a perfect receiver would have recorded.
    const auto receive = [&](std::size_t messages, feed::BookBuilder& book) {
        ReceiverReport r;
        r.streams.resize(3);
        for (std::size_t i = 0; i < messages; ++i) {
            mtbt::Packet p;
            REQUIRE(mtbt::decode_packet(feed.packet(i), p) == mtbt::DecodeError::Ok);
            if (const auto* x = std::get_if<mtbt::OrderMsg>(&p.body)) {
                book.apply(*x);
            } else {
                book.apply(std::get<mtbt::TradeMsg>(p.body));
            }
            r.streams[static_cast<std::size_t>(p.header.stream_id)].states.push_back(book.stream_hash(p.header.stream_id));
        }
        return r;
    };
    feed::BookBuilder good{std::vector<std::int16_t>(streams)};
    ReceiverReport report = receive(3, good);
    CHECK(verify_run(feed, streams, report, good).ok());
    CHECK(verify_run(feed, streams, report, good).states_checked == 3);

    ReceiverReport wrong = report;
    wrong.streams[1].states[0] ^= 1;
    const VerifyResult w = verify_run(feed, streams, wrong, good);
    CHECK(w.state_mismatches == 1);
    CHECK(w.first_bad_stream == 1);
    CHECK(w.first_bad_seq == 1);
    CHECK_FALSE(w.ok());

    feed::BookBuilder short_book{std::vector<std::int16_t>(streams)};
    const ReceiverReport missing = receive(2, short_book); // the trade never arrived
    const VerifyResult m = verify_run(feed, streams, missing, short_book);
    CHECK(m.states_missing == 1);
    CHECK(m.state_mismatches == 0);
    CHECK(m.token_mismatches == 1);
    CHECK(m.first_bad_stream == 1);
    CHECK(m.first_bad_seq == 2);
    CHECK_FALSE(m.ok());
}
