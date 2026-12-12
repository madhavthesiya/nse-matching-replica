#pragma once

// The CPU's time-stamp counter (TSC), for timing single events (plan section 11).
//
// The TSC ticks at a constant rate whatever the core's clock speed (constant_tsc,
// nonstop_tsc: scripts/machine_info.sh records both), so a difference of two reads is
// wall-clock time once the rate is known. calibrate() measures the rate against
// steady_clock, and the cost of a start()/stop() pair itself, which every per-event
// number includes.
//
// Ordering: the CPU may run instructions out of order around a plain rdtsc.
//   start(): lfence, rdtsc, lfence: earlier work has finished, later work has not begun.
//   stop():  rdtscp (waits for earlier work), lfence: later work has not begun.

#include <chrono>
#include <cstdint>
#include <x86intrin.h>

namespace nse::timing {

static_assert(sizeof(void*) == 8, "x86-64 only: the timer reads the TSC");

inline std::uint64_t start() noexcept {
    _mm_lfence();
    const std::uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}

inline std::uint64_t stop() noexcept {
    unsigned aux = 0;
    const std::uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}

struct Calibration {
    double ticks_per_ns = 0;            // TSC rate
    std::uint64_t overhead_min = 0;     // start() then stop() with nothing between, in ticks
    std::uint64_t overhead_median = 0;

    double to_ns(std::uint64_t ticks) const { return static_cast<double>(ticks) / ticks_per_ns; }
};

// Takes about `window` of wall time.
Calibration calibrate(std::chrono::milliseconds window = std::chrono::milliseconds(200));

} // namespace nse::timing
