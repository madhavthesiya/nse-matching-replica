#pragma once

// When the sender sends each packet (Stage 4). Three modes, from the plan:
//   Max        as fast as possible: every packet is due at once
//   Rate       a fixed message rate: packet i is due at i / rate
//   RealTime   following the exchange timestamps, sped up by `speed`. Idle gaps longer
//              than `max_gap` are cut to `max_gap` (the sample has quiet minutes that
//              would only make a test wait), so bursts keep their real shape
// A schedule is a list of due times in nanoseconds from the start of sending.

#include "mtbt/messages.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace nse::net {

enum class PaceMode : std::uint8_t { Max, Rate, RealTime };

struct PaceConfig {
    PaceMode mode = PaceMode::Max;
    double rate = 1'000'000;            // Rate: messages per second
    double speed = 1.0;                 // RealTime: 2.0 = twice as fast as the exchange
    std::int64_t max_gap = 100'000'000; // RealTime: the longest idle gap kept, ns of exchange time
};

// times: each packet's exchange timestamp (ns), in send order, never decreasing.
std::vector<std::int64_t> schedule(std::span<const mtbt::Nanos> times, const PaceConfig& config);

} // namespace nse::net
