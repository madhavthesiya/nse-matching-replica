// OrderIndex (src/matching/order_index.hpp) against std::unordered_map: random
// inserts, erases, finds and clears must give the same answers.

#include "matching/order_index.hpp"
#include "timing/alloc_counter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

using nse::OrderIndex;

namespace {

struct Item {
    std::uint64_t id = 0;
};

} // namespace

TEST_CASE("order index: basic insert, find, erase", "[order_index]") {
    OrderIndex<Item> index;
    CHECK(index.find(7) == nullptr);
    CHECK_FALSE(index.erase(7));
    Item a{7}, b{8};
    index.insert(7, &a);
    index.insert(8, &b);
    CHECK(index.size() == 2);
    CHECK(index.find(7) == &a);
    CHECK(index.find(8) == &b);
    CHECK(index.contains(8));
    CHECK_FALSE(index.contains(9));
    CHECK(index.erase(7));
    CHECK_FALSE(index.erase(7));
    CHECK(index.find(7) == nullptr);
    CHECK(index.find(8) == &b);
    CHECK(index.size() == 1);
}

TEST_CASE("order index: an ID of 0 is an ordinary key", "[order_index]") {
    OrderIndex<Item> index;
    Item zero{0};
    index.insert(0, &zero);
    CHECK(index.find(0) == &zero);
    CHECK(index.erase(0));
    CHECK(index.find(0) == nullptr);
}

TEST_CASE("order index: random operations match std::unordered_map", "[order_index]") {
    std::mt19937_64 rng(20261212);
    OrderIndex<Item> index;
    std::unordered_map<std::uint64_t, Item*> model;
    std::vector<Item> items(4096);
    // IDs like NSE's: a large base and a narrow, mostly consecutive range, so many
    // IDs share probe runs and erases must shift entries back correctly.
    const std::uint64_t base = 1'000'000'000'008'335ULL;
    for (int step = 0; step < 200'000; ++step) {
        const std::uint64_t id = base + rng() % 3000;
        switch (rng() % 10) {
        case 0: case 1: case 2: case 3: { // insert if absent
            if (!model.contains(id)) {
                Item* p = &items[id % items.size()];
                index.insert(id, p);
                model.emplace(id, p);
            }
            break;
        }
        case 4: case 5: case 6: // erase
            REQUIRE(index.erase(id) == (model.erase(id) == 1));
            break;
        case 7: case 8: { // find
            const auto it = model.find(id);
            REQUIRE(index.find(id) == (it == model.end() ? nullptr : it->second));
            break;
        }
        default:
            if (rng() % 2000 == 0) {
                index.clear();
                model.clear();
            }
            break;
        }
        REQUIRE(index.size() == model.size());
        REQUIRE(index.size() * 2 <= index.capacity());
    }
    // Every entry is still reachable from its home slot.
    for (const auto& [id, p] : model) {
        REQUIRE(index.find(id) == p);
    }
}

TEST_CASE("order index: after clear, refilling to the old size allocates nothing", "[order_index]") {
    OrderIndex<Item> index;
    Item item;
    for (std::uint64_t id = 0; id < 10'000; ++id) {
        index.insert(id, &item);
    }
    const std::size_t capacity = index.capacity();
    index.clear();
    CHECK(index.size() == 0);
    CHECK(index.find(5) == nullptr);
    std::size_t allocations = 0;
    {
        const nse::timing::AllocationScope scope;
        for (std::uint64_t id = 50'000; id < 60'000; ++id) {
            index.insert(id, &item);
        }
        allocations = scope.count();
    }
    CHECK(allocations == 0);
    CHECK(index.capacity() == capacity);
}

TEST_CASE("order index: prefetch is only a hint", "[order_index]") {
    OrderIndex<Item> index;
    index.prefetch(42); // empty table: nothing to touch
    Item a{1};
    index.insert(1, &a);
    for (std::uint64_t id = 0; id < 100; ++id) {
        index.prefetch(id);
    }
    CHECK(index.size() == 1);
    CHECK(index.find(1) == &a);
    CHECK(index.find(42) == nullptr);
}
