// SpscRing (net/spsc_ring.hpp): single-thread behaviour, then two threads hammering a small
// ring so it is full and empty often. Run under ThreadSanitizer too (preset tsan): on x86 a
// missing release/acquire is invisible to an ordinary test, but TSan reports it as a race.

#include "net/spsc_ring.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <stdexcept>
#include <thread>

using nse::net::SpscRing;

namespace {

struct Item {
    std::uint64_t seq;
    std::uint64_t check; // a function of seq: a torn or stale slot shows up as a mismatch
};

std::uint64_t check_of(std::uint64_t seq) { return seq * 0x9E3779B97F4A7C15ULL ^ (seq >> 7); }

// The producer pushes 0..n-1; the consumer must see exactly that sequence.
template <typename Ring>
void hammer(Ring& ring, std::uint64_t n) {
    std::uint64_t bad = 0;
    std::uint64_t got = 0;
    std::thread consumer([&] {
        while (got < n) {
            if (const Item* item = ring.front()) {
                if (item->seq != got || item->check != check_of(got)) {
                    ++bad;
                }
                ++got;
                ring.pop();
            }
        }
    });
    for (std::uint64_t i = 0; i < n; ++i) {
        while (!ring.try_push(Item{i, check_of(i)})) {
        }
    }
    consumer.join();
    CHECK(got == n);
    CHECK(bad == 0);
    CHECK(ring.front() == nullptr);
}

} // namespace

TEST_CASE("spsc ring: the capacity is a power of two, at least 2", "[spsc]") {
    CHECK_THROWS_AS(SpscRing<Item>(0), std::invalid_argument);
    CHECK_THROWS_AS(SpscRing<Item>(1), std::invalid_argument);
    CHECK_THROWS_AS(SpscRing<Item>(3), std::invalid_argument);
    CHECK_THROWS_AS(SpscRing<Item>(1000), std::invalid_argument);
    CHECK(SpscRing<Item>(2).capacity() == 2);
    CHECK(SpscRing<Item>(1024).capacity() == 1024);
}

TEST_CASE("spsc ring: one thread: full, empty, order, wrap-around", "[spsc]") {
    SpscRing<Item> ring(4);
    CHECK(ring.front() == nullptr);
    for (std::uint64_t i = 0; i < 4; ++i) {
        CHECK(ring.try_push(Item{i, check_of(i)}));
    }
    CHECK_FALSE(ring.try_push(Item{99, 0})); // full: nothing written
    CHECK(ring.size_approx() == 4);
    for (std::uint64_t i = 0; i < 4; ++i) {
        const Item* item = ring.front();
        REQUIRE(item != nullptr);
        CHECK(item->seq == i);
        CHECK(ring.front() == item); // front() does not consume
        ring.pop();
    }
    CHECK(ring.front() == nullptr);
    CHECK(ring.size_approx() == 0);

    // Many laps of the slots, at every fill level from 1 to the capacity.
    std::uint64_t next_in = 0;
    std::uint64_t next_out = 0;
    for (int lap = 0; lap < 1'000; ++lap) {
        const int batch = 1 + lap % 4;
        for (int k = 0; k < batch; ++k) {
            REQUIRE(ring.try_push(Item{next_in, check_of(next_in)}));
            ++next_in;
        }
        for (int k = 0; k < batch; ++k) {
            const Item* item = ring.front();
            REQUIRE(item != nullptr);
            CHECK(item->seq == next_out);
            CHECK(item->check == check_of(next_out));
            ring.pop();
            ++next_out;
        }
    }
    CHECK(ring.front() == nullptr);
}

TEST_CASE("spsc ring: two threads, a small ring, every layout", "[spsc]") {
    // Small rings: full and empty thousands of times, so both slow paths run.
    constexpr std::uint64_t kItems = 300'000;
    SECTION("cache-line padded, cached indices (the default)") {
        SpscRing<Item> ring(8);
        hammer(ring, kItems);
    }
    SECTION("128-byte padding") {
        SpscRing<Item, 128> ring(8);
        hammer(ring, kItems);
    }
    SECTION("one shared line, indices read every time") {
        SpscRing<Item, 8, false> ring(8);
        hammer(ring, kItems);
    }
    SECTION("capacity 2: every other push finds it full") {
        SpscRing<Item> ring(2);
        hammer(ring, kItems / 3);
    }
}
