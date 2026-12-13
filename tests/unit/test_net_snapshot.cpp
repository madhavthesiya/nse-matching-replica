// Snapshot recovery (Stage 4, PR 4.5): the store's pictures of the book, the server's 'O'/'B'
// exchange, the client, and a receiver that joins late and starts from a snapshot.

#include "feed/book_builder.hpp"
#include "mtbt/codec.hpp"
#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/recovery_client.hpp"
#include "net/recovery_server.hpp"
#include "net/sender.hpp"
#include "net/snapshot_store.hpp"
#include "net/verify.hpp"
#include "net_test_util.hpp"

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <chrono>
#include <cstdint>
#include <exception>
#include <netinet/in.h>
#include <optional>
#include <span>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <variant>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

constexpr mtbt::Nanos kInterval = 1'000'000; // 1 ms of exchange time: random_feed spans ~10 ms
// Line B fault settings giving exactly one burst, over packets 3,059 to 5,058 of 8,000
// (found by running FaultInjector over seeds; the injector is deterministic).
constexpr double kBurstStart = 0.0002;
constexpr std::uint64_t kBurstSeed = 24;

// The reference: stream s's book after its first `last_seq` messages.
std::uint64_t reference_hash(const FeedFile& feed, std::int16_t s, std::int32_t last_seq) {
    feed::BookBuilder book{test::stream_of_token()};
    for (std::size_t i = 0; i < feed.size(); ++i) {
        if (feed.ref(i).stream != s || feed.ref(i).seq > last_seq) {
            continue;
        }
        mtbt::Packet p;
        mtbt::decode_packet(feed.packet(i), p);
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
            book.apply(*o);
        } else {
            book.apply(std::get<mtbt::TradeMsg>(p.body));
        }
    }
    return book.stream_hash(s);
}

// The book a receiver gets by loading a snapshot.
std::uint64_t loaded_hash(std::span<const std::byte> bytes, mtbt::SnapshotHeader& header) {
    std::vector<mtbt::OrderMsg> orders;
    REQUIRE(mtbt::decode_snapshot(bytes, header, orders) == mtbt::DecodeError::Ok);
    feed::BookBuilder book{test::stream_of_token()};
    for (const mtbt::OrderMsg& o : orders) {
        book.apply(o);
    }
    return book.stream_hash(header.stream_id);
}

mtbt::Nanos time_of(const FeedFile& feed, std::int16_t s, std::int32_t seq) {
    for (std::size_t i = 0; i < feed.size(); ++i) {
        if (feed.ref(i).stream == s && feed.ref(i).seq == seq) {
            return feed.ref(i).time;
        }
    }
    FAIL("no such message");
    return 0;
}

std::vector<std::byte> ask(std::uint16_t port, const mtbt::Request& r) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0);
    timeval tv{3, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const auto bytes = mtbt::encode_request(r);
    REQUIRE(::send(fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()));
    std::vector<std::byte> out;
    std::byte buffer[4096];
    for (ssize_t n; (n = ::recv(fd, buffer, sizeof buffer, 0)) > 0;) {
        out.insert(out.end(), buffer, buffer + n);
    }
    ::close(fd);
    return out;
}

// 'B' and its status, or nullopt if the answer does not start with a valid 'B'.
std::optional<bool> snapshot_status(std::span<const std::byte> answer) {
    if (answer.size() < mtbt::kResponsePacketSize) {
        return std::nullopt;
    }
    mtbt::Packet p;
    if (mtbt::decode_packet(answer.first(mtbt::kResponsePacketSize), p) != mtbt::DecodeError::Ok) {
        return std::nullopt;
    }
    const auto* r = std::get_if<mtbt::ResponseMsg>(&p.body);
    if (r == nullptr || r->type != mtbt::MsgType::SnapshotResponse) {
        return std::nullopt;
    }
    return r->success;
}

mtbt::Request snapshot_request(std::int16_t stream) {
    return mtbt::Request{mtbt::MsgType::SnapshotRequest, stream, 0, 0};
}

void wait_for_snapshots(const RecoveryServer& server) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (server.stats().snapshots_taken == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(server.stats().snapshots_taken > 0);
}

} // namespace

TEST_CASE("snapshot store: each snapshot is exactly the book at its last sequence number", "[net][snapshot]") {
    const FeedFile feed = test::random_feed(31, 4'000);
    SnapshotStore store(feed, kInterval);
    for (std::int16_t s = 1; s <= feed.streams(); ++s) {
        CHECK(store.latest(s) == nullptr); // nothing published yet
        // In steps, checking every snapshot on the way.
        for (std::int32_t published = 50; published < feed.last_seq(s) + 50; published += 50) {
            store.advance(s, published);
            const Snapshot* snap = store.latest(s);
            if (snap == nullptr) {
                continue;
            }
            INFO("stream " << s << ", published " << published << ", snapshot at " << snap->last_seq);
            REQUIRE(snap->last_seq <= published); // never ahead of the lines
            mtbt::SnapshotHeader header;
            CHECK(loaded_hash(snap->bytes, header) == reference_hash(feed, s, snap->last_seq));
            CHECK(header.last_seq == snap->last_seq);
            CHECK(header.stream_id == s);
            CHECK(static_cast<std::size_t>(header.records) == snap->orders);
            // Taken on a boundary: the next message is past it, the last one is not.
            CHECK(snap->time == time_of(feed, s, snap->last_seq));
            if (snap->last_seq < feed.last_seq(s)) {
                CHECK(time_of(feed, s, snap->last_seq + 1) >= (snap->time / kInterval + 1) * kInterval);
            }
        }
    }
    CHECK(store.taken() > 10);
    CHECK_THROWS_AS(SnapshotStore(feed, 0), std::invalid_argument);
}

TEST_CASE("snapshot store: a token with no messages in the feed", "[net][snapshot]") {
    // The real sample has instruments with no messages: the store's token map has a hole.
    const FeedFile feed = test::random_feed(37, 3'000, 4);
    SnapshotStore store(feed, kInterval);
    for (std::int16_t s = 1; s <= feed.streams(); ++s) {
        store.advance(s, feed.last_seq(s));
        const Snapshot* snap = store.latest(s);
        REQUIRE(snap != nullptr);
        mtbt::SnapshotHeader header;
        const std::uint64_t loaded = loaded_hash(snap->bytes, header);
        CHECK(loaded == reference_hash(feed, s, snap->last_seq));
    }
}

TEST_CASE("snapshot server: 'O' gets 'B' and the latest snapshot; before one exists, 'E'", "[net][snapshot]") {
    const FeedFile feed = test::random_feed(32, 3'000);
    RecoveryLimits limits;
    limits.min_request_gap = 0;
    RecoveryServer server(feed, "127.0.0.1", 0, limits, kInterval);
    server.start();
    CHECK(snapshot_status(ask(server.port(), snapshot_request(1))) == false); // nothing published
    CHECK(snapshot_status(ask(server.port(), snapshot_request(3))) == false); // no such stream

    server.publish_all();
    wait_for_snapshots(server);
    const std::vector<std::byte> answer = ask(server.port(), snapshot_request(2));
    REQUIRE(snapshot_status(answer) == true);
    mtbt::SnapshotHeader header;
    const auto body = std::span<const std::byte>(answer).subspan(mtbt::kResponsePacketSize);
    const std::uint64_t loaded = loaded_hash(body, header); // fills header: before using it
    CHECK(loaded == reference_hash(feed, 2, header.last_seq));
    CHECK(header.last_seq > 0);
    CHECK(header.stream_id == 2);

    const RecoveryServerStats st = server.stats();
    CHECK(st.snapshots_served == 1);
    CHECK(st.refusals[static_cast<int>(Refusal::NoSnapshot)] == 1);
    CHECK(st.refusals[static_cast<int>(Refusal::BadStream)] == 1);
}

TEST_CASE("snapshot client: loads a snapshot; after a refusal, waits before asking again", "[net][snapshot]") {
    const FeedFile feed = test::random_feed(33, 3'000);
    RecoveryLimits limits;
    limits.min_request_gap = 0;
    RecoveryServer server(feed, "127.0.0.1", 0, limits, kInterval);
    server.start();
    RecoveryPolicy policy;
    policy.min_request_gap = 0;
    policy.snapshot_backoff = 500'000'000;
    RecoveryClient client("127.0.0.1", server.port(), 2, policy);

    const auto drive = [&](std::int16_t s) {
        std::optional<mtbt::SnapshotHeader> got;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (client.in_flight(s) && std::chrono::steady_clock::now() < deadline) {
            client.poll(
                now_ns(), [](std::int16_t, std::span<const std::byte>) { FAIL("no packets expected"); },
                [&](std::int16_t stream, const mtbt::SnapshotHeader& h, const std::vector<mtbt::OrderMsg>& orders) {
                    CHECK(stream == s);
                    CHECK(orders.size() == static_cast<std::size_t>(h.records));
                    got = h;
                });
        }
        return got;
    };

    const std::int64_t t0 = now_ns();
    client.request_snapshot(1, t0); // nothing published: refused
    CHECK_FALSE(drive(1).has_value());
    CHECK(client.counters(1).refused == 1);
    CHECK_FALSE(client.may_snapshot(1, t0 + 100'000'000)); // backing off...
    CHECK(client.may_request(1, t0 + 100'000'000));        // ...but tick recovery may go on
    CHECK(client.may_snapshot(1, t0 + 500'000'000));

    server.publish_all();
    wait_for_snapshots(server);
    client.request_snapshot(1, now_ns());
    const std::optional<mtbt::SnapshotHeader> h = drive(1);
    REQUIRE(h.has_value());
    CHECK(h->stream_id == 1);
    CHECK(h->last_seq > 0);
    CHECK(client.counters(1).snapshots == 2);
    CHECK(client.counters(1).snapshots_loaded == 1);
}

TEST_CASE("receiver: a late joiner starts from a snapshot and ends with the exact book", "[net][snapshot][loopback]") {
    const FeedFile feed = test::random_feed(34, 8'000);
    ReceiverConfig rc;
    rc.addresses = test::test_addresses(2);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.max_run = 30'000'000'000;
    rc.snapshot_behind = 1'000'000; // out of reach: only the late-join rule asks
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    try {
        Receiver probe(rc); // can this machine do loopback multicast at all?
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        SKIP("no loopback multicast on this machine");
    }

    RecoveryServer server(feed, "127.0.0.1", 0, RecoveryLimits{}, kInterval);
    server.start();
    rc.recovery_port = server.port();
    SenderConfig sc;
    sc.addresses = test::test_addresses(2);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000; // 400 ms in all
    sc.linger_heartbeats = 3;
    sc.linger_interval = 5'000'000;
    sc.recovery = &server;
    std::thread tx([&] { run_sender(feed, sc); });

    std::this_thread::sleep_for(std::chrono::milliseconds(150)); // join late: ~3,000 messages in
    Receiver receiver(rc);
    const ReceiverReport report = receiver.run();
    tx.join();

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    std::size_t loaded = 0;
    std::size_t skipped = 0;
    for (std::size_t s = 1; s < report.streams.size(); ++s) {
        loaded += report.streams[s].snapshots_loaded;
        skipped += report.streams[s].skipped;
    }
    INFO("snapshots " << loaded << ", skipped " << skipped << ", missing " << v.states_missing);
    CHECK(loaded >= 1);
    CHECK(skipped > 0);
    CHECK(v.states_skipped == skipped);
    CHECK(report.complete);
    CHECK(v.ok()); // every state after each snapshot point, and every final book
}

TEST_CASE("receiver: a stream that falls far behind loads a snapshot instead of every tick",
          "[net][snapshot][loopback]") {
    const FeedFile feed = test::random_feed(35, 8'000);
    ReceiverConfig rc;
    rc.addresses = test::test_addresses(3);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.max_run = 30'000'000'000;
    rc.snapshot_behind = 500;
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    try {
        Receiver probe(rc);
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        SKIP("no loopback multicast on this machine");
    }

    RecoveryServer server(feed, "127.0.0.1", 0, RecoveryLimits{}, kInterval);
    server.start();
    rc.recovery_port = server.port();
    SenderConfig sc;
    sc.addresses = test::test_addresses(3);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.linger_heartbeats = 3;
    sc.linger_interval = 5'000'000;
    sc.recovery = &server;
    // Line A silent; line B loses one long burst (~1,000 messages per stream) in the middle,
    // after both streams have started: that gap is far past the threshold.
    sc.faults_a.drop = 1;
    sc.faults_b.burst_start = kBurstStart;
    sc.faults_b.burst_length = 2'000;
    sc.faults_b.seed = kBurstSeed;
    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    std::size_t loaded = 0;
    for (std::size_t s = 1; s < report.streams.size(); ++s) {
        const StreamReport& r = report.streams[s];
        loaded += r.snapshots_loaded;
        for (const auto& [first, last] : r.skipped_ranges) {
            CHECK(first > 1); // not a late join: the stream had started
        }
    }
    INFO("snapshots " << loaded << ", skipped " << v.states_skipped << ", missing " << v.states_missing);
    CHECK(loaded >= 1);
    CHECK(v.states_skipped > 0);
    CHECK(report.complete);
    CHECK(v.ok());
}

TEST_CASE("receiver: a snapshot older than what the lines delivered is ignored", "[net][snapshot][loopback]") {
    const FeedFile feed = test::random_feed(36, 8'000);
    ReceiverConfig rc;
    rc.addresses = test::test_addresses(4);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.max_run = 30'000'000'000;
    // Every gap asks for a snapshot at once. The gaps come from reordering on line B: the
    // late packet arrives some 150 us later, usually before the answer, and the stream moves
    // past the snapshot, which must then be left alone.
    rc.snapshot_behind = 1;
    rc.recovery.gap_timeout = 0;
    rc.recovery.min_request_gap = 0;
    rc.recovery.snapshot_backoff = 0; // the first ask comes before any snapshot exists
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    try {
        Receiver probe(rc);
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        SKIP("no loopback multicast on this machine");
    }

    RecoveryLimits limits;
    limits.min_request_gap = 0;
    limits.max_connects_per_second = 100'000;
    RecoveryServer server(feed, "127.0.0.1", 0, limits, kInterval);
    server.start();
    rc.recovery_port = server.port();
    SenderConfig sc;
    sc.addresses = test::test_addresses(4);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.linger_heartbeats = 3;
    sc.linger_interval = 5'000'000;
    sc.recovery = &server;
    sc.faults_a.drop = 1;
    sc.faults_b.reorder = 0.05;
    sc.faults_b.reorder_depth = 3;
    sc.faults_b.seed = 9;
    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    std::size_t stale = 0;
    std::size_t loaded = 0;
    for (std::size_t s = 1; s < report.streams.size(); ++s) {
        stale += report.streams[s].snapshots_stale;
        loaded += report.streams[s].snapshots_loaded;
    }
    INFO("snapshots loaded " << loaded << ", stale " << stale << ", missing " << v.states_missing);
    CHECK(stale >= 1);
    CHECK(report.complete);
    CHECK(v.ok());
}
