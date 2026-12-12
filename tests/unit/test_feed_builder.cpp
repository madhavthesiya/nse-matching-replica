// The engine-run -> MTBT feed builder (feed/feed_builder.hpp). Each rule of the
// publishing table gets a hand-made engine log, and a random engine run checks the
// whole thing against the engine's own books.

#include "feed/feed_builder.hpp"
#include "mtbt/codec.hpp"
#include "testkit/order_generator.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

using namespace nse;
using namespace nse::feed;
using nse::mtbt::MsgType;
using Op = replay::EngineCommand::Op;

namespace {

constexpr Jiffies kOpen = 1'000'000;

// A tiny engine log: two instruments, tokens 1 and 2 on streams 1 and 2, tick 1.
struct Log {
    std::vector<replay::EngineCommand> commands;
    std::vector<Jiffies> times;
    std::vector<OrderId> unpublished;
    std::vector<Price> ticks{1, 1};
    std::vector<std::int32_t> tokens{1, 2};
    std::vector<std::int16_t> streams{0, 1, 2};

    void reset(SymbolId s) { commands.push_back({.op = Op::ResetBook, .symbol = s}); }
    void insert(SymbolId s, OrderId id, Side side, Price price, Qty qty, Qty disclosed = 0, Qty shown = 0) {
        commands.push_back({.op = Op::InsertResting, .symbol = s, .id = id, .side = side, .price = price,
                            .qty = qty, .disclosed = disclosed, .shown = shown});
    }
    void add(SymbolId s, OrderId id, Side side, Price price, Qty qty, OrderType type = OrderType::Limit,
             Qty disclosed = 0) {
        commands.push_back({.op = Op::Add, .symbol = s,
                            .order = NewOrder{id, side, type, price, qty, disclosed}});
    }
    void modify(SymbolId s, OrderId id, Price price, Qty qty, Qty disclosed = 0) {
        commands.push_back({.op = Op::Modify, .symbol = s, .id = id, .price = price, .qty = qty,
                            .disclosed = disclosed});
    }
    void cancel(SymbolId s, OrderId id) { commands.push_back({.op = Op::Cancel, .symbol = s, .id = id}); }
    void remove(SymbolId s, OrderId id) { commands.push_back({.op = Op::RemoveResting, .symbol = s, .id = id}); }
    void end(SymbolId s) {
        commands.push_back({.op = Op::EndEvent, .symbol = s});
        times.push_back(kOpen + 100 * static_cast<Jiffies>(times.size() + 1));
    }

    Feed build() const {
        FeedInput in;
        in.commands = commands;
        in.event_times = times;
        in.open_time = kOpen;
        in.ticks = ticks;
        in.token_of_symbol = tokens;
        in.stream_of_token = streams;
        in.unpublished = unpublished;
        return build_feed(in);
    }
};

std::vector<mtbt::Packet> decode_all(const Feed& f) {
    std::vector<mtbt::Packet> out;
    std::span<const std::byte> rest(f.packets);
    while (!rest.empty()) {
        const auto len = static_cast<std::size_t>(*mtbt::next_packet_length(rest));
        mtbt::Packet p;
        REQUIRE(mtbt::decode_packet(rest.first(len), p) == mtbt::DecodeError::Ok);
        out.push_back(p);
        rest = rest.subspan(len);
    }
    return out;
}

// "N7" = new order 7, "T7/8" = trade buy 7 sell 8, ... in send order.
std::vector<std::string> summary(const std::vector<mtbt::Packet>& packets, std::size_t from = 0) {
    std::vector<std::string> out;
    for (std::size_t i = from; i < packets.size(); ++i) {
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&packets[i].body)) {
            out.push_back(static_cast<char>(o->type) + std::to_string(o->order_id) + ":" +
                          std::to_string(o->qty) + "@" + std::to_string(o->price));
        } else if (const auto* t = std::get_if<mtbt::TradeMsg>(&packets[i].body)) {
            out.push_back("T" + std::to_string(t->buy_id) + "/" + std::to_string(t->sell_id) + ":" +
                          std::to_string(t->qty) + "@" + std::to_string(t->price));
        }
    }
    return out;
}

// Messages sent by reconciling repair what the natural messages missed. Where the natural
// messages are complete, there must be none: otherwise a missing message would be hidden by
// its repair.
std::size_t repairs(const Feed& f) {
    return f.stats.reconcile_modify + f.stats.reconcile_new + f.stats.reconcile_cancel;
}

// Rebuilds every book from the packets and compares with the engine's final books.
void check_final(const Log& log, const Feed& f) {
    BookBuilder b{std::vector<std::int16_t>(log.streams)};
    for (const mtbt::Packet& p : decode_all(f)) {
        std::visit([&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, mtbt::OrderMsg> || std::is_same_v<T, mtbt::TradeMsg>) {
                b.apply(m);
            }
        }, p.body);
    }
    for (std::size_t s = 0; s < log.tokens.size(); ++s) {
        CHECK(b.token_hash(log.tokens[s]) == f.final_hash[s]);
        CHECK(b.token_orders(log.tokens[s]) == f.final_orders[s]);
    }
    CHECK(f.stats.event_mismatches == 0);
}

} // namespace

TEST_CASE("feed: the opening book is sent as N at the opening time", "[feed]") {
    Log log;
    log.reset(0);
    log.reset(1);
    log.insert(0, 11, Side::Buy, 100, 10);
    log.insert(1, 21, Side::Sell, 200, 5, 2, 2); // an iceberg: shows 2 of 5
    log.add(0, 12, Side::Buy, 99, 1);
    log.end(0);
    const Feed f = log.build();
    const auto p = decode_all(f);
    CHECK(f.opening_messages == 2);
    CHECK(f.stats.opening_orders == 2);
    CHECK(summary(p) == std::vector<std::string>{"N11:10@100", "N21:2@200", "N12:1@99"});
    CHECK(std::get<mtbt::OrderMsg>(p[0].body).timestamp == mtbt::jiffies_to_nanos(kOpen));
    CHECK(std::get<mtbt::OrderMsg>(p[2].body).timestamp == mtbt::jiffies_to_nanos(kOpen + 100));
    // Each stream numbers its own messages.
    CHECK(p[0].header == mtbt::Header{38, 1, 1});
    CHECK(p[1].header == mtbt::Header{38, 2, 1});
    CHECK(p[2].header == mtbt::Header{38, 1, 2});
    CHECK(f.last_seq == std::vector<std::int32_t>{0, 2, 1});
    CHECK(f.open_orders == std::vector<std::size_t>{1, 1});
    check_final(log, f);
}

TEST_CASE("feed: an aggressive order is sent before its trades", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 100, 5);
    log.insert(0, 2, Side::Sell, 101, 5);
    log.add(0, 3, Side::Buy, 101, 8);
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) ==
          std::vector<std::string>{"N3:8@101", "T3/1:5@100", "T3/2:3@101"});
    CHECK(repairs(f) == 0);
    check_final(log, f);
}

TEST_CASE("feed: an IOC remainder is cancelled with X", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 100, 5);
    log.add(0, 3, Side::Buy, 100, 8, OrderType::Ioc);
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) ==
          std::vector<std::string>{"N3:8@100", "T3/1:5@100", "X3:3@100"});
    CHECK(repairs(f) == 0); // the X is the natural one, not a repair
    check_final(log, f);
}

TEST_CASE("feed: market orders are never sent, only their trades", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 100, 5);
    log.insert(0, 2, Side::Sell, 100, 5);
    log.add(0, 3, Side::Buy, 0, 4, OrderType::Market);
    log.end(0);
    log.unpublished = {4}; // a market order Mode M sent as a protected IOC
    log.add(0, 4, Side::Buy, 100, 9, OrderType::Ioc);
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) ==
          std::vector<std::string>{"T3/1:4@100", "T4/1:1@100", "T4/2:5@100"});
    CHECK(f.stats.market_orders == 2);
    CHECK(repairs(f) == 0);
    check_final(log, f);
}

TEST_CASE("feed: a market remainder left resting appears as N", "[feed]") {
    Log log;
    log.unpublished = {3};
    log.add(0, 3, Side::Buy, 100, 4, OrderType::Ioc); // nothing to trade with
    log.insert(0, 3, Side::Buy, 100, 4);              // Mode M rests the remainder
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) == std::vector<std::string>{"N3:4@100"});
    CHECK(f.stats.reconcile_new == 1);
    check_final(log, f);
}

TEST_CASE("feed: an iceberg shows its slice, and a refill is sent as M", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 100, 10, 4, 4); // shows 4 of 10
    log.add(0, 2, Side::Buy, 100, 4);            // uses the slice up: a new one of 4
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f)) ==
          std::vector<std::string>{"N1:4@100", "N2:4@100", "T2/1:4@100", "M1:4@100"});
    CHECK(f.stats.reconcile_modify == 1);
    check_final(log, f);
}

TEST_CASE("feed: an aggressive iceberg is sent with its slice, then corrected", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 100, 3);
    log.add(0, 2, Side::Buy, 100, 10, OrderType::Limit, 4); // shows 4; trades 3, rests 7
    log.end(0);
    const Feed f = log.build();
    const auto msgs = summary(decode_all(f), f.opening_messages);
    REQUIRE(msgs.size() >= 2);
    CHECK(msgs[0] == "N2:4@100");
    CHECK(msgs[1] == "T2/1:3@100");
    check_final(log, f); // whatever correction is needed, the receiver ends equal
}

TEST_CASE("feed: modify is sent before the trades it causes", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 105, 5);
    log.insert(0, 2, Side::Buy, 100, 5);
    log.modify(0, 2, 105, 5); // now crosses
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) ==
          std::vector<std::string>{"M2:5@105", "T2/1:5@105"});
    CHECK(repairs(f) == 0);
    check_final(log, f);
}

TEST_CASE("feed: cancels and self-trade removals are sent as X", "[feed]") {
    Log log;
    log.insert(0, 1, Side::Sell, 105, 5);
    log.insert(0, 2, Side::Sell, 106, 5);
    log.cancel(0, 1);
    log.end(0);
    log.remove(0, 2);
    log.end(0);
    log.cancel(0, 99); // unknown: the engine rejects it, nothing is sent
    log.end(0);
    const Feed f = log.build();
    CHECK(summary(decode_all(f), f.opening_messages) == std::vector<std::string>{"X1:5@105", "X2:5@106"});
    CHECK(repairs(f) == 0);
    check_final(log, f);
}

TEST_CASE("feed: a re-sync cancels what the receiver holds, then sends the new book", "[feed]") {
    Log log;
    log.reset(0);
    log.insert(0, 1, Side::Sell, 105, 5);
    log.add(0, 2, Side::Buy, 100, 5);
    log.end(0);
    log.reset(0); // Mode M copies NSE's book
    log.insert(0, 1, Side::Sell, 105, 4);
    log.insert(0, 3, Side::Buy, 99, 7);
    log.add(0, 4, Side::Buy, 98, 1);
    log.end(0);
    const Feed f = log.build();
    const auto msgs = summary(decode_all(f), f.opening_messages);
    CHECK(msgs == std::vector<std::string>{"N2:5@100", "X1:5@105", "X2:5@100", "N1:4@105", "N3:7@99",
                                           "N4:1@98"});
    CHECK(f.stats.resyncs == 1);
    CHECK(f.stats.resync_cancels == 2);
    CHECK(f.stats.resync_orders == 2);
    check_final(log, f);
}

TEST_CASE("feed: event times must line up with the log", "[feed]") {
    Log log;
    log.add(0, 1, Side::Buy, 100, 1);
    log.end(0);
    log.times.push_back(kOpen + 999); // one time too many
    CHECK_THROWS(log.build());
    log.times.resize(0); // one too few
    CHECK_THROWS(log.build());
}

TEST_CASE("feed: random engine runs rebuild exactly from the feed", "[feed]") {
    for (const std::uint64_t seed : {1U, 2U, 3U, 4U}) {
        Log log;
        log.ticks = {5, 5, 5};
        log.tokens = {3, 1, 2}; // tokens need not follow symbol order
        log.streams = {0, 1, 2, 2};
        std::vector<testkit::OrderGenerator> gens;
        std::vector<std::size_t> live(3, 0); // a rough book size, which steers the cancel rate
        for (std::uint64_t s = 0; s < 3; ++s) {
            testkit::GeneratorConfig cfg;
            cfg.target_book_size = 60;
            gens.emplace_back(seed * 10 + s, cfg);
        }
        testkit::Rng pick(seed);
        OrderId id_offset[3] = {0, 1'000'000, 2'000'000}; // ids unique across instruments
        for (int i = 0; i < 6'000; ++i) {
            const auto s = static_cast<SymbolId>(pick.below(3));
            testkit::Command c = gens[s].next(live[s]);
            switch (c.kind) {
            case testkit::Command::Kind::New:
                c.order.id += id_offset[s];
                log.add(s, c.order.id, c.order.side, c.order.price, c.order.qty, c.order.type, c.order.disclosed);
                ++live[s];
                break;
            case testkit::Command::Kind::Cancel:
                log.cancel(s, c.id + id_offset[s]);
                live[s] = live[s] > 0 ? live[s] - 1 : 0;
                break;
            case testkit::Command::Kind::Modify:
                log.modify(s, c.id + id_offset[s], c.price, c.qty, c.disclosed);
                break;
            }
            log.end(s);
        }
        const Feed f = log.build();
        INFO("seed " << seed);
        CHECK(f.stats.trades > 100);
        CHECK(f.stats.reconcile_modify > 0); // icebergs were exercised
        check_final(log, f);
    }
}
