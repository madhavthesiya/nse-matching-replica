// The Stage 3 measuring tools: histogram, TSC timer, allocation counter.

#include "timing/alloc_counter.hpp"
#include "timing/histogram.hpp"
#include "timing/tsc.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <vector>

using nse::timing::AllocationScope;
using nse::timing::Histogram;

TEST_CASE("histogram: values below 128 are exact, larger ones within 1/64") {
    for (std::uint64_t v = 0; v < 128; ++v) {
        CHECK(Histogram::upper_of(Histogram::bucket_of(v)) == v);
    }
    std::uint64_t x = 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < 100'000; ++i) {
        x ^= x << 13; // xorshift: spread values over every power of two up to 2^40
        x ^= x >> 7;
        x ^= x << 17;
        const std::uint64_t v = (x >> 24) >> (x % 40);
        const std::uint64_t top = Histogram::upper_of(Histogram::bucket_of(v));
        REQUIRE(top >= v);
        REQUIRE(static_cast<double>(top - v) <= static_cast<double>(v) / 64.0);
    }
}

TEST_CASE("histogram: buckets are contiguous and increasing") {
    for (std::size_t b = 1; b < Histogram::kBuckets; ++b) {
        REQUIRE(Histogram::upper_of(b) > Histogram::upper_of(b - 1));
        REQUIRE(Histogram::bucket_of(Histogram::upper_of(b - 1) + 1) == b); // the next value starts bucket b
    }
}

TEST_CASE("histogram: percentiles of 1..1000") {
    Histogram h;
    for (std::uint64_t v = 1; v <= 1000; ++v) {
        h.record(v);
    }
    CHECK(h.count() == 1000);
    CHECK(h.min() == 1);
    CHECK(h.max() == 1000);
    CHECK(h.mean() == 500.5);
    const auto near = [](std::uint64_t got, std::uint64_t want) {
        return got >= want && static_cast<double>(got - want) <= static_cast<double>(want) / 64.0;
    };
    CHECK(near(h.percentile(50), 500));
    CHECK(near(h.percentile(90), 900));
    CHECK(near(h.percentile(99), 990));
    CHECK(near(h.percentile(99.9), 999));
    CHECK(h.percentile(100) == 1000);
}

TEST_CASE("histogram: merge adds counts, keeps min and max; huge values are clamped") {
    Histogram a;
    Histogram b;
    a.record(10);
    b.record(5);
    b.record(1ULL << 50);
    a.merge(b);
    CHECK(a.count() == 3);
    CHECK(a.min() == 5);
    CHECK(a.max() == (1ULL << 50));
    CHECK(a.percentile(100) == (1ULL << 50));
    CHECK(Histogram::bucket_of(~0ULL) == Histogram::kBuckets - 1);
}

TEST_CASE("tsc: calibration gives a plausible rate and a small overhead") {
    const auto c = nse::timing::calibrate(std::chrono::milliseconds(50));
    INFO("ticks per ns " << c.ticks_per_ns << ", overhead " << c.overhead_min << "/" << c.overhead_median);
    CHECK(c.ticks_per_ns > 0.5); // the TSC runs at the CPU's nominal clock: 0.5 to 6 GHz
    CHECK(c.ticks_per_ns < 6.0);
    CHECK(c.overhead_min <= c.overhead_median);
    CHECK(c.overhead_median < 10'000);
    const std::uint64_t t0 = nse::timing::start();
    const std::uint64_t t1 = nse::timing::stop();
    CHECK(t1 >= t0);
}

TEST_CASE("allocation counter: counts operator new only inside the scope") {
    {
        const AllocationScope none;
        volatile int x = 1;
        x = x + 1;
        CHECK(none.count() == 0);
    }
    std::vector<int> v;
    {
        const AllocationScope scope;
        v.reserve(100);                         // one allocation
        auto p = std::make_unique<double>(1.0); // and another
        CHECK(scope.count() == 2);
    }
    auto outside = std::make_unique<int>(3); // not counted: the scope has ended
    const AllocationScope after;
    CHECK(after.count() == 0);
}
