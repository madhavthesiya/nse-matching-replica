// Platform and design assumptions the rest of the project relies on.
// If one of these fails on a new machine or compiler, stop: something
// basic about the plan is wrong there.

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstdint>
#include <limits>

// Prices are int64 paise, quantities int64 shares (plan section 6).
static_assert(sizeof(std::int64_t) == 8);

// The NSE historical files are text, so byte order doesn't matter for parsing,
// but the optional MTBT feed (extension B) and binary event files do assume this.
static_assert(std::endian::native == std::endian::little,
              "binary event files assume a little-endian host");

TEST_CASE("price x quantity fits in int64 with large headroom", "[assumptions]") {
    // Generous upper bounds: Rs 10 lakh per share (1e8 paise), 1e8 shares in one order.
    constexpr std::int64_t max_price_paise = 100'000'000;
    constexpr std::int64_t max_qty = 100'000'000;
    REQUIRE(max_price_paise <= std::numeric_limits<std::int64_t>::max() / max_qty);
}

TEST_CASE("jiffy timestamps fit in int64", "[assumptions]") {
    // 65,536 jiffies per second since 1980; even 200 years is far below the int64 limit.
    constexpr std::int64_t jiffies_per_second = 65'536;
    constexpr std::int64_t seconds_200_years = 200LL * 366 * 24 * 3600;
    REQUIRE(seconds_200_years <= std::numeric_limits<std::int64_t>::max() / jiffies_per_second);
}
