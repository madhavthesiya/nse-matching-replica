// The sender and receiver talking over real UDP multicast on the loopback interface
// (Stage 4). Uses its own groups and ports (net_test_util.hpp), so it does not meet a feed
// run by hand. If this machine cannot do loopback multicast, the tests are skipped, saying so.

#include "mtbt/codec.hpp"
#include "net/feed_file.hpp"
#include "net/receiver.hpp"
#include "net/sender.hpp"
#include "net/verify.hpp"
#include "net_test_util.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace nse;
using namespace nse::net;

namespace {

using test::kStreams;
using test::random_feed;
using test::stream_of_token;
using test::test_addresses;

struct Run {
    ReceiverReport report;
    VerifyResult verify;
    SenderStats sent;
};

// Runs a receiver on a thread and the sender here. nullopt if multicast is unavailable.
std::optional<Run> run(const FeedFile& feed, const SenderConfig& sender_config, std::int64_t idle_exit) {
    const std::string times =
        (std::filesystem::temp_directory_path() / ("nse-loopback-times-" + std::to_string(::getpid()))).string();
    ReceiverConfig rc;
    rc.addresses = test_addresses();
    rc.stream_of_token = stream_of_token();
    rc.record_states = true;
    rc.idle_exit = idle_exit;
    rc.start_timeout = 10'000'000'000;
    rc.max_run = 30'000'000'000; // a broken run fails instead of hanging
    rc.send_times = times;
    rc.expect_last_seq.assign(kStreams + 1, 0);
    for (std::int16_t s = 1; s <= kStreams; ++s) {
        rc.expect_last_seq[static_cast<std::size_t>(s)] = feed.last_seq(s);
    }
    std::optional<Receiver> receiver;
    try {
        receiver.emplace(rc);
    } catch (const std::exception& e) {
        WARN("loopback multicast unavailable: " << e.what());
        return std::nullopt;
    }
    Run r;
    std::thread rx([&] { r.report = receiver->run(); });
    SenderConfig sc = sender_config;
    sc.addresses = test_addresses();
    sc.send_times = times;
    try {
        r.sent = run_sender(feed, sc);
    } catch (...) {
        rx.join();
        throw;
    }
    rx.join();
    std::filesystem::remove(times);
    r.verify = verify_run(feed, rc.stream_of_token, r.report, receiver->book());
    return r;
}

} // namespace

TEST_CASE("loopback: line A faults are repaired by line B", "[net][loopback]") {
    const FeedFile feed = random_feed(11, 3'000);
    SenderConfig sc;
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000; // gentle: the test must not depend on a fast machine
    sc.faults_a.drop = 0.10;
    sc.faults_a.burst_start = 0.005;
    sc.faults_a.burst_length = 8;
    sc.faults_a.duplicate = 0.05;
    sc.faults_a.reorder = 0.05;
    sc.faults_a.seed = 5;
    sc.linger_heartbeats = 2;
    sc.linger_interval = 5'000'000;
    const std::optional<Run> r = run(feed, sc, 2'000'000'000);
    if (!r) {
        SKIP("no loopback multicast on this machine");
    }
    INFO("kernel drops A " << r->report.kernel_drops[0] << ", B " << r->report.kernel_drops[1]);
    CHECK(r->sent.line[0].dropped > 0);
    CHECK(r->sent.line[0].reordered > 0);
    CHECK(r->report.complete);
    CHECK(r->report.decode_errors == 0);
    CHECK(r->verify.states_checked == feed.size());
    CHECK(r->verify.ok());
    CHECK(r->report.applied_ns.count() == feed.size()); // every message's latency was measured
    std::size_t held = 0;
    for (std::size_t s = 1; s < r->report.streams.size(); ++s) {
        held += r->report.streams[s].sequencer.held;
    }
    CHECK(held > 0); // A's losses really were repaired out of order
}

TEST_CASE("loopback: a message lost on both lines leaves its stream stuck, and says so", "[net][loopback]") {
    const FeedFile feed = random_feed(12, 2'000);
    SenderConfig sc;
    sc.pace.mode = PaceMode::Rate;
    sc.pace.rate = 20'000;
    sc.faults_a.drop = 0.2;
    sc.faults_a.seed = 1;
    sc.faults_b.drop = 0.2;
    sc.faults_b.seed = 2;
    sc.linger_heartbeats = 2;
    sc.linger_interval = 5'000'000;
    const std::optional<Run> r = run(feed, sc, 300'000'000);
    if (!r) {
        SKIP("no loopback multicast on this machine");
    }
    CHECK_FALSE(r->report.complete);
    bool stuck = false;
    for (std::size_t s = 1; s < r->report.streams.size(); ++s) {
        stuck = stuck || r->report.streams[s].gap_open;
    }
    CHECK(stuck);
    // What was applied is still right: no mismatches, only messages missing.
    CHECK(r->verify.state_mismatches == 0);
    CHECK(r->verify.states_missing > 0);
}
