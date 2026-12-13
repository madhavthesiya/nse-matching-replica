// Tick recovery over TCP (Stage 4, PR 4.4): the server's rules, the client's policy, and a
// receiver that recovers what both lines lost. One test per rule in docs/recovery.md.
// Everything runs on the loopback interface, on ports the kernel picks.

#include "mtbt/codec.hpp"
#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/recovery_client.hpp"
#include "net/recovery_server.hpp"
#include "net/sender.hpp"
#include "net/verify.hpp"
#include "net_test_util.hpp"

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <variant>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

// Stream 1: seqs 1..n1, stream 2: seqs 1..n2, every packet distinct.
FeedFile simple_feed(std::int32_t n1, std::int32_t n2) {
    std::vector<std::byte> bytes;
    const std::int32_t n = std::max(n1, n2);
    for (std::int32_t seq = 1; seq <= n; ++seq) {
        for (std::int16_t stream = 1; stream <= 2; ++stream) {
            if (seq > (stream == 1 ? n1 : n2)) {
                continue;
            }
            mtbt::OrderMsg o;
            o.timestamp = seq;
            o.order_id = static_cast<OrderId>(stream) * 1'000'000 + static_cast<OrderId>(seq);
            o.token = stream == 1 ? 1 : 5;
            o.price = 100;
            o.qty = seq;
            const auto p = mtbt::encode_order(stream, seq, o);
            bytes.insert(bytes.end(), p.begin(), p.end());
        }
    }
    return FeedFile(std::move(bytes));
}

int connect_to(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0);
    timeval tv{3, 0}; // a hung server fails the test instead of hanging it
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return fd;
}

std::vector<std::byte> read_to_end(int fd) {
    std::vector<std::byte> out;
    std::byte buffer[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, buffer, sizeof buffer, 0);
        if (n <= 0) {
            break;
        }
        out.insert(out.end(), buffer, buffer + n);
    }
    ::close(fd);
    return out;
}

// One request on its own connection, as the spec wants; returns everything the server sent.
std::vector<std::byte> ask(std::uint16_t port, const mtbt::Request& r) {
    const int fd = connect_to(port);
    const auto bytes = mtbt::encode_request(r);
    REQUIRE(::send(fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()));
    return read_to_end(fd);
}

mtbt::Request recovery(std::int16_t stream, std::int32_t first, std::int32_t last) {
    return mtbt::Request{mtbt::MsgType::RecoveryRequest, stream, first, last};
}

// The response's status, or nullopt if the answer does not start with a valid 'Y'.
std::optional<bool> status_of(std::span<const std::byte> answer) {
    if (answer.size() < mtbt::kResponsePacketSize) {
        return std::nullopt;
    }
    mtbt::Packet p;
    if (mtbt::decode_packet(answer.first(mtbt::kResponsePacketSize), p) != mtbt::DecodeError::Ok) {
        return std::nullopt;
    }
    const auto* r = std::get_if<mtbt::ResponseMsg>(&p.body);
    if (r == nullptr || r->type != mtbt::MsgType::RecoveryResponse || p.header.seq != 0) {
        return std::nullopt;
    }
    return r->success;
}

// The feed's own bytes for stream s, seqs first..last.
std::vector<std::byte> expected_bytes(const FeedFile& feed, std::int16_t s, std::int32_t first, std::int32_t last) {
    std::vector<std::byte> out;
    for (std::size_t i = 0; i < feed.size(); ++i) {
        if (feed.ref(i).stream == s && feed.ref(i).seq >= first && feed.ref(i).seq <= last) {
            const auto p = feed.packet(i);
            out.insert(out.end(), p.begin(), p.end());
        }
    }
    return out;
}

RecoveryLimits no_spacing() {
    RecoveryLimits l;
    l.min_request_gap = 0;
    return l;
}

} // namespace

TEST_CASE("recovery server: resends exactly the messages asked for, then closes", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish_all();
    server.start();

    const std::vector<std::byte> answer = ask(server.port(), recovery(1, 5, 9));
    REQUIRE(status_of(answer) == true);
    const std::vector<std::byte> want = expected_bytes(feed, 1, 5, 9);
    CHECK(std::vector<std::byte>(answer.begin() + mtbt::kResponsePacketSize, answer.end()) == want);

    const std::vector<std::byte> one = ask(server.port(), recovery(2, 30, 30)); // a single message
    REQUIRE(status_of(one) == true);
    CHECK(std::vector<std::byte>(one.begin() + mtbt::kResponsePacketSize, one.end()) == expected_bytes(feed, 2, 30, 30));

    const RecoveryServerStats st = server.stats();
    CHECK(st.served == 2);
    CHECK(st.messages == 6);
}

TEST_CASE("recovery server: refuses bad requests with 'E' and nothing after it", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryLimits limits = no_spacing();
    limits.max_messages = 10;
    RecoveryServer server(feed, "127.0.0.1", 0, limits);
    server.publish(1, 20);
    server.publish(2, 30);
    server.start();

    struct Case {
        const char* what;
        mtbt::Request request;
        Refusal reason;
    };
    const Case cases[] = {
        {"no such stream", recovery(3, 1, 1), Refusal::BadStream},
        {"stream 0", recovery(0, 1, 1), Refusal::BadStream},
        {"first seq 0", recovery(1, 0, 2), Refusal::BadRange},
        {"last before first", recovery(1, 5, 4), Refusal::BadRange},
        {"over the per-request limit", recovery(2, 1, 11), Refusal::TooMany},
        {"not sent on the lines yet", recovery(1, 20, 21), Refusal::NotSentYet},
        {"a snapshot request (no snapshot service)", mtbt::Request{mtbt::MsgType::SnapshotRequest, 1, 0, 0},
         Refusal::BadRequest},
    };
    for (const Case& c : cases) {
        INFO(c.what);
        const std::vector<std::byte> answer = ask(server.port(), c.request);
        CHECK(status_of(answer) == false);
        CHECK(answer.size() == mtbt::kResponsePacketSize);
    }
    CHECK(status_of(ask(server.port(), recovery(2, 1, 10))) == true); // exactly the limit is fine
    CHECK(status_of(ask(server.port(), recovery(1, 11, 20))) == true); // up to what was sent

    const RecoveryServerStats st = server.stats();
    CHECK(st.refusals[static_cast<int>(Refusal::BadStream)] == 2);
    CHECK(st.refusals[static_cast<int>(Refusal::BadRange)] == 2);
    CHECK(st.refusals[static_cast<int>(Refusal::TooMany)] == 1);
    CHECK(st.refusals[static_cast<int>(Refusal::NotSentYet)] == 1);
    CHECK(st.refusals[static_cast<int>(Refusal::BadRequest)] == 1);
    CHECK(st.served == 2);
}

TEST_CASE("recovery server: requests closer than the minimum gap are refused", "[net][recovery]") {
    const FeedFile feed = simple_feed(10, 10);
    RecoveryLimits limits;
    limits.min_request_gap = 300'000'000; // 300 ms, so the test is not timing-sensitive
    RecoveryServer server(feed, "127.0.0.1", 0, limits);
    server.publish_all();
    server.start();
    CHECK(status_of(ask(server.port(), recovery(1, 1, 1))) == true);
    CHECK(status_of(ask(server.port(), recovery(2, 1, 1))) == false); // too soon, even for another stream
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    CHECK(status_of(ask(server.port(), recovery(1, 1, 1))) == true);
    CHECK(server.stats().refusals[static_cast<int>(Refusal::TooSoon)] == 1);
}

TEST_CASE("recovery server: no request within the deadline means no answer", "[net][recovery]") {
    const FeedFile feed = simple_feed(10, 10);
    RecoveryLimits limits = no_spacing();
    limits.request_deadline = 100'000'000; // 100 ms instead of the spec's 1 s
    RecoveryServer server(feed, "127.0.0.1", 0, limits);
    server.publish_all();
    server.start();

    CHECK(read_to_end(connect_to(server.port())).empty()); // sent nothing
    const int fd = connect_to(server.port());              // sent half a request
    const auto half = mtbt::encode_request(recovery(1, 1, 1));
    REQUIRE(::send(fd, half.data(), 5, 0) == 5);
    CHECK(read_to_end(fd).empty());
    CHECK(server.stats().deadline_closed == 2);
    CHECK(server.stats().requests == 0);
}

TEST_CASE("recovery server: connections over the limits are closed at once", "[net][recovery]") {
    const FeedFile feed = simple_feed(10, 10);
    RecoveryLimits limits = no_spacing();
    limits.max_connections = 2;
    RecoveryServer server(feed, "127.0.0.1", 0, limits);
    server.publish_all();
    server.start();

    // Closed by the server = readable with nothing to read (EOF), within a short wait.
    const auto closed_soon = [](int fd) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 500) <= 0) {
            return false;
        }
        std::byte b;
        return ::recv(fd, &b, 1, MSG_DONTWAIT) == 0;
    };
    const int a = connect_to(server.port());
    const int b = connect_to(server.port());
    const int c = connect_to(server.port());
    CHECK(closed_soon(c));
    CHECK_FALSE(closed_soon(a));
    ::close(a);
    ::close(b);
    ::close(c);
    CHECK(server.stats().refused_connections == 1);

    // 100 a second, here 3.
    RecoveryLimits rate = no_spacing();
    rate.max_connects_per_second = 3;
    RecoveryServer limited(feed, "127.0.0.1", 0, rate);
    limited.publish_all();
    limited.start();
    for (int i = 0; i < 3; ++i) {
        CHECK(status_of(ask(limited.port(), recovery(1, 1, 1))) == true);
    }
    CHECK(read_to_end(connect_to(limited.port())).empty());
    CHECK(limited.stats().refused_connections == 1);
}

TEST_CASE("recovery server: a large answer arrives whole", "[net][recovery]") {
    const FeedFile feed = simple_feed(60'000, 1); // 2.3 MB: far more than one socket buffer
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish_all();
    server.start();
    const std::vector<std::byte> answer = ask(server.port(), recovery(1, 1, 60'000));
    REQUIRE(status_of(answer) == true);
    CHECK(std::vector<std::byte>(answer.begin() + mtbt::kResponsePacketSize, answer.end()) ==
          expected_bytes(feed, 1, 1, 60'000));
}

namespace {

// Drives a client until stream s has nothing in flight; returns the seqs received.
std::vector<std::int32_t> drive(RecoveryClient& client, std::int16_t s) {
    std::vector<std::int32_t> seqs;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (client.in_flight(s) && std::chrono::steady_clock::now() < deadline) {
        client.poll(
            now_ns(),
            [&](std::int16_t stream, std::span<const std::byte> packet) {
                mtbt::Packet p;
                REQUIRE(mtbt::decode_packet(packet, p) == mtbt::DecodeError::Ok);
                CHECK(stream == s);
                seqs.push_back(p.header.seq);
            },
            [](std::int16_t, const mtbt::SnapshotHeader&, const std::vector<mtbt::OrderMsg>&) {});
    }
    return seqs;
}

} // namespace

TEST_CASE("recovery client: one request for the whole range, delivered in order", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish_all();
    server.start();
    RecoveryClient client("127.0.0.1", server.port(), 2, RecoveryPolicy{});
    REQUIRE(client.may_request(1, now_ns()));
    client.request(1, 5, 9, now_ns());
    CHECK(drive(client, 1) == std::vector<std::int32_t>{5, 6, 7, 8, 9});
    CHECK(client.counters(1).requests == 1);
    CHECK(client.counters(1).packets == 5);
    CHECK(client.counters(1).failed == 0);
    CHECK(server.stats().requests == 1);
}

TEST_CASE("recovery client: a range over the cap is asked for in part", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish_all();
    server.start();
    RecoveryPolicy policy;
    policy.max_messages = 3;
    RecoveryClient client("127.0.0.1", server.port(), 2, policy);
    client.request(1, 5, 40, now_ns());
    CHECK(drive(client, 1) == std::vector<std::int32_t>{5, 6, 7});
}

TEST_CASE("recovery client: requests are spaced, and one per stream at a time", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish_all();
    server.start();
    RecoveryPolicy policy;
    policy.min_request_gap = 50'000'000;
    RecoveryClient client("127.0.0.1", server.port(), 2, policy);
    const std::int64_t t0 = now_ns();
    client.request(1, 1, 2, t0);
    CHECK_FALSE(client.may_request(1, t0 + 60'000'000)); // still in flight
    CHECK_FALSE(client.may_request(2, t0 + 49'000'000)); // too soon, for any stream
    CHECK(client.may_request(2, t0 + 50'000'000));
    drive(client, 1);
    // Spacing counts from when the request was actually sent, which is at or after t0.
    const std::int64_t after = now_ns();
    CHECK_FALSE(client.may_request(2, t0 + 1'000'000));
    CHECK(client.may_request(1, after + 50'000'000));
}

TEST_CASE("recovery client: refusals and failures are counted, and nothing hangs", "[net][recovery]") {
    const FeedFile feed = simple_feed(50, 30);
    RecoveryServer server(feed, "127.0.0.1", 0, no_spacing());
    server.publish(1, 10);
    server.start();
    RecoveryPolicy policy;
    policy.min_request_gap = 0;
    policy.response_timeout = 200'000'000;
    RecoveryClient client("127.0.0.1", server.port(), 2, policy);
    client.request(1, 5, 20, now_ns()); // past what was sent: 'E'
    CHECK(drive(client, 1).empty());
    CHECK(client.counters(1).refused == 1);
    CHECK(client.counters(1).failed == 0);

    // A port nobody listens on: the connection is refused.
    const std::uint16_t dead_port = [] {
        RecoveryServer temp(simple_feed(1, 1), "127.0.0.1", 0);
        return temp.port();
    }();
    RecoveryClient nobody("127.0.0.1", dead_port, 2, policy);
    nobody.request(2, 1, 1, now_ns());
    drive(nobody, 2);
    CHECK(nobody.counters(2).failed == 1);

    // A listener that never answers: the response timeout ends it.
    const int silent = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::bind(silent, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0);
    REQUIRE(::listen(silent, 4) == 0);
    socklen_t len = sizeof a;
    ::getsockname(silent, reinterpret_cast<sockaddr*>(&a), &len);
    RecoveryClient hung("127.0.0.1", ntohs(a.sin_port), 2, policy);
    hung.request(1, 1, 1, now_ns());
    drive(hung, 1);
    CHECK(hung.counters(1).failed == 1);
    ::close(silent);
}

TEST_CASE("receiver: messages lost on both lines are recovered over TCP", "[net][recovery][loopback]") {
    const FeedFile feed = test::random_feed(21, 3'000);
    // The spec's limits, except the spacing: the server times a request when its loop gets to
    // it, so a request handled late followed by one handled promptly can look closer together
    // than the client sent them. The client spaces by 12 ms; at the spec's 10 ms, server
    // jitter over 2 ms on a loaded machine made this test fail now and then. A client that
    // did not space at all (two streams asking back to back) is still refused at 5 ms.
    RecoveryLimits limits;
    limits.min_request_gap = 5'000'000;
    RecoveryServer server(feed, "127.0.0.1", 0, limits);
    server.start();

    ReceiverConfig rc;
    rc.addresses = test::test_addresses(1);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.start_timeout = 10'000'000'000;
    rc.recovery_port = server.port();
    rc.max_run = 30'000'000'000; // a broken run fails instead of hanging
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    std::optional<Receiver> receiver;
    try {
        receiver.emplace(rc);
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        SKIP("no loopback multicast on this machine");
    }
    ReceiverReport report;
    std::thread rx([&] { report = receiver->run(); });

    SenderConfig sc;
    sc.addresses = test::test_addresses(1);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.faults_a.drop = 0.05;
    sc.faults_a.burst_start = 0.003;
    sc.faults_a.burst_length = 8;
    sc.faults_a.seed = 3;
    sc.faults_b.drop = 0.05;
    sc.faults_b.burst_start = 0.003;
    sc.faults_b.burst_length = 8;
    sc.faults_b.seed = 4;
    sc.linger_heartbeats = 3;
    sc.linger_interval = 5'000'000;
    sc.recovery = &server;
    run_sender(feed, sc);
    rx.join();

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver->book());
    std::size_t recovered = 0;
    std::size_t requests = 0;
    for (std::size_t s = 1; s < report.streams.size(); ++s) {
        recovered += report.streams[s].recovered;
        requests += report.streams[s].recovery.requests;
        CHECK(report.streams[s].recovery.failed == 0);
    }
    INFO("recovered " << recovered << " in " << requests << " requests");
    CHECK(recovered > 0);
    CHECK(report.complete);
    CHECK(v.ok());
    // The client kept the server's spacing rule, measured at the server.
    CHECK(server.stats().refusals[static_cast<int>(Refusal::TooSoon)] == 0);
}
