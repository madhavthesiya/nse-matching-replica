#pragma once

// The feed sender (Stage 4): puts a feed file on the wire the way the exchange does, in
// NSE's MTBT format. Every data packet goes out twice, on line A and on line B; line B is
// held back by a fixed delay, so a receiver that loses a packet on A finds it on B a little
// later (spec: two lines, active-active, one delayed).
//
// The sender follows a schedule (net/pacer.hpp). Each line has its own fault injector
// (net/faults.hpp); faults apply to data packets only. A stream that has been quiet for a
// while gets a heartbeat on both lines carrying its last sequence number, and after the
// last packet every stream gets a few "linger" heartbeats, so a receiver can tell that the
// tail of a stream went missing.
//
// When a send-time table is given (net/send_times.hpp), the sender writes the time it took
// each packet off the schedule, just before sending it on line A, for latency measurement.

#include "net/faults.hpp"
#include "net/feed_file.hpp"
#include "net/pacer.hpp"
#include "net/recovery_server.hpp"
#include "net/udp.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nse::net {

struct SenderConfig {
    FeedAddresses addresses;
    PaceConfig pace;
    std::int64_t line_b_delay = 200'000;      // ns after line A sent the same packet
    FaultConfig faults_a;                     // default: none
    FaultConfig faults_b;
    std::int64_t heartbeat_idle = 100'000'000; // ns of quiet before a stream gets a heartbeat
    int linger_heartbeats = 5;
    std::int64_t linger_interval = 20'000'000; // ns between linger rounds
    std::string send_times;                   // path of the send-time table; empty: none
    // Told what each stream has published (on line A, whether or not a fault ate it), so it
    // resends only what the lines have carried. Optional.
    RecoveryServer* recovery = nullptr;
};

struct FaultRecord {
    Line line = Line::A;
    std::int16_t stream = 0;
    std::int32_t seq = 0;
    Fault fault = Fault::None;
};

struct LineStats {
    std::size_t sent = 0;          // data packets that left (a duplicate counts twice)
    std::size_t dropped = 0;       // single drops
    std::size_t burst_dropped = 0; // packets lost in bursts
    std::size_t duplicated = 0;
    std::size_t reordered = 0;
    std::size_t send_errors = 0;   // sendto failed: the packet is lost
    std::size_t heartbeats = 0;
};

struct SenderStats {
    LineStats line[2];
    std::size_t packets = 0;      // data packets in the feed
    std::int64_t elapsed_ns = 0;  // first send to last data send
    std::int64_t max_late_ns = 0; // the latest a line A send left after its due time
                                  // (meaningless at full speed: everything is due at once)
    std::int64_t total_late_ns = 0;
    std::vector<FaultRecord> faults; // every fault, in the order it happened
};

SenderStats run_sender(const FeedFile& feed, const SenderConfig& config);

} // namespace nse::net
