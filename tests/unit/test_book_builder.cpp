// The receiver's book (feed/book_builder.hpp): the spec's rules for receivers, hashing,
// streams, and no allocation once warm.

#include "feed/book_builder.hpp"
#include "timing/alloc_counter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

using namespace nse;
using namespace nse::feed;
using nse::mtbt::MsgType;

namespace {

// Tokens 1-2 on stream 1, tokens 3-4 on stream 2.
BookBuilder make_builder() { return BookBuilder(std::vector<std::int16_t>{0, 1, 1, 2, 2}); }

mtbt::OrderMsg order(MsgType type, OrderId id, std::int32_t token, Side side, std::int32_t price,
                     std::int32_t qty) {
    mtbt::OrderMsg m;
    m.type = type;
    m.order_id = id;
    m.token = token;
    m.side = side;
    m.price = price;
    m.qty = qty;
    return m;
}

mtbt::OrderMsg add(OrderId id, std::int32_t token, Side side, std::int32_t price, std::int32_t qty) {
    return order(MsgType::NewOrder, id, token, side, price, qty);
}

mtbt::TradeMsg trade(OrderId buy, OrderId sell, std::int32_t token, std::int32_t price, std::int32_t qty) {
    mtbt::TradeMsg m;
    m.buy_id = buy;
    m.sell_id = sell;
    m.token = token;
    m.price = price;
    m.qty = qty;
    return m;
}

} // namespace

TEST_CASE("book builder: new, modify, cancel by order id", "[feed]") {
    BookBuilder b = make_builder();
    b.apply(add(1, 1, Side::Buy, 10'000, 100));
    b.apply(add(2, 1, Side::Sell, 10'100, 50));
    CHECK(b.orders() == 2);
    CHECK(b.token_orders(1) == 2);
    CHECK(b.stream_orders(1) == 2);
    CHECK(b.token_hash(1) == order_hash(BookOrder{1, 1, Side::Buy, 10'000, 100}) +
                                 order_hash(BookOrder{2, 1, Side::Sell, 10'100, 50}));

    b.apply(order(MsgType::ModifyOrder, 1, 1, Side::Buy, 10'005, 70)); // the new image
    CHECK(b.find(1) == BookOrder{1, 1, Side::Buy, 10'005, 70});
    CHECK(b.counters().modified == 1);

    // A cancel removes by id even when its price and quantity differ (FAQ 7).
    b.apply(order(MsgType::CancelOrder, 2, 1, Side::Sell, 99, 1));
    CHECK_FALSE(b.find(2).has_value());
    CHECK(b.token_hash(1) == order_hash(BookOrder{1, 1, Side::Buy, 10'005, 70}));
}

TEST_CASE("book builder: unknown ids follow the spec", "[feed]") {
    BookBuilder b = make_builder();
    b.apply(order(MsgType::CancelOrder, 9, 1, Side::Buy, 100, 1)); // ignored
    CHECK(b.counters().cancel_unknown == 1);
    CHECK(b.orders() == 0);

    b.apply(order(MsgType::ModifyOrder, 9, 1, Side::Buy, 100, 5)); // treated as new
    CHECK(b.counters().modify_as_new == 1);
    CHECK(b.find(9) == BookOrder{9, 1, Side::Buy, 100, 5});

    b.apply(trade(77, 9, 1, 100, 2)); // 77 unknown (a market order): ignore that side only
    CHECK(b.counters().trade_side_unknown == 1);
    CHECK(b.find(9)->qty == 3);

    b.apply(trade(0, 0, 1, 100, 2)); // auction-style trade, both ids 0
    CHECK(b.counters().trade_side_zero == 2);
    CHECK(b.find(9)->qty == 3);
}

TEST_CASE("book builder: trades reduce both sides, removing at zero", "[feed]") {
    BookBuilder b = make_builder();
    b.apply(add(1, 3, Side::Buy, 500, 10));
    b.apply(add(2, 3, Side::Sell, 500, 4));
    b.apply(trade(1, 2, 3, 500, 4));
    CHECK(b.find(1)->qty == 6);
    CHECK_FALSE(b.find(2).has_value());
    CHECK(b.counters().trade_side_filled == 1);
    CHECK(b.counters().trade_side_removed == 1);

    b.apply(trade(1, 55, 3, 500, 9)); // more than it shows (an iceberg): removed, not negative
    CHECK_FALSE(b.find(1).has_value());
    CHECK(b.stream_hash(2) == 0);
    CHECK(b.stream_orders(2) == 0);

    mtbt::TradeMsg cancel_trade = trade(0, 0, 3, 500, 4);
    cancel_trade.type = MsgType::TradeCancel;
    b.apply(cancel_trade);
    CHECK(b.counters().trade_cancels == 1);
}

TEST_CASE("book builder: a crossed book is held, not matched", "[feed]") {
    // Aggressive orders arrive as N before their trades (FAQ 12).
    BookBuilder b = make_builder();
    b.apply(add(1, 1, Side::Sell, 1'000, 5));
    b.apply(add(2, 1, Side::Buy, 1'010, 5)); // crosses: nothing happens until the T
    CHECK(b.orders() == 2);
    b.apply(trade(2, 1, 1, 1'000, 5));
    CHECK(b.orders() == 0);
}

TEST_CASE("book builder: the hash ignores history, not content", "[feed]") {
    BookBuilder a = make_builder();
    BookBuilder b = make_builder();
    a.apply(add(1, 1, Side::Buy, 100, 5));
    a.apply(add(2, 2, Side::Sell, 110, 7));
    // b reaches the same orders another way.
    b.apply(add(2, 2, Side::Sell, 115, 9));
    b.apply(add(1, 1, Side::Buy, 100, 5));
    b.apply(order(MsgType::ModifyOrder, 2, 2, Side::Sell, 110, 7));
    CHECK(a.stream_hash(1) == b.stream_hash(1));
    CHECK(a.token_hash(2) == b.token_hash(2));

    b.apply(order(MsgType::ModifyOrder, 2, 2, Side::Sell, 110, 6));
    CHECK(a.token_hash(2) != b.token_hash(2));

    // Every field matters.
    const BookOrder o{5, 1, Side::Buy, 100, 10};
    for (BookOrder changed : {BookOrder{6, 1, Side::Buy, 100, 10}, BookOrder{5, 2, Side::Buy, 100, 10},
                              BookOrder{5, 1, Side::Sell, 100, 10}, BookOrder{5, 1, Side::Buy, 101, 10},
                              BookOrder{5, 1, Side::Buy, 100, 11}}) {
        CHECK(order_hash(changed) != order_hash(o));
    }
}

TEST_CASE("book builder: streams, snapshots and clearing", "[feed]") {
    BookBuilder b = make_builder();
    b.apply(add(1, 4, Side::Buy, 100, 1));
    b.apply(add(2, 1, Side::Buy, 100, 1));
    b.apply(add(3, 3, Side::Sell, 120, 1));
    b.apply(add(4, 3, Side::Sell, 121, 1));

    std::vector<OrderId> seen;
    b.for_each_order(2, [&](const BookOrder& o) { seen.push_back(o.id); });
    CHECK(seen == std::vector<OrderId>{3, 4, 1}); // token 3 first, oldest first; then token 4

    b.clear_stream(2);
    CHECK(b.orders() == 1);
    CHECK(b.stream_orders(2) == 0);
    CHECK(b.stream_hash(2) == 0);
    CHECK(b.find(2).has_value()); // stream 1 untouched
}

TEST_CASE("book builder: bad input is counted, not fatal", "[feed]") {
    BookBuilder b = make_builder();
    b.apply(add(1, 0, Side::Buy, 100, 5)); // token 0 is not in the master file
    b.apply(add(2, 5, Side::Buy, 100, 5)); // nor is 5
    CHECK(b.counters().bad_token == 2);
    b.apply(add(3, 1, Side::Buy, 100, 0));
    CHECK(b.counters().bad_qty == 1);
    b.apply(add(4, 1, Side::Buy, 100, 5));
    b.apply(order(MsgType::ModifyOrder, 4, 1, Side::Buy, 100, 0)); // modify to nothing: gone
    CHECK_FALSE(b.find(4).has_value());
    b.apply(add(5, 1, Side::Buy, 100, 5));
    b.apply(add(5, 1, Side::Buy, 101, 6)); // N for a live id: replaces it
    CHECK(b.counters().new_duplicate == 1);
    CHECK(b.find(5)->price == 101);
    CHECK(b.orders() == 1);
    CHECK_THROWS(BookBuilder(std::vector<std::int16_t>{}));
    CHECK_THROWS(BookBuilder(std::vector<std::int16_t>{0, 1, 0}));
}

TEST_CASE("book builder: no allocation once warm", "[feed]") {
    BookBuilder b = make_builder();
    auto day = [&] {
        for (OrderId id = 1; id <= 5'000; ++id) {
            const auto token = static_cast<std::int32_t>(1 + id % 4);
            b.apply(add(id, token, id % 2 == 0 ? Side::Buy : Side::Sell, 1'000 + static_cast<std::int32_t>(id % 50), 10));
        }
        for (OrderId id = 1; id <= 5'000; id += 2) {
            b.apply(trade(id + 1, id, static_cast<std::int32_t>(1 + id % 4), 1'000, 4));
            b.apply(order(MsgType::ModifyOrder, id + 1, static_cast<std::int32_t>(1 + (id + 1) % 4), Side::Buy, 1'001, 3));
        }
        b.clear_stream(1);
        b.clear_stream(2);
    };
    day(); // grows the pool and the index to their largest size
    const timing::AllocationScope scope;
    day();
    CHECK(scope.count() == 0);
}
