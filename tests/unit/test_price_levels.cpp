// PriceLevels (src/matching/price_levels.hpp) against std::map: random adds, finds
// and erases on both sides must keep the same levels, best first.

#include "matching/price_levels.hpp"
#include "timing/alloc_counter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <map>
#include <random>
#include <vector>

using namespace nse;

namespace {

struct DummyOrder {};
using Levels = PriceLevels<DummyOrder>;

// Levels best first, as prices.
std::vector<Price> prices(const Levels& levels) {
    std::vector<Price> out;
    for (std::size_t i = 0; i < levels.size(); ++i) {
        out.push_back(levels.level(i).price);
    }
    return out;
}

} // namespace

TEST_CASE("price levels: bids are highest first, asks lowest first", "[price_levels]") {
    Levels bids(Side::Buy);
    Levels asks(Side::Sell);
    for (const Price p : {10'000, 10'010, 9'990, 10'005}) {
        bids.find_or_add(p);
        asks.find_or_add(p);
    }
    CHECK(prices(bids) == std::vector<Price>{10'010, 10'005, 10'000, 9'990});
    CHECK(prices(asks) == std::vector<Price>{9'990, 10'000, 10'005, 10'010});
    CHECK(bids.best().price == 10'010);
    CHECK(asks.best().price == 9'990);
}

TEST_CASE("price levels: find_or_add returns the existing level", "[price_levels]") {
    Levels bids(Side::Buy);
    Levels::Level& a = bids.find_or_add(10'000);
    a.total_qty = 7;
    CHECK(&bids.find_or_add(10'000) == &a);
    CHECK(bids.find_or_add(10'000).total_qty == 7);
    CHECK(bids.size() == 1);
    CHECK(bids.find(10'005) == nullptr);
}

TEST_CASE("price levels: levels never move when others come and go", "[price_levels]") {
    Levels asks(Side::Sell);
    Levels::Level& kept = asks.find_or_add(10'000);
    for (Price p = 5; p < 5'000; p += 5) {
        asks.find_or_add(p); // all better than 10000: inserted after it in the array
    }
    for (Price p = 5; p < 5'000; p += 10) {
        asks.erase(*asks.find(p));
    }
    CHECK(asks.find(10'000) == &kept);
    CHECK(kept.price == 10'000);
}

TEST_CASE("price levels: random operations match std::map on both sides", "[price_levels]") {
    std::mt19937_64 rng(20261213);
    for (const Side side : {Side::Buy, Side::Sell}) {
        Levels levels(side);
        // Best first, like the book: highest bid, lowest ask.
        std::map<Price, Levels::Level*, std::function<bool(Price, Price)>> model(
            side == Side::Buy ? std::function<bool(Price, Price)>(std::greater<>())
                              : std::function<bool(Price, Price)>(std::less<>()));
        for (int step = 0; step < 50'000; ++step) {
            const Price p = 9'000 + 5 * static_cast<Price>(rng() % 400);
            switch (rng() % 6) {
            case 0: case 1: { // add
                Levels::Level& l = levels.find_or_add(p);
                const auto [it, added] = model.emplace(p, &l);
                REQUIRE(it->second == &l);
                REQUIRE(l.price == p);
                (void)added;
                break;
            }
            case 2: case 3: { // erase, if present
                Levels::Level* l = levels.find(p);
                REQUIRE((l != nullptr) == model.contains(p));
                if (l != nullptr) {
                    levels.erase(*l);
                    model.erase(p);
                }
                break;
            }
            case 4: // take the best, as matching does
                if (!model.empty()) {
                    REQUIRE(&levels.best() == model.begin()->second);
                    levels.pop_best();
                    model.erase(model.begin());
                }
                break;
            default:
                if (rng() % 1000 == 0) {
                    levels.clear();
                    model.clear();
                }
                break;
            }
            REQUIRE(levels.size() == model.size());
            REQUIRE(levels.empty() == model.empty());
        }
        std::size_t i = 0;
        for (const auto& [price, level] : model) {
            REQUIRE(&levels.level(i) == level);
            REQUIRE(level->price == price);
            ++i;
        }
    }
}

TEST_CASE("price levels: after clear, regrowing to the old size allocates nothing", "[price_levels]") {
    Levels bids(Side::Buy);
    for (Price p = 5; p <= 5'000; p += 5) {
        bids.find_or_add(p);
    }
    bids.clear();
    CHECK(bids.empty());
    std::size_t allocations = 0;
    {
        const timing::AllocationScope scope;
        for (Price p = 5'000; p > 0; p -= 5) {
            bids.find_or_add(p);
        }
        allocations = scope.count();
    }
    CHECK(allocations == 0);
    CHECK(bids.size() == 1'000);
}
