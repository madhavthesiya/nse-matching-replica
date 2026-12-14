// The receiver's Version B (config.pipeline): a receiving thread hands datagrams to the
// applying thread through an SPSC ring. The same end-to-end checks as Version A, over real
// loopback multicast, on groups and ports of their own. Run under ThreadSanitizer too.

#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/recovery_server.hpp"
#include "net/sender.hpp"
#include "net/verify.hpp"
#include "net_test_util.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

ReceiverConfig pipeline_config(const FeedFile& feed, std::uint32_t shift) {
    ReceiverConfig rc;
    rc.addresses = test::test_addresses(shift);
    rc.stream_of_token = test::stream_of_token();
    rc.record_states = true;
    rc.idle_exit = 2'000'000'000;
    rc.start_timeout = 10'000'000'000;
    rc.max_run = 30'000'000'000;
    rc.expect_last_seq = {0, feed.last_seq(1), feed.last_seq(2)};
    rc.pipeline = true;
    return rc;
}

bool multicast_ok(const ReceiverConfig& rc) {
    try {
        Receiver probe(rc);
        return true;
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        return false;
    }
}

std::vector<int> allowed_cpus() {
    cpu_set_t set;
    CPU_ZERO(&set);
    std::vector<int> cpus;
    if (pthread_getaffinity_np(pthread_self(), sizeof set, &set) == 0) {
        for (int c = 0; c < CPU_SETSIZE; ++c) {
            if (CPU_ISSET(static_cast<std::size_t>(c), &set)) {
                cpus.push_back(c);
            }
        }
    }
    return cpus;
}

} // namespace

TEST_CASE("Version B: line A faults repaired, every state equal, threads pinned and released",
          "[net][pipeline][loopback]") {
    const FeedFile feed = test::random_feed(51, 4'000);
    const std::string times =
        (std::filesystem::temp_directory_path() / ("nse-pipeline-times-" + std::to_string(::getpid()))).string();
    ReceiverConfig rc = pipeline_config(feed, 5);
    if (!multicast_ok(rc)) {
        SKIP("no loopback multicast on this machine");
    }
    rc.send_times = times;
    rc.pipeline_ring = 8; // small: the receiving thread finds it full now and then
    const std::vector<int> cpus = allowed_cpus();
    if (cpus.size() >= 2) {
        rc.rx_cpu = cpus[0];
        rc.apply_cpu = cpus[1];
    }
    SenderConfig sc;
    sc.addresses = test::test_addresses(5);
    sc.send_times = times;
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.faults_a.drop = 0.10;
    sc.faults_a.reorder = 0.05;
    sc.faults_a.duplicate = 0.05;
    sc.faults_a.seed = 3;
    sc.linger_heartbeats = 2;
    sc.linger_interval = 5'000'000;

    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();
    std::filesystem::remove(times);

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    INFO("ring full " << report.ring_full << ", kernel drops " << report.kernel_drops[0] << "/"
                      << report.kernel_drops[1]);
    CHECK(report.complete);
    CHECK(report.decode_errors == 0);
    CHECK(v.states_checked == feed.size());
    CHECK(v.ok());
    CHECK(report.applied_ns.count() == feed.size());
    CHECK(report.first_copy_ns.percentile(50) > 0); // stamped by the receiving thread
    CHECK(allowed_cpus() == cpus);                   // the caller's CPU set is back
    if (cpus.size() >= 2) {
        CHECK(report.rx_cpus == 1);
    }
}

TEST_CASE("Version B: pinning only the applying thread leaves the receiving thread floating",
          "[net][pipeline][loopback]") {
    // A thread inherits its creator's CPU set. If the caller were pinned before the receiving
    // thread started, both busy-polling threads would share the caller's one CPU.
    const std::vector<int> cpus = allowed_cpus();
    if (cpus.size() < 2) {
        SKIP("needs at least 2 CPUs");
    }
    const FeedFile feed = test::random_feed(54, 1'000);
    ReceiverConfig rc = pipeline_config(feed, 7);
    if (!multicast_ok(rc)) {
        SKIP("no loopback multicast on this machine");
    }
    rc.apply_cpu = cpus[1];
    SenderConfig sc;
    sc.addresses = test::test_addresses(7);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.linger_heartbeats = 2;
    sc.linger_interval = 5'000'000;

    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();

    CHECK(report.complete);
    CHECK(report.rx_cpus == static_cast<int>(cpus.size()));
    CHECK(allowed_cpus() == cpus);
}

TEST_CASE("Version B: tick recovery and snapshots run on the applying thread", "[net][pipeline][loopback]") {
    const FeedFile feed = test::random_feed(52, 8'000);
    ReceiverConfig rc = pipeline_config(feed, 6);
    if (!multicast_ok(rc)) {
        SKIP("no loopback multicast on this machine");
    }
    RecoveryServer server(feed, "127.0.0.1", 0, RecoveryLimits{}, 1'000'000);
    server.start();
    rc.recovery_port = server.port();
    rc.snapshot_behind = 500;
    SenderConfig sc;
    sc.addresses = test::test_addresses(6);
    sc.send_times.clear();
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.faults_a.drop = 0.05;
    sc.faults_a.burst_start = 0.0005;
    sc.faults_a.burst_length = 800;
    sc.faults_a.seed = 4;
    sc.faults_b.drop = 0.05;
    sc.faults_b.burst_start = 0.0005;
    sc.faults_b.burst_length = 800;
    sc.faults_b.seed = 5;
    sc.linger_heartbeats = 3;
    sc.linger_interval = 5'000'000;
    sc.recovery = &server;

    Receiver receiver(rc);
    std::thread tx([&] { run_sender(feed, sc); });
    const ReceiverReport report = receiver.run();
    tx.join();

    const VerifyResult v = verify_run(feed, rc.stream_of_token, report, receiver.book());
    std::size_t requests = 0;
    for (std::size_t s = 1; s < report.streams.size(); ++s) {
        requests += report.streams[s].recovery.requests;
    }
    INFO("requests " << requests << ", skipped " << v.states_skipped << ", missing " << v.states_missing);
    CHECK(requests > 0);
    CHECK(report.complete);
    CHECK(v.ok());
}

TEST_CASE("Version B: a CPU that does not exist is refused, and no thread is left behind", "[net][pipeline]") {
    const FeedFile feed = test::random_feed(53, 100);
    ReceiverConfig rc = pipeline_config(feed, 5);
    if (!multicast_ok(rc)) {
        SKIP("no loopback multicast on this machine");
    }
    rc.rx_cpu = CPU_SETSIZE + 1;
    {
        Receiver receiver(rc);
        CHECK_THROWS_AS(receiver.run(), std::invalid_argument); // the thread was started, then joined
    }
    rc.rx_cpu = -1;
    rc.apply_cpu = CPU_SETSIZE + 1;
    Receiver receiver(rc);
    CHECK_THROWS_AS(receiver.run(), std::invalid_argument);
}
