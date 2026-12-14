// How the receiver reads its sockets (net/socket_reader.hpp): recv or recvmmsg, busy-polling
// or blocking in epoll_wait. Unit tests over plain unicast UDP sockets on 127.0.0.1, then the
// whole receiver, both versions, end to end over loopback multicast in each new mode.

#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/sender.hpp"
#include "net/socket_reader.hpp"
#include "net/verify.hpp"
#include "net_test_util.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <netinet/in.h>
#include <span>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

// A non-blocking UDP socket on 127.0.0.1 and a port the kernel picks.
struct Endpoint {
    Fd fd;
    sockaddr_in address{};
};

Endpoint open_endpoint() {
    Endpoint e;
    e.fd = Fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    REQUIRE(e.fd);
    e.address.sin_family = AF_INET;
    e.address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    e.address.sin_port = 0;
    REQUIRE(::bind(e.fd.get(), reinterpret_cast<const sockaddr*>(&e.address), sizeof e.address) == 0);
    socklen_t length = sizeof e.address;
    REQUIRE(::getsockname(e.fd.get(), reinterpret_cast<sockaddr*>(&e.address), &length) == 0);
    return e;
}

void send_to(int from, const Endpoint& to, const std::vector<std::byte>& bytes) {
    const ssize_t n = ::sendto(from, bytes.data(), bytes.size(), 0, reinterpret_cast<const sockaddr*>(&to.address),
                               sizeof to.address);
    REQUIRE(n == static_cast<ssize_t>(bytes.size()));
}

// Datagram k: `length` bytes, each the value k (mod 256).
std::vector<std::byte> datagram(int k, std::size_t length = 20) {
    return std::vector<std::byte>(length, static_cast<std::byte>(k & 0xFF));
}

struct Got {
    std::uint32_t socket;
    std::vector<std::byte> bytes;
    std::int64_t received;
};

// Passes until `want` datagrams arrived or 2 s went by. Loopback delivers a datagram in a
// softirq shortly after sendto() returns, so a busy-polling pass can come too early.
// passes: the passes that returned something.
std::vector<Got> read_all(SocketReader& reader, std::size_t want, bool stamp = true, int* passes = nullptr) {
    std::vector<Got> got;
    const std::int64_t deadline = now_ns() + 2'000'000'000;
    while (got.size() < want && now_ns() < deadline) {
        const std::size_t n =
            reader.pass(stamp, 5, [&](std::uint32_t socket, std::span<const std::byte> bytes, std::int64_t received) {
                got.push_back(Got{socket, std::vector<std::byte>(bytes.begin(), bytes.end()), received});
            });
        if (passes != nullptr && n > 0) {
            ++*passes;
        }
    }
    return got;
}

struct Mode {
    ReadCall call;
    WaitMode wait;
};

} // namespace

TEST_CASE("socket reader: every datagram from every socket, once, in each mode", "[net][reader]") {
    const Mode mode = GENERATE(Mode{ReadCall::Recv, WaitMode::BusyPoll}, Mode{ReadCall::Recvmmsg, WaitMode::BusyPoll},
                               Mode{ReadCall::Recv, WaitMode::Block}, Mode{ReadCall::Recvmmsg, WaitMode::Block});
    INFO("read " << to_string(mode.call) << ", wait " << to_string(mode.wait));
    const Endpoint tx = open_endpoint();
    const Endpoint s0 = open_endpoint();
    const Endpoint s1 = open_endpoint();
    const std::vector<int> fds{s0.fd.get(), s1.fd.get()};
    SocketReader reader(fds, mode.call, mode.wait, 8); // 8: the 50 datagrams take several batches
    for (int k = 0; k < 100; ++k) {
        send_to(tx.fd.get(), k % 2 == 0 ? s0 : s1, datagram(k, 1 + static_cast<std::size_t>(k) % kMaxDatagram));
    }
    // Let loopback deliver all of them first, so the batch counts below are exact.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int passes = 0;
    const std::vector<Got> got = read_all(reader, 100, true, &passes);
    REQUIRE(got.size() == 100);
    CHECK(passes == 1); // one pass empties every socket, whatever the batch size
    // Each socket got exactly its own datagrams, intact. Not necessarily in order: UDP does
    // not promise it even on loopback (a sender that moves between CPUs queues its packets
    // on different CPUs' backlogs), which is why the receiver has a sequencer.
    std::vector<int> seen;
    for (const Got& g : got) {
        REQUIRE(g.socket < 2);
        REQUIRE(!g.bytes.empty());
        const int k = static_cast<int>(g.bytes[0]);
        CHECK(k % 2 == static_cast<int>(g.socket)); // even k went to socket 0, odd to 1
        CHECK(g.bytes == datagram(k, 1 + static_cast<std::size_t>(k) % kMaxDatagram));
        CHECK(g.received > 0);
        seen.push_back(k);
    }
    std::sort(seen.begin(), seen.end());
    for (int k = 0; k < 100; ++k) {
        CHECK(seen[static_cast<std::size_t>(k)] == k); // each one once
    }
    const ReadCounters& c = reader.counters();
    CHECK(c.datagrams == 100);
    CHECK(c.oversize == 0);
    if (mode.call == ReadCall::Recv) {
        CHECK(c.calls == c.datagrams + c.empty); // one call per datagram, plus the empty ones
    } else {
        CHECK(c.calls - c.empty <= 2 * (50 / 8 + 1)); // at most a batch at a time, per socket
        CHECK(c.calls - c.empty >= 2 * (50 / 8));
    }
    if (mode.wait == WaitMode::BusyPoll) {
        CHECK(c.waits == 0);
    } else {
        CHECK(c.waits > 0);
    }
}

TEST_CASE("socket reader: blocking reads only the sockets that are readable", "[net][reader]") {
    const ReadCall call = GENERATE(ReadCall::Recv, ReadCall::Recvmmsg);
    const Endpoint tx = open_endpoint();
    const Endpoint s0 = open_endpoint();
    const Endpoint s1 = open_endpoint();
    const std::vector<int> fds{s0.fd.get(), s1.fd.get()};
    SocketReader block(fds, call, WaitMode::Block);
    send_to(tx.fd.get(), s1, datagram(7));
    const std::vector<Got> got = read_all(block, 1);
    REQUIRE(got.size() == 1);
    CHECK(got[0].socket == 1);
    // Socket 0 was never readable, so never read: recv needs one empty call (socket 1's
    // EAGAIN), recvmmsg none (a short batch means the socket is empty).
    CHECK(block.counters().empty == (call == ReadCall::Recv ? 1u : 0u));

    SocketReader busy(fds, call, WaitMode::BusyPoll);
    send_to(tx.fd.get(), s1, datagram(8));
    REQUIRE(read_all(busy, 1).size() == 1);
    CHECK(busy.counters().empty >= 1); // socket 0 was tried and found empty
}

TEST_CASE("socket reader: with nothing to read, blocking times out and busy-polling returns at once",
          "[net][reader]") {
    const Endpoint s0 = open_endpoint();
    const std::vector<int> fds{s0.fd.get()};
    int calls = 0;
    const auto on = [&](std::uint32_t, std::span<const std::byte>, std::int64_t) { ++calls; };

    SocketReader block(fds, ReadCall::Recvmmsg, WaitMode::Block);
    const std::int64_t t0 = now_ns();
    CHECK(block.pass(true, 20, on) == 0);
    CHECK(now_ns() - t0 >= 15'000'000); // it slept (20 ms asked; allow for clock granularity)
    CHECK(block.counters().waits == 1);
    CHECK(block.counters().timeouts == 1);
    CHECK(block.counters().calls == 0); // nothing readable: no recv at all

    SocketReader busy(fds, ReadCall::Recv, WaitMode::BusyPoll);
    CHECK(busy.pass(true, 20, on) == 0);
    CHECK(busy.counters().calls == 1);
    CHECK(busy.counters().empty == 1);
    CHECK(calls == 0);
}

TEST_CASE("socket reader: oversize datagrams are skipped and counted, empty ones passed on", "[net][reader]") {
    const ReadCall call = GENERATE(ReadCall::Recv, ReadCall::Recvmmsg);
    const Endpoint tx = open_endpoint();
    const Endpoint s0 = open_endpoint();
    const std::vector<int> fds{s0.fd.get()};
    SocketReader reader(fds, call, WaitMode::BusyPoll);
    send_to(tx.fd.get(), s0, datagram(1, kMaxDatagram));     // the largest that fits
    send_to(tx.fd.get(), s0, datagram(2, kMaxDatagram + 1)); // one byte too long
    send_to(tx.fd.get(), s0, datagram(3, 0));                // empty: not "socket empty"
    send_to(tx.fd.get(), s0, datagram(4, 9));
    const std::vector<Got> got = read_all(reader, 3, false);
    REQUIRE(got.size() == 3);
    CHECK(got[0].bytes == datagram(1, kMaxDatagram));
    CHECK(got[1].bytes.empty());
    CHECK(got[2].bytes == datagram(4, 9));
    CHECK(got[0].received == 0); // not stamped
    CHECK(reader.counters().datagrams == 4);
    CHECK(reader.counters().oversize == 1);
}

TEST_CASE("socket reader: a recvmmsg batch outside 1-1024 is refused", "[net][reader]") {
    const Endpoint s0 = open_endpoint();
    const std::vector<int> fds{s0.fd.get()};
    CHECK_THROWS_AS(SocketReader(fds, ReadCall::Recvmmsg, WaitMode::BusyPoll, 0), std::invalid_argument);
    CHECK_THROWS_AS(SocketReader(fds, ReadCall::Recvmmsg, WaitMode::BusyPoll, 1025), std::invalid_argument);
    CHECK_NOTHROW(SocketReader(fds, ReadCall::Recvmmsg, WaitMode::Block, 1));
}

TEST_CASE("receiver: each read mode, both versions, line A faults repaired, every state equal",
          "[net][reader][loopback]") {
    struct Case {
        bool pipeline;
        ReadCall call;
        std::size_t batch;
        WaitMode wait;
        std::uint32_t shift; // groups and ports of its own
    };
    const Case c = GENERATE(Case{false, ReadCall::Recvmmsg, 32, WaitMode::BusyPoll, 8},
                            Case{false, ReadCall::Recv, 1, WaitMode::Block, 9},
                            Case{false, ReadCall::Recvmmsg, 4, WaitMode::Block, 10},
                            Case{true, ReadCall::Recvmmsg, 4, WaitMode::Block, 11},
                            Case{true, ReadCall::Recv, 1, WaitMode::Block, 12});
    INFO("Version " << (c.pipeline ? "B" : "A") << ", " << to_string(c.call) << " batch " << c.batch << ", "
                    << to_string(c.wait));
    const FeedFile feed = test::random_feed(60 + c.shift, 3'000);
    ReceiverConfig rc;
    rc.addresses = test::test_addresses(c.shift);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.start_timeout = 10'000'000'000;
    rc.max_run = 30'000'000'000;
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    rc.pipeline = c.pipeline;
    rc.pipeline_ring = 8;
    rc.read_call = c.call;
    rc.read_batch = c.batch;
    rc.wait = c.wait;
    const std::string times = (std::filesystem::temp_directory_path() /
                               ("nse-reader-times-" + std::to_string(::getpid()) + "-" + std::to_string(c.shift)))
                                  .string();
    rc.send_times = times;
    try {
        Receiver probe(rc);
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        SKIP("no loopback multicast on this machine");
    }
    SenderConfig sc;
    sc.addresses = test::test_addresses(c.shift);
    sc.send_times = times;
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 30'000;
    sc.faults_a.drop = 0.10;
    sc.faults_a.reorder = 0.05;
    sc.faults_a.duplicate = 0.05;
    sc.faults_a.seed = 9;
    sc.linger_heartbeats = 2;
    sc.linger_interval = 5'000'000;

    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();
    std::filesystem::remove(times);

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    CHECK(report.complete);
    CHECK(report.decode_errors == 0);
    CHECK(v.states_checked == feed.size());
    CHECK(v.ok());
    CHECK(report.applied_ns.count() == feed.size());
    CHECK(report.first_copy_ns.percentile(50) > 0);
    const ReadCounters& r = report.reads;
    if (c.pipeline) { // the receiving thread may take a last heartbeat the applying thread never sees
        CHECK(r.datagrams >= report.datagrams[0] + report.datagrams[1]);
    } else {
        CHECK(r.datagrams == report.datagrams[0] + report.datagrams[1]);
    }
    CHECK(r.oversize == 0);
    CHECK((r.waits > 0) == (c.wait == WaitMode::Block));
    CHECK(report.cpu_ns > 0);
}
