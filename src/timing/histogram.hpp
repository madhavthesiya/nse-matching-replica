#pragma once

// A fixed-size latency histogram (plan section 11), in the style of HdrHistogram:
// values below 128 are counted exactly; above that, each power of two is split into 64
// equal buckets, so a value's bucket is at most 1/64 (1.6%) wider than the value. Values
// up to 2^40 ticks (several minutes) fit; larger ones go in the last bucket. Recording is
// a few shifts and an increment, with no allocation after construction.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace nse::timing {

class Histogram {
public:
    static constexpr int kSubBits = 7;                 // 128 sub-buckets...
    static constexpr std::uint64_t kHalf = 1ULL << (kSubBits - 1); // ...64 used per power of two
    static constexpr int kMaxBits = 40;
    static constexpr std::size_t kBuckets = (kMaxBits - kSubBits + 2) * kHalf;

    static constexpr std::size_t bucket_of(std::uint64_t v) noexcept {
        if (v < 2 * kHalf) {
            return static_cast<std::size_t>(v);
        }
        const int shift = std::bit_width(v) - kSubBits; // >= 1
        const std::size_t b = static_cast<std::size_t>(shift) * kHalf + static_cast<std::size_t>(v >> shift);
        return b < kBuckets ? b : kBuckets - 1;
    }
    // The largest value that lands in bucket b.
    static constexpr std::uint64_t upper_of(std::size_t b) noexcept {
        if (b < 2 * kHalf) {
            return b;
        }
        const std::size_t shift = b / kHalf - 1;
        const std::uint64_t m = b - shift * kHalf; // in [64, 128)
        return ((m + 1) << shift) - 1;
    }

    void record(std::uint64_t v) noexcept {
        ++counts_[bucket_of(v)];
        ++total_;
        min_ = v < min_ ? v : min_;
        max_ = v > max_ ? v : max_;
        sum_ += v;
    }

    void merge(const Histogram& other) noexcept {
        for (std::size_t b = 0; b < kBuckets; ++b) {
            counts_[b] += other.counts_[b];
        }
        total_ += other.total_;
        min_ = other.min_ < min_ ? other.min_ : min_;
        max_ = other.max_ > max_ ? other.max_ : max_;
        sum_ += other.sum_;
    }

    // The value at percentile p (0 < p <= 100): the top of the bucket holding the
    // ceil(p% of count)-th smallest value, so it is never below the true value and at
    // most 1.6% above it. The exact maximum for p = 100.
    std::uint64_t percentile(double p) const noexcept {
        if (total_ == 0) {
            return 0;
        }
        if (p >= 100) {
            return max_;
        }
        auto rank = static_cast<std::uint64_t>(p / 100.0 * static_cast<double>(total_));
        if (static_cast<double>(rank) < p / 100.0 * static_cast<double>(total_)) {
            ++rank; // ceil
        }
        rank = rank == 0 ? 1 : rank;
        std::uint64_t seen = 0;
        for (std::size_t b = 0; b < kBuckets; ++b) {
            seen += counts_[b];
            if (seen >= rank) {
                const std::uint64_t top = upper_of(b);
                return top < max_ ? top : max_;
            }
        }
        return max_;
    }

    std::uint64_t count() const noexcept { return total_; }
    std::uint64_t min() const noexcept { return total_ == 0 ? 0 : min_; }
    std::uint64_t max() const noexcept { return max_; }
    double mean() const noexcept { return total_ == 0 ? 0 : static_cast<double>(sum_) / static_cast<double>(total_); }

private:
    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_ = 0;
    std::uint64_t min_ = ~0ULL;
    std::uint64_t max_ = 0;
    std::uint64_t sum_ = 0;
};

} // namespace nse::timing
