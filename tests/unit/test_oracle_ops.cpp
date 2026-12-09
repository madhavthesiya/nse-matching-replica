// OrderBook's oracle operations: change the book without matching or events.

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

using namespace nse;
using R = OrderBook::OracleResult;
using Book = std::vector<RestingOrder>;

namespace {

struct Fixture {
    EventRecorder rec;
    OrderBook book{rec, 5};
};

} // namespace

TEST_CASE("insert_resting places orders at the back without matching or events", "[oracle]") {
    Fixture f;
    CHECK(f.book.insert_resting(1, Side::Buy, 10'000, 10) == R::Ok);
    CHECK(f.book.insert_resting(2, Side::Buy, 10'000, 5) == R::Ok);
    CHECK(f.book.insert_resting(3, Side::Sell, 10'005, 7) == R::Ok);
    CHECK(f.rec.events.empty());
    CHECK(f.book.snapshot() == Book{{Side::Buy, 10'000, 1, 10},
                                    {Side::Buy, 10'000, 2, 5},
                                    {Side::Sell, 10'005, 3, 7}});
    std::string why;
    CHECK(f.book.check_invariants(&why));
}

TEST_CASE("insert_resting refuses anything that would break the book", "[oracle]") {
    Fixture f;
    REQUIRE(f.book.insert_resting(1, Side::Sell, 10'005, 7) == R::Ok);
    CHECK(f.book.insert_resting(2, Side::Buy, 10'005, 1) == R::WouldCross); // equal price crosses
    CHECK(f.book.insert_resting(2, Side::Buy, 10'010, 1) == R::WouldCross);
    CHECK(f.book.insert_resting(1, Side::Buy, 9'000, 1) == R::DuplicateId);
    CHECK(f.book.insert_resting(2, Side::Buy, 9'001, 1) == R::OffTick);
    CHECK(f.book.insert_resting(2, Side::Buy, 0, 1) == R::NonPositivePrice);
    CHECK(f.book.insert_resting(2, Side::Buy, 9'000, 0) == R::NonPositiveQty);
    CHECK(f.book.order_count() == 1);
}

TEST_CASE("reduce_resting keeps queue position and removes at zero", "[oracle]") {
    Fixture f;
    f.book.insert_resting(1, Side::Buy, 10'000, 10);
    f.book.insert_resting(2, Side::Buy, 10'000, 5);
    CHECK(f.book.reduce_resting(1, 4) == R::Ok);
    CHECK(f.book.snapshot() == Book{{Side::Buy, 10'000, 1, 6}, {Side::Buy, 10'000, 2, 5}});
    CHECK(f.book.reduce_resting(1, 7) == R::ExceedsQty);
    CHECK(f.book.reduce_resting(1, 6) == R::Ok);
    CHECK_FALSE(f.book.contains(1));
    CHECK(f.book.reduce_resting(1, 1) == R::UnknownId);
    CHECK(f.book.reduce_resting(2, 5) == R::Ok);
    CHECK(f.book.best_bid() == std::nullopt); // the emptied level is gone
    CHECK(f.rec.events.empty());
}

TEST_CASE("remove_resting and find", "[oracle]") {
    Fixture f;
    f.book.insert_resting(1, Side::Sell, 10'010, 3);
    REQUIRE(f.book.find(1).has_value());
    CHECK(*f.book.find(1) == RestingOrder{Side::Sell, 10'010, 1, 3});
    CHECK(f.book.remove_resting(1) == R::Ok);
    CHECK_FALSE(f.book.find(1).has_value());
    CHECK(f.book.remove_resting(1) == R::UnknownId);
    CHECK(f.rec.events.empty());
}

TEST_CASE("oracle operations and normal matching work on the same book", "[oracle]") {
    Fixture f;
    f.book.insert_resting(1, Side::Sell, 10'005, 5);
    f.book.add(NewOrder{2, Side::Buy, OrderType::Limit, 10'005, 3});
    CHECK(f.rec.events ==
          std::vector<Event>{Event::accepted(2), Event::trade(2, 1, Side::Buy, 10'005, 3)});
    CHECK(*f.book.find(1) == RestingOrder{Side::Sell, 10'005, 1, 2});
}

TEST_CASE("insert_resting takes an iceberg's slice and refuses a bad one", "[oracle][iceberg]") {
    Fixture f;
    CHECK(f.book.insert_resting(1, Side::Buy, 10'000, 100, 10) == R::Ok);
    CHECK(f.book.shown(1) == 10); // 0: a full slice
    CHECK(f.book.insert_resting(2, Side::Buy, 10'000, 100, 10, 4) == R::Ok);
    CHECK(f.book.shown(2) == 4);
    CHECK(f.book.insert_resting(3, Side::Buy, 10'000, 100, 10, 11) == R::BadSlice);
    CHECK(f.book.insert_resting(3, Side::Buy, 10'000, 100, -1) == R::BadSlice);
    CHECK(f.book.insert_resting(3, Side::Buy, 10'000, 5, 0, 4) == R::BadSlice); // plain: all
    CHECK(f.book.reduce_resting(2, 97) == R::Ok);
    CHECK(f.book.shown(2) == 3); // never more than is left
    std::string why;
    CHECK(f.book.check_invariants(&why));
}
