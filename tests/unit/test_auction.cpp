// The pre-open call auction: equilibrium price (with each tie-break) and allocation.

#include "auction/auction.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace nse;
using namespace nse::auction;

namespace {

Order buy(OrderId id, Price price, Qty qty, Jiffies time = 0) {
    return Order{id, Side::Buy, false, price, qty, time == 0 ? static_cast<Jiffies>(id) : time};
}
Order sell(OrderId id, Price price, Qty qty, Jiffies time = 0) {
    return Order{id, Side::Sell, false, price, qty, time == 0 ? static_cast<Jiffies>(id) : time};
}
Order market(OrderId id, Side side, Qty qty, Jiffies time = 0) {
    return Order{id, side, true, 0, qty, time == 0 ? static_cast<Jiffies>(id) : time};
}

bool same(const std::vector<Fill>& got, const std::vector<Fill>& want) {
    if (got.size() != want.size()) {
        return false;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i].buy != want[i].buy || got[i].sell != want[i].sell || got[i].qty != want[i].qty) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("auction: the price that trades the most shares wins") {
    // demand at 99/100/101 = 20/20/10, supply = 10/15/15 -> volume 10/15/10
    const std::vector<Order> book{buy(1, 101, 10), buy(2, 100, 10), sell(3, 99, 10), sell(4, 100, 5)};
    const auto e = find_equilibrium(book, 100);
    REQUIRE(e.has_value());
    CHECK(e->price == 100);
    CHECK(e->volume == 15);
    CHECK(e->imbalance == 5);
    CHECK(e->max_volume_tied == 1);
}

TEST_CASE("auction: no price when the book does not cross") {
    CHECK_FALSE(find_equilibrium({buy(1, 99, 10), sell(2, 100, 10)}, 100).has_value());
    CHECK_FALSE(find_equilibrium({buy(1, 99, 10)}, 100).has_value());
    CHECK_FALSE(find_equilibrium({}, 100).has_value());
}

TEST_CASE("auction: tie-break 1, the smallest unmatched quantity") {
    // volume is 10 at 100, 101 and 102; unmatched is 0 / 5 / 5
    const std::vector<Order> book{buy(1, 102, 10), sell(2, 100, 10), sell(3, 101, 5)};
    const auto e = find_equilibrium(book, 102);
    REQUIRE(e.has_value());
    CHECK(e->price == 100);
    CHECK(e->max_volume_tied == 3);
    CHECK(e->candidates_tied == 1);
}

TEST_CASE("auction: tie-break 2, closest to the previous close, or the close itself if midway") {
    // 100 and 102 both trade 10 with nothing unmatched
    const std::vector<Order> book{buy(1, 102, 10), sell(2, 100, 10)};
    const auto near_high = find_equilibrium(book, 105);
    REQUIRE(near_high.has_value());
    CHECK(near_high->price == 102);
    CHECK(near_high->candidates_tied == 2);
    CHECK_FALSE(near_high->prev_close_midway);

    const auto near_low = find_equilibrium(book, 90);
    REQUIRE(near_low.has_value());
    CHECK(near_low->price == 100);

    const auto midway = find_equilibrium(book, 101);
    REQUIRE(midway.has_value());
    CHECK(midway->price == 101);
    CHECK(midway->prev_close_midway);
}

TEST_CASE("auction: market orders count at every price") {
    const std::vector<Order> book{market(1, Side::Buy, 10), sell(2, 100, 4), sell(3, 101, 4)};
    const auto e = find_equilibrium(book, 100);
    REQUIRE(e.has_value());
    CHECK(e->price == 101);
    CHECK(e->volume == 8);
}

TEST_CASE("auction: only market orders on both sides trade at the previous close") {
    const auto e = find_equilibrium({market(1, Side::Buy, 5), market(2, Side::Sell, 3)}, 4'250);
    REQUIRE(e.has_value());
    CHECK(e->only_market_orders);
    CHECK(e->price == 4'250);
    CHECK(e->volume == 3);
}

TEST_CASE("auction allocation: better price first, then earlier time") {
    const std::vector<Order> book{buy(1, 101, 5, 10), buy(2, 102, 5, 20), buy(3, 101, 5, 5),
                                  sell(4, 100, 12)};
    const auto fills = allocate(book, 100, 12);
    CHECK(same(fills, {{2, 4, 5}, {3, 4, 5}, {1, 4, 2}}));
}

TEST_CASE("auction allocation: where market orders go") {
    // At 100: a market buy (earliest) and a limit buy at 100, against one sell of 15.
    const std::vector<Order> book{market(1, Side::Buy, 10, 1), buy(2, 100, 10, 2), sell(3, 100, 15, 3)};
    CHECK(same(allocate(book, 100, 15, MarketPriority::First), {{1, 3, 10}, {2, 3, 5}}));
    CHECK(same(allocate(book, 100, 15, MarketPriority::Last), {{2, 3, 10}, {1, 3, 5}}));
    CHECK(same(allocate(book, 100, 15, MarketPriority::AtPrice), {{1, 3, 10}, {2, 3, 5}}));
}

TEST_CASE("auction allocation: NSE's rule, market orders after every limit order") {
    // A limit buy at a better price than the auction price still goes before a market buy,
    // and a limit at the auction price entered later still goes first too.
    const std::vector<Order> book{market(1, Side::Buy, 5, 1), buy(2, 101, 5, 9), buy(3, 100, 5, 8),
                                  sell(4, 100, 12, 2), market(5, Side::Sell, 3, 1)};
    const auto e = find_equilibrium(book, 100);
    REQUIRE(e.has_value());
    REQUIRE(e->volume == 15);
    CHECK(same(allocate(book, e->price, e->volume),
               {{2, 4, 5}, {3, 4, 5}, {1, 4, 2}, {1, 5, 3}}));
}

TEST_CASE("auction allocation: stops at the volume and skips orders that refuse the price") {
    const std::vector<Order> book{buy(1, 100, 10), buy(2, 99, 10), sell(3, 100, 4), sell(4, 101, 10)};
    const auto fills = allocate(book, 100, 4);
    CHECK(same(fills, {{1, 3, 4}}));
}
