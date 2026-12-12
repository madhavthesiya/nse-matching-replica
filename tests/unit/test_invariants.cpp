// Tests for OrderBook::check_invariants itself. A checker that never fails proves
// nothing, so each test breaks the book on purpose and expects the checker to notice.

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>
#include <string>
#include <utility>

namespace nse {

// Declared a friend in OrderBook, so it can reach inside and break things.
struct OrderBookTestAccess {
    static void add_to_level_total(OrderBook& b, Qty delta) {
        b.bids_.best().total_qty += delta;
    }
    static void set_first_bid_qty(OrderBook& b, Qty qty) { b.bids_.best().head->qty = qty; }
    static void set_first_bid_shown(OrderBook& b, Qty shown) {
        b.bids_.best().head->shown = shown;
    }
    static void swap_first_two_bids(OrderBook& b) {
        // Break FIFO order by swapping the entry stamps of the first two orders.
        auto* head = b.bids_.best().head;
        std::swap(head->seq, head->next->seq);
    }
    static void break_prev_link(OrderBook& b) { b.bids_.best().head->next->prev = nullptr; }
    static void add_empty_bid_level(OrderBook& b, Price price) { b.bids_.find_or_add(price); }
    // Moves the i-th bid level (0 = best), and so its orders, to another price without
    // re-sorting: the book's sorted keys still hold the old price.
    static void reprice_bid_level(OrderBook& b, std::size_t i, Price price) { b.bids_.level(i).price = price; }
    static void flip_best_bid_side(OrderBook& b) { b.bids_.best().side = Side::Sell; }
    // Takes the order out of the index but leaves it linked in its level. Its slot
    // stays in the book's pool, which frees it with the book.
    static void drop_from_index(OrderBook& b, OrderId id) { b.index_.erase(id); }
};

} // namespace nse

using namespace nse;
using Catch::Matchers::ContainsSubstring;

namespace {

struct Fixture {
    EventRecorder rec;
    OrderBook book{rec, 5};

    Fixture() {
        book.add(NewOrder{1, Side::Buy, OrderType::Limit, 10000, 10});
        book.add(NewOrder{2, Side::Buy, OrderType::Limit, 10000, 20});
        book.add(NewOrder{3, Side::Buy, OrderType::Limit, 9995, 5});
        book.add(NewOrder{4, Side::Sell, OrderType::Limit, 10010, 7});
    }

    std::string why() const {
        std::string reason;
        CHECK_FALSE(book.check_invariants(&reason));
        return reason;
    }
};

} // namespace

TEST_CASE("a healthy book passes the invariant check", "[invariants]") {
    Fixture f;
    std::string why;
    CHECK(f.book.check_invariants(&why));
    CHECK(why.empty());
}

TEST_CASE("the invariant checker catches a wrong level total", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::add_to_level_total(f.book, 1);
    CHECK_THAT(f.why(), ContainsSubstring("total_qty"));
}

TEST_CASE("the invariant checker catches a non-positive order quantity", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::set_first_bid_qty(f.book, 0);
    CHECK_THAT(f.why(), ContainsSubstring("non-positive quantity"));
}

TEST_CASE("the invariant checker catches a wrong shown slice", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::set_first_bid_shown(f.book, 1); // a plain order shows everything
    CHECK_THAT(f.why(), ContainsSubstring("shown"));
}

TEST_CASE("the invariant checker catches a queue out of entry order", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::swap_first_two_bids(f.book);
    CHECK_THAT(f.why(), ContainsSubstring("FIFO"));
}

TEST_CASE("the invariant checker catches a broken prev link", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::break_prev_link(f.book);
    CHECK_THAT(f.why(), ContainsSubstring("prev link"));
}

TEST_CASE("the invariant checker catches an empty level left behind", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::add_empty_bid_level(f.book, 9000);
    CHECK_THAT(f.why(), ContainsSubstring("empty level"));
}

TEST_CASE("the invariant checker catches bid levels out of price order", "[invariants]") {
    Fixture f; // bids 10000 (orders 1, 2), then 9995 (order 3)
    OrderBookTestAccess::reprice_bid_level(f.book, 1, 10005);
    CHECK_THAT(f.why(), ContainsSubstring("levels out of price order"));
}

TEST_CASE("the invariant checker catches a level on the wrong side", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::flip_best_bid_side(f.book);
    CHECK_THAT(f.why(), ContainsSubstring("level on the wrong side"));
}

TEST_CASE("the invariant checker catches a level its price does not find", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::reprice_bid_level(f.book, 1, 9990); // still in order, but keyed 9995
    CHECK_THAT(f.why(), ContainsSubstring("not found by its own price"));
}

TEST_CASE("the invariant checker catches an order missing from the index", "[invariants]") {
    Fixture f;
    OrderBookTestAccess::drop_from_index(f.book, 2);
    CHECK_THAT(f.why(), ContainsSubstring("missing from the index"));
}
