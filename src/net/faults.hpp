#pragma once

// Fault injection for the sender (Stage 4): what happens to each packet on one line.
//
// Decisions come from a seeded splitmix64 generator, one per line, so a run can be repeated
// exactly, and every fault is reported to the caller, which logs it. Faults:
//   drop       the packet is not sent, independently with probability `drop`
//   burst      with probability `burst_start`, this packet and the next burst_length - 1 on
//              the line are dropped: real networks lose packets in clumps
//   duplicate  the packet is sent twice
//   reorder    the packet is held back and sent after the next `reorder_depth` packets
// Line B gets its own generator (a different seed), so the two lines lose different packets
// unless the rates are high enough for both to lose the same one: that is when tick
// recovery is needed.

#include <cstdint>

namespace nse::net {

struct FaultConfig {
    double drop = 0;          // 0..1
    double burst_start = 0;   // 0..1
    int burst_length = 0;     // packets per burst, >= 1 when burst_start > 0
    double duplicate = 0;     // 0..1
    double reorder = 0;       // 0..1
    int reorder_depth = 3;    // how many later packets overtake a reordered one
    std::uint64_t seed = 1;

    bool any() const { return drop > 0 || burst_start > 0 || duplicate > 0 || reorder > 0; }
};

enum class Fault : std::uint8_t { None, Drop, BurstDrop, Duplicate, Reorder };

const char* to_string(Fault fault) noexcept;

class FaultInjector {
public:
    explicit FaultInjector(const FaultConfig& config);

    // What to do with the next packet on this line.
    Fault next() noexcept;

    const FaultConfig& config() const noexcept { return config_; }

private:
    double uniform() noexcept; // [0, 1)

    FaultConfig config_;
    std::uint64_t state_;
    int burst_left_ = 0;
};

} // namespace nse::net
