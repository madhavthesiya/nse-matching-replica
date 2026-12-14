// Multi-leg orders (docs/rules/multi-leg-orders.md): fillable, add_leg and
// execute_multi_leg, on the fast OrderBook and the slow ReferenceBook. The examples are
// shaped like orders from NSE's F&O sample (same quantities and outcomes).

#include "matching/event_recorder.hpp"
#include "matching/multi_leg.hpp"
#include "matching/order_book.hpp"
#include "matching/reference_book.hpp"

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <vector>

using namespace nse;

namespace {

using Events = std::vector<Event>;

constexpr OrderId kLeg = 777; // all legs share one order number, as on NSE

// Three books (contracts) sharing one recorder, so the order of events across legs is
// checked too.
template <class BookT>
struct Books {
    EventRecorder rec;
    std::array<BookT, 3> b{BookT{rec, 5}, BookT{rec, 5}, BookT{rec, 5}};

    void rest(std::size_t k, OrderId id, Side side, Price price, Qty qty, Qty disclosed = 0) {
        b[k].add(NewOrder{id, side, OrderType::Limit, price, qty, disclosed});
    }
    Leg<BookT> leg(std::size_t k, Side side, Price price, Qty qty) {
        return Leg<BookT>{&b[k], NewOrder{kLeg, side, OrderType::Ioc, price, qty}};
    }
    template <std::size_t N>
    Qty execute(const std::array<Leg<BookT>, N>& legs, Qty units) {
        rec.events.clear();
        return execute_multi_leg<BookT>(std::span<const Leg<BookT>>(legs), units);
    }
    Qty traded(OrderId id) const {
        Qty q = 0;
        for (const Event& e : rec.events) {
            q += e.kind == Event::Kind::Trade && e.id == id ? e.qty : 0;
        }
        return q;
    }
};

} // namespace

TEMPLATE_TEST_CASE("fillable: what an order could trade now, read-only", "[multileg]", OrderBook,
                   ReferenceBook) {
    EventRecorder rec;
    TestType book(rec, 5);
    book.add(NewOrder{1, Side::Sell, OrderType::Limit, 100, 30});
    book.add(NewOrder{2, Side::Sell, OrderType::Limit, 100, 20});
    book.add(NewOrder{3, Side::Sell, OrderType::Limit, 105, 40, 10}); // an iceberg showing 10
    book.add(NewOrder{4, Side::Sell, OrderType::Limit, 110, 50});
    book.add(NewOrder{5, Side::Buy, OrderType::Limit, 90, 70});
    const auto before = book.snapshot();
    rec.events.clear();

    const auto buy = [](Price p, Qty q) { return NewOrder{9, Side::Buy, OrderType::Ioc, p, q}; };
    CHECK(book.fillable(buy(95, 500)) == 0);    // crosses nothing
    CHECK(book.fillable(buy(100, 500)) == 50);  // one level
    CHECK(book.fillable(buy(105, 500)) == 90);  // the whole iceberg, not just its slice
    CHECK(book.fillable(buy(110, 500)) == 140); // every level
    CHECK(book.fillable(buy(110, 60)) == 60);   // never more than the order
    CHECK(book.fillable(NewOrder{9, Side::Sell, OrderType::Ioc, 85, 100}) == 70);
    CHECK(book.fillable(NewOrder{9, Side::Buy, OrderType::Market, 0, 1000}) == 140);
    // What add() would reject fills nothing.
    CHECK(book.fillable(buy(102, 10)) == 0); // off tick
    CHECK(book.fillable(buy(0, 10)) == 0);
    CHECK(book.fillable(buy(110, 0)) == 0);
    CHECK(book.fillable(NewOrder{1, Side::Buy, OrderType::Ioc, 110, 10}) == 0); // duplicate ID

    CHECK(rec.events.empty());
    CHECK(book.snapshot() == before);

    // And it agrees with what an IOC order really trades.
    book.add(buy(105, 500));
    Qty traded = 0;
    for (const Event& e : rec.events) {
        traded += e.kind == Event::Kind::Trade ? e.qty : 0;
    }
    CHECK(traded == 90);
}

TEMPLATE_TEST_CASE("add_leg: trades at most its share, cancels the rest, never rests", "[multileg]",
                   OrderBook, ReferenceBook) {
    EventRecorder rec;
    TestType book(rec, 5);
    book.add(NewOrder{1, Side::Sell, OrderType::Limit, 100, 30});
    book.add(NewOrder{2, Side::Sell, OrderType::Limit, 105, 30});
    rec.events.clear();

    book.add_leg(NewOrder{9, Side::Buy, OrderType::Ioc, 105, 100}, 40);
    CHECK(rec.events == Events{Event::accepted(9), Event::trade(9, 1, Side::Buy, 100, 30),
                               Event::trade(9, 2, Side::Buy, 105, 10),
                               Event::cancelled(9, 60, CancelReason::IocRemainder)});
    CHECK(book.snapshot() == std::vector<RestingOrder>{{Side::Sell, 105, 2, 20}});

    // A share of 0: accepted, nothing traded, all of it cancelled, even as a limit order.
    rec.events.clear();
    book.add_leg(NewOrder{10, Side::Buy, OrderType::Limit, 105, 50}, 0);
    CHECK(rec.events == Events{Event::accepted(10), Event::cancelled(10, 50, CancelReason::IocRemainder)});
    CHECK(!book.contains(10));

    rec.events.clear();
    book.add_leg(NewOrder{11, Side::Buy, OrderType::Ioc, 103, 50}, 50); // off tick
    CHECK(rec.events == Events{Event::rejected(11, RejectReason::OffTick)});
}

TEMPLATE_TEST_CASE("multi-leg: every leg fills completely, so the whole order trades", "[multileg]",
                   OrderBook, ReferenceBook) {
    // ONGC 27250 CE / 27500 CE, 3,850 each (lot 3,850): both books can fill all of it.
    Books<TestType> x;
    x.rest(0, 1, Side::Sell, 490, 3'850);
    x.rest(1, 2, Side::Buy, 405, 7'700);
    const std::array legs{x.leg(0, Side::Buy, 490, 3'850), x.leg(1, Side::Sell, 405, 3'850)};
    CHECK(x.execute(legs, 1) == 1);
    CHECK(x.rec.events == Events{Event::accepted(kLeg), Event::trade(kLeg, 1, Side::Buy, 490, 3'850),
                                 Event::accepted(kLeg), Event::trade(kLeg, 2, Side::Sell, 405, 3'850)});
    CHECK(x.b[1].snapshot() == std::vector<RestingOrder>{{Side::Buy, 405, 2, 3'850}});
}

TEMPLATE_TEST_CASE("multi-leg: one leg short, so every leg trades what that leg can", "[multileg]",
                   OrderBook, ReferenceBook) {
    // KOTAKBANK fut / 175000 CE / 175000 PE, 8,000 each, lot 400 (20 units). The books
    // can fill 800, 4,000 and 400: every leg trades 400 (1 unit), not 800 or 4,000.
    Books<TestType> x;
    x.rest(0, 1, Side::Buy, 179'500, 800);
    x.rest(1, 2, Side::Sell, 5'200, 4'000);
    x.rest(2, 3, Side::Buy, 900, 400);
    const std::array legs{x.leg(0, Side::Sell, 179'500, 8'000), x.leg(1, Side::Buy, 5'320, 8'000),
                          x.leg(2, Side::Sell, 900, 8'000)};
    CHECK(x.execute(legs, 20) == 1);
    CHECK(x.rec.events ==
          Events{Event::accepted(kLeg), Event::trade(kLeg, 1, Side::Sell, 179'500, 400),
                 Event::cancelled(kLeg, 7'600, CancelReason::IocRemainder), Event::accepted(kLeg),
                 Event::trade(kLeg, 2, Side::Buy, 5'200, 400),
                 Event::cancelled(kLeg, 7'600, CancelReason::IocRemainder), Event::accepted(kLeg),
                 Event::trade(kLeg, 3, Side::Sell, 900, 400),
                 Event::cancelled(kLeg, 7'600, CancelReason::IocRemainder)});
}

TEMPLATE_TEST_CASE("multi-leg: a leg that can fill nothing stops every leg", "[multileg]", OrderBook,
                   ReferenceBook) {
    // HINDALCO fut / 59000 CE / 59000 PE, 1,400 each: the first two books could fill
    // all of it, the third nothing, so nothing trades anywhere.
    Books<TestType> x;
    x.rest(0, 1, Side::Buy, 59'630, 1'400);
    x.rest(1, 2, Side::Sell, 1'850, 1'400);
    x.rest(2, 3, Side::Buy, 1'115, 1'400);
    const auto before = x.b[0].snapshot();
    const std::array legs{x.leg(0, Side::Sell, 59'630, 1'400), x.leg(1, Side::Buy, 1'850, 1'400),
                          x.leg(2, Side::Sell, 1'215, 1'400)};
    CHECK(x.execute(legs, 1) == 0);
    CHECK(x.traded(kLeg) == 0);
    CHECK(x.b[0].snapshot() == before);
    CHECK(x.rec.events.size() == 6); // accepted and cancelled, each leg
}

TEMPLATE_TEST_CASE("multi-leg: legs keep their quantity ratio, in whole units", "[multileg]",
                   OrderBook, ReferenceBook) {
    SECTION("1:2:1, one unit fills") {
        // SBICARD 79000/80000/81000 CE: 1,600 / 3,200 / 1,600, lot 800, so 2 units of
        // 800 / 1,600 / 800. The books can fill 1,600, 1,600 and 800: 1 unit each.
        Books<TestType> x;
        x.rest(0, 1, Side::Sell, 685, 1'600);
        x.rest(1, 2, Side::Buy, 525, 800);
        x.rest(1, 3, Side::Buy, 520, 800);
        x.rest(2, 4, Side::Sell, 350, 800);
        const std::array legs{x.leg(0, Side::Buy, 690, 1'600), x.leg(1, Side::Sell, 520, 3'200),
                              x.leg(2, Side::Buy, 360, 1'600)};
        CHECK(x.execute(legs, 2) == 1);
        CHECK(x.traded(kLeg) == 800 + 1'600 + 800);
    }
    SECTION("1:2:1, the middle leg can't fill one whole unit") {
        // HINDALCO 59000/61000/63000 CE: 2,800 / 5,600 / 2,800, lot 1,400, 2 units. The
        // middle book has 1,400, half a unit (2,800): nothing trades, though 1,400
        // would be a whole lot on its own.
        Books<TestType> x;
        x.rest(0, 1, Side::Sell, 1'870, 1'400);
        x.rest(1, 2, Side::Buy, 1'065, 1'400);
        x.rest(2, 3, Side::Sell, 500, 5'600);
        const std::array legs{x.leg(0, Side::Buy, 1'870, 2'800), x.leg(1, Side::Sell, 1'065, 5'600),
                              x.leg(2, Side::Buy, 500, 2'800)};
        CHECK(x.execute(legs, 2) == 0);
        CHECK(x.traded(kLeg) == 0);
    }
}

TEMPLATE_TEST_CASE("multi-leg: malformed orders trade nothing", "[multileg]", OrderBook, ReferenceBook) {
    Books<TestType> x;
    x.rest(0, 1, Side::Sell, 100, 100);
    x.rest(1, 2, Side::Sell, 100, 100);
    SECTION("two legs in one book") {
        const std::array legs{x.leg(0, Side::Buy, 100, 10), x.leg(0, Side::Buy, 100, 10)};
        CHECK(x.execute(legs, 1) == 0);
        CHECK(x.traded(kLeg) == 0);
    }
    SECTION("a leg that doesn't divide into the units") {
        const std::array legs{x.leg(0, Side::Buy, 100, 10), x.leg(1, Side::Buy, 100, 15)};
        CHECK(x.execute(legs, 2) == 0);
        CHECK(x.traded(kLeg) == 0);
    }
    SECTION("a leg the book rejects") {
        const std::array legs{x.leg(0, Side::Buy, 100, 10), x.leg(1, Side::Buy, 102, 10)};
        CHECK(x.execute(legs, 1) == 0);
        CHECK(x.rec.events == Events{Event::accepted(kLeg),
                                     Event::cancelled(kLeg, 10, CancelReason::IocRemainder),
                                     Event::rejected(kLeg, RejectReason::OffTick)});
    }
    SECTION("no units") {
        const std::array legs{x.leg(0, Side::Buy, 100, 10), x.leg(1, Side::Buy, 100, 10)};
        CHECK(x.execute(legs, 0) == 0);
        CHECK(x.traded(kLeg) == 0);
    }
}
