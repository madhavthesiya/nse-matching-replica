// Behaviour tests from docs/matching-rules.md. Every test runs twice: once on the
// fast OrderBook and once on the slow ReferenceBook. Both must give the same answer.

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "matching/reference_book.hpp"

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <vector>

using namespace nse;

namespace {

using Events = std::vector<Event>;
using Book = std::vector<RestingOrder>;

// Order IDs used in the examples, named like the rules document.
constexpr OrderId A = 1, B = 2, C = 3, D = 4, E = 5, F = 6, G = 7, I = 8, M = 9, S = 10;

template <class BookT>
struct Harness {
    EventRecorder rec;
    BookT book{rec, 5};

    // Run a command and return only the events it produced.
    Events limit(OrderId id, Side side, Price price, Qty qty) {
        return run([&] { book.add(NewOrder{id, side, OrderType::Limit, price, qty}); });
    }
    Events ioc(OrderId id, Side side, Price price, Qty qty) {
        return run([&] { book.add(NewOrder{id, side, OrderType::Ioc, price, qty}); });
    }
    Events market(OrderId id, Side side, Qty qty) {
        return run([&] { book.add(NewOrder{id, side, OrderType::Market, 0, qty}); });
    }
    Events cancel(OrderId id) {
        return run([&] { book.cancel(id); });
    }
    Events iceberg(OrderId id, Side side, Price price, Qty qty, Qty disclosed) {
        return run(
            [&] { book.add(NewOrder{id, side, OrderType::Limit, price, qty, disclosed}); });
    }
    Events modify(OrderId id, Price price, Qty qty, Qty disclosed = 0) {
        return run([&] { book.modify(id, price, qty, disclosed); });
    }

    template <class Fn>
    Events run(Fn&& command) {
        rec.events.clear();
        command();
        return rec.events;
    }
};

RestingOrder bid(OrderId id, Qty qty, Price price) { return {Side::Buy, price, id, qty}; }
RestingOrder ask(OrderId id, Qty qty, Price price) { return {Side::Sell, price, id, qty}; }

const auto buy = Side::Buy;
const auto sell = Side::Sell;

} // namespace

#define BOTH_BOOKS OrderBook, ReferenceBook

// ---------------------------------------------------------------------------
// Worked examples (docs/matching-rules.md section 8)
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("Example 1: a limit order that rests", "[book][example]", BOTH_BOOKS) {
    Harness<TestType> h;
    CHECK(h.limit(A, buy, 10000, 10) == Events{Event::accepted(A)});
    CHECK(h.book.snapshot() == Book{bid(A, 10, 10000)});
    CHECK(h.book.best_bid() == 10000);
    CHECK(h.book.best_ask() == std::nullopt);
}

TEMPLATE_TEST_CASE("Example 2: a multi-level sweep with a partial fill", "[book][example]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 7);
    h.limit(E, sell, 10005, 20);
    h.limit(F, sell, 10010, 3);

    CHECK(h.limit(G, buy, 10010, 35) == Events{
                                            Event::accepted(G),
                                            Event::trade(G, B, buy, 10005, 7),
                                            Event::trade(G, E, buy, 10005, 20),
                                            Event::trade(G, F, buy, 10010, 3),
                                        });
    CHECK(h.book.snapshot() == Book{bid(G, 5, 10010)});
    CHECK(h.book.best_ask() == std::nullopt);
}

TEMPLATE_TEST_CASE("Example 3: a partial fill of the resting order keeps its place",
                   "[book][example]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 7);
    h.limit(E, sell, 10005, 20);

    CHECK(h.limit(G, buy, 10005, 10) == Events{
                                            Event::accepted(G),
                                            Event::trade(G, B, buy, 10005, 7),
                                            Event::trade(G, E, buy, 10005, 3),
                                        });
    CHECK(h.book.snapshot() == Book{ask(E, 17, 10005)});
}

TEMPLATE_TEST_CASE("Example 4: modify that reduces quantity keeps priority", "[book][example]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(D, buy, 10000, 10);

    CHECK(h.modify(A, 10000, 5) == Events{Event::modified(A, 10000, 5, true)});
    CHECK(h.book.snapshot() == Book{bid(A, 5, 10000), bid(D, 10, 10000)});
    CHECK(h.limit(S, sell, 10000, 5) ==
          Events{Event::accepted(S), Event::trade(S, A, sell, 10000, 5)});
    CHECK(h.book.snapshot() == Book{bid(D, 10, 10000)});
}

TEMPLATE_TEST_CASE("Example 5: modify that increases quantity loses priority", "[book][example]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(D, buy, 10000, 10);

    CHECK(h.modify(A, 10000, 15) == Events{Event::modified(A, 10000, 15, false)});
    CHECK(h.book.snapshot() == Book{bid(D, 10, 10000), bid(A, 15, 10000)});
    CHECK(h.limit(S, sell, 10000, 5) ==
          Events{Event::accepted(S), Event::trade(S, D, sell, 10000, 5)});
}

TEMPLATE_TEST_CASE("Example 6: modify that changes price and crosses trades immediately",
                   "[book][example]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 9900, 10);
    h.limit(B, sell, 10005, 5);

    CHECK(h.modify(A, 10010, 10) == Events{
                                        Event::modified(A, 10010, 10, false),
                                        Event::trade(A, B, buy, 10005, 5),
                                    });
    CHECK(h.book.snapshot() == Book{bid(A, 5, 10010)});
}

TEMPLATE_TEST_CASE("Example 7: an IOC that doesn't cross is cancelled", "[book][example]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10010, 5);

    CHECK(h.ioc(I, buy, 10000, 5) ==
          Events{Event::accepted(I), Event::cancelled(I, 5, CancelReason::IocRemainder)});
    CHECK(h.book.snapshot() == Book{ask(B, 5, 10010)});
}

TEMPLATE_TEST_CASE("Example 8: a market order into an empty book is cancelled",
                   "[book][example]", BOTH_BOOKS) {
    Harness<TestType> h;
    CHECK(h.market(M, buy, 10) ==
          Events{Event::accepted(M), Event::cancelled(M, 10, CancelReason::MarketRemainder)});
    CHECK(h.book.snapshot().empty());
}

TEMPLATE_TEST_CASE("Example 9: better price beats earlier time", "[book][example]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 9995, 10);
    h.limit(C, buy, 10000, 10);

    CHECK(h.limit(S, sell, 9990, 10) ==
          Events{Event::accepted(S), Event::trade(S, C, sell, 10000, 10)});
    CHECK(h.book.snapshot() == Book{bid(A, 10, 9995)});
}

// ---------------------------------------------------------------------------
// Priority and trade price
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("same price: the earlier order trades first", "[book][priority]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(D, buy, 10000, 5);
    CHECK(h.limit(S, sell, 10000, 12) == Events{
                                             Event::accepted(S),
                                             Event::trade(S, A, sell, 10000, 10),
                                             Event::trade(S, D, sell, 10000, 2),
                                         });
    CHECK(h.book.snapshot() == Book{bid(D, 3, 10000)});
}

TEMPLATE_TEST_CASE("trade happens at the resting order's price", "[book][price]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 10);
    CHECK(h.limit(G, buy, 10020, 4) ==
          Events{Event::accepted(G), Event::trade(G, B, buy, 10005, 4)});
}

TEMPLATE_TEST_CASE("a sell sweeps bids from the highest price down", "[book][sweep]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(C, buy, 9995, 10);
    h.limit(D, buy, 9990, 10);
    CHECK(h.limit(S, sell, 9995, 15) == Events{
                                            Event::accepted(S),
                                            Event::trade(S, A, sell, 10000, 10),
                                            Event::trade(S, C, sell, 9995, 5),
                                        });
    CHECK(h.book.snapshot() == Book{bid(C, 5, 9995), bid(D, 10, 9990)});
    CHECK(h.book.best_bid() == 9995);
}

TEMPLATE_TEST_CASE("a limit that doesn't cross rests on its own side", "[book][rest]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10010, 5);
    CHECK(h.limit(A, buy, 10005, 5) == Events{Event::accepted(A)});
    CHECK(h.book.best_bid() == 10005);
    CHECK(h.book.best_ask() == 10010);
}

TEMPLATE_TEST_CASE("snapshot lists bids best-first, then asks best-first", "[book][snapshot]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 9990, 1);
    h.limit(B, sell, 10020, 2);
    h.limit(C, buy, 10000, 3);
    h.limit(D, sell, 10010, 4);
    CHECK(h.book.snapshot() ==
          Book{bid(C, 3, 10000), bid(A, 1, 9990), ask(D, 4, 10010), ask(B, 2, 10020)});
}

// ---------------------------------------------------------------------------
// Market and IOC
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("an IOC fills what crosses and cancels the rest", "[book][ioc]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 4);
    h.limit(F, sell, 10010, 4);
    CHECK(h.ioc(I, buy, 10005, 10) == Events{
                                          Event::accepted(I),
                                          Event::trade(I, B, buy, 10005, 4),
                                          Event::cancelled(I, 6, CancelReason::IocRemainder),
                                      });
    CHECK(h.book.snapshot() == Book{ask(F, 4, 10010)});
}

TEMPLATE_TEST_CASE("a fully filled IOC produces no cancel", "[book][ioc]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 10);
    CHECK(h.ioc(I, buy, 10005, 10) ==
          Events{Event::accepted(I), Event::trade(I, B, buy, 10005, 10)});
    CHECK(h.book.snapshot().empty());
}

TEMPLATE_TEST_CASE("a market order sweeps any price, then cancels the rest", "[book][market]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 3);
    h.limit(C, buy, 5000, 3);
    CHECK(h.market(M, sell, 10) == Events{
                                       Event::accepted(M),
                                       Event::trade(M, A, sell, 10000, 3),
                                       Event::trade(M, C, sell, 5000, 3),
                                       Event::cancelled(M, 4, CancelReason::MarketRemainder),
                                   });
    CHECK(h.book.snapshot().empty());
}

TEMPLATE_TEST_CASE("a market order's price field is ignored", "[book][market]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(B, sell, 10005, 5);
    // Off-tick and negative prices would be rejected on a limit order, but not here.
    CHECK(h.run([&] { h.book.add(NewOrder{M, buy, OrderType::Market, -3, 5}); }) ==
          Events{Event::accepted(M), Event::trade(M, B, buy, 10005, 5)});
}

// ---------------------------------------------------------------------------
// Cancel
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("cancel removes the order and its empty level", "[book][cancel]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(C, buy, 9995, 10);
    CHECK(h.cancel(A) == Events{Event::cancelled(A, 10, CancelReason::User)});
    CHECK(h.book.best_bid() == 9995);
    CHECK_FALSE(h.book.contains(A));
    CHECK(h.book.order_count() == 1);
}

TEMPLATE_TEST_CASE("cancel from the middle of a queue keeps the others in order",
                   "[book][cancel]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 1);
    h.limit(C, buy, 10000, 2);
    h.limit(D, buy, 10000, 3);
    h.cancel(C);
    CHECK(h.book.snapshot() == Book{bid(A, 1, 10000), bid(D, 3, 10000)});
    h.cancel(D); // the tail
    h.limit(E, buy, 10000, 4);
    CHECK(h.book.snapshot() == Book{bid(A, 1, 10000), bid(E, 4, 10000)});
}

TEMPLATE_TEST_CASE("cancel reports the remaining quantity after partial fills",
                   "[book][cancel]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(S, sell, 10000, 4);
    CHECK(h.cancel(A) == Events{Event::cancelled(A, 6, CancelReason::User)});
}

TEMPLATE_TEST_CASE("cancel of an unknown or finished order is rejected", "[book][cancel]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    CHECK(h.cancel(A) == Events{Event::rejected(A, RejectReason::UnknownId)});

    h.limit(A, buy, 10000, 5);
    h.limit(S, sell, 10000, 5); // fills A completely
    CHECK(h.cancel(A) == Events{Event::rejected(A, RejectReason::UnknownId)});

    h.limit(C, buy, 10000, 5);
    h.cancel(C);
    CHECK(h.cancel(C) == Events{Event::rejected(C, RejectReason::UnknownId)});
}

// ---------------------------------------------------------------------------
// Modify
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("modify to the same price and quantity keeps priority", "[book][modify]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(D, buy, 10000, 10);
    CHECK(h.modify(A, 10000, 10) == Events{Event::modified(A, 10000, 10, true)});
    CHECK(h.book.snapshot() == Book{bid(A, 10, 10000), bid(D, 10, 10000)});
}

TEMPLATE_TEST_CASE("modify to a new price that doesn't cross goes to the back of that level",
                   "[book][modify]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(D, buy, 9995, 10);
    CHECK(h.modify(A, 9995, 10) == Events{Event::modified(A, 9995, 10, false)});
    CHECK(h.book.snapshot() == Book{bid(D, 10, 9995), bid(A, 10, 9995)});
    CHECK(h.book.best_bid() == 9995); // the 10000 level is gone
}

TEMPLATE_TEST_CASE("modify quantity is the new remaining quantity", "[book][modify]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 10);
    h.limit(S, sell, 10000, 6); // A has 4 left
    // Reducing to 3 (below the 4 remaining) keeps priority.
    CHECK(h.modify(A, 10000, 3) == Events{Event::modified(A, 10000, 3, true)});
    // Setting 8 (above the 3 remaining) is an increase and loses priority.
    h.limit(D, buy, 10000, 1);
    CHECK(h.modify(A, 10000, 8) == Events{Event::modified(A, 10000, 8, false)});
    CHECK(h.book.snapshot() == Book{bid(D, 1, 10000), bid(A, 8, 10000)});
}

TEMPLATE_TEST_CASE("a sell modified down through the bid trades at the bid's price",
                   "[book][modify]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 3);
    h.limit(B, sell, 10020, 10);
    CHECK(h.modify(B, 9990, 10) == Events{
                                       Event::modified(B, 9990, 10, false),
                                       Event::trade(B, A, sell, 10000, 3),
                                   });
    CHECK(h.book.snapshot() == Book{ask(B, 7, 9990)});
}

TEMPLATE_TEST_CASE("a modify that fully fills leaves nothing resting", "[book][modify]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 9990, 5);
    h.limit(B, sell, 10005, 5);
    CHECK(h.modify(A, 10005, 5) == Events{
                                       Event::modified(A, 10005, 5, false),
                                       Event::trade(A, B, buy, 10005, 5),
                                   });
    CHECK(h.book.snapshot().empty());
    CHECK_FALSE(h.book.contains(A));
}

// ---------------------------------------------------------------------------
// Validation (docs/matching-rules.md section 6)
// ---------------------------------------------------------------------------

TEMPLATE_TEST_CASE("invalid new orders are rejected and change nothing", "[book][validation]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 5);
    const Book before = h.book.snapshot();

    CHECK(h.limit(C, buy, 10000, 0) == Events{Event::rejected(C, RejectReason::NonPositiveQty)});
    CHECK(h.limit(C, buy, 10000, -5) ==
          Events{Event::rejected(C, RejectReason::NonPositiveQty)});
    CHECK(h.limit(C, buy, 0, 5) == Events{Event::rejected(C, RejectReason::NonPositivePrice)});
    CHECK(h.limit(C, buy, -10, 5) ==
          Events{Event::rejected(C, RejectReason::NonPositivePrice)});
    CHECK(h.limit(C, buy, 10001, 5) == Events{Event::rejected(C, RejectReason::OffTick)});
    CHECK(h.ioc(C, buy, 10003, 5) == Events{Event::rejected(C, RejectReason::OffTick)});
    CHECK(h.market(C, buy, 0) == Events{Event::rejected(C, RejectReason::NonPositiveQty)});
    CHECK(h.limit(A, sell, 10000, 5) == Events{Event::rejected(A, RejectReason::DuplicateId)});

    CHECK(h.book.snapshot() == before);
}

TEMPLATE_TEST_CASE("the first failing check is the one reported", "[book][validation]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 5);
    // Zero quantity, off-tick price and a duplicate ID all at once: quantity is checked first.
    CHECK(h.limit(A, buy, 10001, 0) == Events{Event::rejected(A, RejectReason::NonPositiveQty)});
    // Off tick and duplicate: the price check comes before the duplicate check.
    CHECK(h.limit(A, buy, 10001, 5) == Events{Event::rejected(A, RejectReason::OffTick)});
}

TEMPLATE_TEST_CASE("an ID can be reused once its order has finished", "[book][validation]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 5);
    h.cancel(A);
    CHECK(h.limit(A, sell, 10010, 5) == Events{Event::accepted(A)});
}

TEMPLATE_TEST_CASE("invalid modifies are rejected and change nothing", "[book][validation]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.limit(A, buy, 10000, 5);
    h.limit(D, buy, 10000, 5);
    const Book before = h.book.snapshot();

    CHECK(h.modify(C, 10000, 5) == Events{Event::rejected(C, RejectReason::UnknownId)});
    CHECK(h.modify(A, 10000, 0) == Events{Event::rejected(A, RejectReason::NonPositiveQty)});
    CHECK(h.modify(A, 0, 5) == Events{Event::rejected(A, RejectReason::NonPositivePrice)});
    CHECK(h.modify(A, 10002, 5) == Events{Event::rejected(A, RejectReason::OffTick)});

    CHECK(h.book.snapshot() == before); // A is still first in the queue
}

TEMPLATE_TEST_CASE("a book with a different tick size validates against it",
                   "[book][validation]", BOTH_BOOKS) {
    EventRecorder rec;
    TestType book(rec, 100);
    book.add(NewOrder{A, buy, OrderType::Limit, 10050, 1});
    book.add(NewOrder{C, buy, OrderType::Limit, 10100, 1});
    CHECK(rec.events == Events{Event::rejected(A, RejectReason::OffTick), Event::accepted(C)});
}

TEMPLATE_TEST_CASE("a non-positive tick size is refused at construction", "[book][validation]",
                   BOTH_BOOKS) {
    EventRecorder rec;
    CHECK_THROWS(TestType(rec, 0));
    CHECK_THROWS(TestType(rec, -5));
}

// --- Disclosed quantity (icebergs), docs/rules/disclosed-quantity.md -------------

TEMPLATE_TEST_CASE("an iceberg shows one slice at a time; a used-up slice goes to the back",
                   "[book][iceberg]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.iceberg(A, sell, 10000, 100, 10);
    h.iceberg(B, sell, 10000, 50, 5);
    CHECK(h.book.shown(A) == 10);
    CHECK(h.limit(C, buy, 10000, 25) == Events{Event::accepted(C),
                                              Event::trade(C, A, buy, 10000, 10),
                                              Event::trade(C, B, buy, 10000, 5),
                                              Event::trade(C, A, buy, 10000, 10)});
    CHECK(h.book.snapshot() == Book{ask(B, 45, 10000), ask(A, 80, 10000)});
    CHECK(h.book.shown(A) == 10);
    CHECK(h.book.shown(B) == 5);
}

TEMPLATE_TEST_CASE("a partly used slice keeps the iceberg's place", "[book][iceberg]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    h.iceberg(A, sell, 10000, 100, 10);
    h.limit(B, sell, 10000, 50);
    CHECK(h.limit(C, buy, 10000, 4) ==
          Events{Event::accepted(C), Event::trade(C, A, buy, 10000, 4)});
    CHECK(h.book.snapshot() == Book{ask(A, 96, 10000), ask(B, 50, 10000)});
    CHECK(h.book.shown(A) == 6);
}

TEMPLATE_TEST_CASE("alone at its price, an iceberg fills past its slice, then shows a full one",
                   "[book][iceberg]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.iceberg(A, sell, 10000, 100, 10);
    h.limit(B, sell, 10005, 50); // another price: A is still alone at 100.00
    CHECK(h.limit(C, buy, 10000, 15) ==
          Events{Event::accepted(C), Event::trade(C, A, buy, 10000, 15)});
    CHECK(h.book.shown(A) == 10); // not 5: the extra does not carry over
}

TEMPLATE_TEST_CASE("an iceberg's fills on the way in use up its slice, one fill at a time",
                   "[book][iceberg]", BOTH_BOOKS) {
    SECTION("a small fill leaves part of the first slice") {
        Harness<TestType> h;
        h.limit(B, sell, 10000, 4);
        h.iceberg(A, buy, 10000, 100, 10);
        CHECK(h.book.shown(A) == 6);
        h.limit(E, buy, 10000, 50);
        CHECK(h.limit(D, sell, 10000, 7) == Events{Event::accepted(D),
                                                  Event::trade(D, A, sell, 10000, 6),
                                                  Event::trade(D, E, sell, 10000, 1)});
    }
    SECTION("a fill that uses the slice up starts a full one") {
        Harness<TestType> h;
        h.limit(B, sell, 10000, 7);
        h.limit(F, sell, 10000, 7);
        h.iceberg(A, buy, 10000, 100, 10); // 7 leaves 3; the next 7 uses that up
        CHECK(h.book.shown(A) == 10);      // counting the 14 in total would give 6
    }
}

TEMPLATE_TEST_CASE("a modify keeps a partly used slice only with the same disclosed size",
                   "[book][iceberg]", BOTH_BOOKS) {
    const auto used_3 = [](Harness<TestType>& h) {
        h.iceberg(A, buy, 10000, 100, 10);
        h.limit(E, buy, 10000, 5);
        h.limit(B, sell, 10000, 3);
        REQUIRE(h.book.shown(A) == 7);
    };
    SECTION("new price, same disclosed size: the slice carries over") {
        Harness<TestType> h;
        used_3(h);
        h.modify(A, 10005, 97, 10);
        CHECK(h.book.shown(A) == 7);
    }
    SECTION("new price, new disclosed size: a full slice") {
        Harness<TestType> h;
        used_3(h);
        h.modify(A, 10005, 97, 20);
        CHECK(h.book.shown(A) == 20);
    }
    SECTION("in place: the slice stays, cut down to a smaller disclosed size") {
        Harness<TestType> h;
        used_3(h);
        h.modify(A, 10000, 90, 10);
        CHECK(h.book.shown(A) == 7);
        h.modify(A, 10000, 80, 5);
        CHECK(h.book.shown(A) == 5);
        h.modify(A, 10000, 70, 0); // no longer an iceberg: shows everything
        CHECK(h.book.shown(A) == 70);
    }
}

TEMPLATE_TEST_CASE("a disclosed quantity of the whole order or more shows everything",
                   "[book][iceberg]", BOTH_BOOKS) {
    Harness<TestType> h;
    h.iceberg(A, sell, 10000, 50, 50);
    h.limit(B, sell, 10000, 10);
    CHECK(h.book.shown(A) == 50);
    CHECK(h.limit(C, buy, 10000, 30) ==
          Events{Event::accepted(C), Event::trade(C, A, buy, 10000, 30)});
}

TEMPLATE_TEST_CASE("a negative disclosed quantity is rejected", "[book][iceberg][validation]",
                   BOTH_BOOKS) {
    Harness<TestType> h;
    CHECK(h.iceberg(A, buy, 10000, 10, -1) ==
          Events{Event::rejected(A, RejectReason::NegativeDisclosedQty)});
    h.limit(A, buy, 10000, 10);
    CHECK(h.modify(A, 10000, 5, -1) ==
          Events{Event::rejected(A, RejectReason::NegativeDisclosedQty)});
    CHECK(h.book.snapshot() == Book{bid(A, 10, 10000)});
}

TEST_CASE("reset empties the book; a reset book behaves exactly like a new one", "[book][reset]") {
    // A script that leaves orders, an iceberg and several levels on both sides.
    const auto script = [](Harness<OrderBook>& h) {
        Events all;
        for (const Events& e :
             {h.limit(A, Side::Sell, 10'010, 5), h.limit(B, Side::Sell, 10'005, 7),
              h.iceberg(C, Side::Sell, 10'005, 30, 10), h.limit(D, Side::Buy, 9'995, 4),
              h.limit(E, Side::Buy, 10'000, 6), h.limit(F, Side::Buy, 10'005, 12),
              h.modify(D, 10'000, 9), h.cancel(A)}) {
            all.insert(all.end(), e.begin(), e.end());
        }
        return all;
    };
    Harness<OrderBook> fresh;
    const Events expected = script(fresh);

    Harness<OrderBook> reused;
    script(reused);
    REQUIRE(reused.book.order_count() > 0);
    reused.book.reset();
    CHECK(reused.book.order_count() == 0);
    CHECK(reused.book.snapshot().empty());
    CHECK_FALSE(reused.book.best_bid().has_value());
    CHECK_FALSE(reused.book.best_ask().has_value());
    CHECK_FALSE(reused.book.contains(B));
    CHECK(reused.book.check_invariants());

    CHECK(script(reused) == expected); // the same IDs again: none is left over as a duplicate
    CHECK(reused.book.snapshot() == fresh.book.snapshot());
    CHECK(reused.book.check_invariants());
}
