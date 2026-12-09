// Mode O (oracle replay) on small hand-built days. Each test builds the events NSE
// would log, runs the oracle, and checks both the counters and the final book.

#include "day_builder.hpp"
#include "matching/order_book.hpp"
#include "replay/auction_replay.hpp"
#include "replay/oracle.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace nse;
using namespace nse::data;
using nse::replay::OracleReport;
using nse::replay::run_oracle;

using namespace nse::testing;

TEST_CASE("oracle: pre-open, auction, conversion, carry-over and a regular-market session") {
    DayBuilder d;
    // Pre-open collection.
    d.add(kPreOpen + 1, 1, Session::PreOpen, Activity::Entry, Side::Buy, 100, 10'000);
    d.add(kPreOpen + 2, 2, Session::PreOpen, Activity::Entry, Side::Sell, 60, 9'990);
    d.add(kPreOpen + 3, 3, Session::PreOpen, Activity::Entry, Side::Sell, 30, 0); // market
    d.add(kPreOpen + 4, 4, Session::PreOpen, Activity::Entry, Side::Sell, 20, 10'100);
    d.add(kPreOpen + 5, 5, Session::PreOpen, Activity::Entry, Side::Buy, 5, 0); // market
    // Auction at 10000, then NSE converts the unfilled market order 5 to a limit.
    d.trade(kAuction, Session::PreOpen, 1, 2, 60, 10'000);
    d.trade(kAuction, Session::PreOpen, 1, 3, 30, 10'000);
    d.add(kConvert, 5, Session::PreOpen, Activity::Modify, Side::Buy, 5, 10'000);

    // Regular market: a sell that trades with both carried bids.
    d.rm(0, 6, Activity::Entry, Side::Sell, 12, 10'000);
    d.rm_trade(3, 1, 6, 10, 10'000);
    d.rm_trade(4, 5, 6, 2, 10'000);
    // An IOC buy that takes the ask and has 10 left over, cancelled by NSE later.
    d.rm(10, 7, Activity::Entry, Side::Buy, 30, 10'100).ioc = true;
    d.rm_trade(12, 7, 4, 20, 10'100);
    d.rm(20, 7, Activity::Cancel, Side::Buy, 30, 10'100).ioc = true;
    // A resting sell, reduced in place, and a cancel of what is left of order 5.
    d.rm(30, 8, Activity::Entry, Side::Sell, 5, 10'200);
    d.rm(40, 8, Activity::Modify, Side::Sell, 3, 10'200);
    d.rm(50, 5, Activity::Cancel, Side::Buy, 3, 10'000);

    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.s2_failures() == 0);
    CHECK(r.po_auction_trades == 2);
    CHECK(r.po_conversions == 1);
    CHECK(r.carried_orders == 3); // 1 (10 left), 4, 5
    CHECK(r.carried_still_market == 0);
    CHECK(r.resting_orders_at_open == 3);
    CHECK(r.rm_trades_applied == 3);
    CHECK(r.max_trade_lag == 4);
    CHECK(r.ioc_remainders == 1);
    CHECK(r.ioc_remainders_cancelled == 1);
    CHECK(r.rm_events_final_jiffy == 1);
    CHECK(r.resting_orders_at_end == 1); // order 8, 3 @ 102.00
    CHECK(r.parked_at_end == 0);
}

TEST_CASE("oracle: the book hash is a function of the book only") {
    DayBuilder a;
    a.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    DayBuilder b;
    b.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    b.rm(5, 2, Activity::Entry, Side::Buy, 4, 9'000);
    b.rm(6, 2, Activity::Cancel, Side::Buy, 4, 9'000);
    DayBuilder c;
    c.rm(0, 1, Activity::Entry, Side::Sell, 11, 10'000);
    CHECK(a.run().book_hash_at_end == b.run().book_hash_at_end);
    CHECK(a.run().book_hash_at_end != c.run().book_hash_at_end);
}

TEST_CASE("oracle: a fill larger than the resting order is an overfill") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 20, 10'000);
    d.rm_trade(11, 2, 1, 15, 10'000);
    const OracleReport r = d.run();
    CHECK(r.overfills == 1);
    CHECK(r.s2_failures() == 1);
}

TEST_CASE("oracle: a trade with an order that was never seen is reported") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm_trade(5, 77, 1, 5, 10'000);
    const OracleReport r = d.run();
    CHECK(r.unknown_trade_parties == 1);
    REQUIRE_FALSE(r.problems.empty());
}

TEST_CASE("oracle: a resting order trading away from its price is reported") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 10, 10'100);
    d.rm_trade(11, 2, 1, 10, 10'050);
    const OracleReport r = d.run();
    CHECK(r.resting_price_mismatches == 1);
    CHECK(r.resting_orders_at_end == 0);
}

TEST_CASE("oracle: a limit order that should have traded but didn't crosses the book") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 10, 10'100); // no trade logged
    const OracleReport r = d.run();
    CHECK(r.crossed == 1);
    CHECK(r.parked_at_end == 1);
}

TEST_CASE("oracle: an IOC remainder with no cancel record is unresolved") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 30, 10'000).ioc = true;
    d.rm_trade(12, 2, 1, 10, 10'000);
    const OracleReport r = d.run();
    CHECK(r.ioc_remainders == 1);
    CHECK(r.ioc_unresolved == 1);
}

TEST_CASE("oracle: an IOC remainder near the cut is a boundary effect, not a failure") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(990, 2, Activity::Entry, Side::Buy, 30, 10'000).ioc = true;
    d.rm_trade(992, 2, 1, 10, 10'000);
    const OracleReport r = d.run(1'000);
    CHECK(r.ioc_unresolved == 0);
    CHECK(r.s2_failures() == 0);
}

TEST_CASE("oracle: events and trades in the final jiffy are dropped") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(1'000, 2, Activity::Entry, Side::Buy, 10, 10'000); // same jiffy as the cut
    d.rm_trade(1'002, 2, 1, 10, 10'000);
    const OracleReport r = d.run(1'000);
    CHECK(r.rm_events_final_jiffy == 2);
    CHECK(r.rm_trades_boundary == 1);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1);
}

TEST_CASE("oracle: a stop-loss waits parked, then rests once it is triggered") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Buy, 5, 9'900);
    auto& sl = d.rm(5, 2, Activity::Entry, Side::Sell, 10, 9'800);
    sl.stop_loss = true;
    sl.trigger = 9'900;
    // Order 3 trades at 99.00, which triggers the stop-loss: it takes the last 4 of
    // the bid, and its other 6 rest as an ask at its limit, 98.00. NSE logs both
    // trades under order 3's event.
    d.rm(20, 3, Activity::Entry, Side::Sell, 1, 9'900);
    d.rm_trade(21, 1, 3, 1, 9'900);
    d.rm_trade(22, 1, 2, 4, 9'900);
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.stop_loss_parked == 1);
    CHECK(r.stop_loss_activated == 1);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1);
    CHECK(r.parked_at_end == 0);
}

TEST_CASE("oracle: a repeated entry record is a stop-loss trigger") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Buy, 10, 9'900);
    for (const Jiffies t : {Jiffies{5}, Jiffies{6}}) { // entry, then the trigger record
        auto& sl = d.rm(t, 2, Activity::Entry, Side::Sell, 4, 9'800);
        sl.stop_loss = true;
        sl.trigger = 9'900;
    }
    d.rm_trade(7, 1, 2, 4, 9'900);
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.stop_loss_parked == 1);
    CHECK(r.stop_loss_trigger_records == 1);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1); // order 1, 6 left
    CHECK(r.parked_at_end == 0);
}

TEST_CASE("oracle: a triggered stop-loss that does not fill rests as a limit order") {
    DayBuilder d;
    for (const Jiffies t : {Jiffies{5}, Jiffies{6}}) {
        auto& sl = d.rm(t, 2, Activity::Entry, Side::Sell, 4, 9'800);
        sl.stop_loss = true;
    }
    const OracleReport r = d.run();
    CHECK(r.stop_loss_trigger_records == 1);
    CHECK(r.resting_orders_at_end == 1);
    CHECK(r.s2_failures() == 0);
}

TEST_CASE("oracle: self-trade prevention cancels the resting order, no trade") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 5, 10'000); // same client: no trade
    d.rm(11, 1, Activity::Cancel, Side::Sell, 10, 10'000);
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.self_trade_events == 1);
    CHECK(r.self_trade_cancels == 1);
    CHECK(r.max_self_trade_lag == 1);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1); // order 2
    CHECK(r.parked_at_end == 0);
}

TEST_CASE("oracle: a cross is not excused by a cancel that comes too late") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 5, 10'000);
    d.rm(40, 1, Activity::Cancel, Side::Sell, 10, 10'000); // 30 jiffies later
    const OracleReport r = d.run();
    CHECK(r.self_trade_events == 0);
    CHECK(r.crossed == 1);
}

TEST_CASE("oracle: a cross is not excused unless every crossed order is cancelled") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(1, 3, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 2, Activity::Entry, Side::Buy, 5, 10'000);
    d.rm(11, 1, Activity::Cancel, Side::Sell, 10, 10'000); // order 3 is never cancelled
    const OracleReport r = d.run();
    CHECK(r.self_trade_events == 0);
    CHECK(r.crossed == 1);
}

TEST_CASE("oracle: a market remainder with no counter orders left rests at the best bid") {
    // docs/rules/market-price-protection.md: NSE keeps the rest of a market day order as
    // a limit order at the best price on its own side, behind the orders already there.
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Buy, 10, 9'990);
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 3, Activity::Entry, Side::Buy, 30, 0); // market
    d.rm_trade(11, 3, 2, 10, 10'000);
    d.rm(20, 4, Activity::Entry, Side::Sell, 25, 9'990);
    d.rm_trade(21, 1, 4, 10, 9'990);
    d.rm_trade(22, 3, 4, 15, 9'990); // the remainder trades as a resting bid
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.market_remainders_rested == 1);
    CHECK(r.market_remainders == 0);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1); // order 3, 5 left
    CHECK(r.parked_at_end == 0);
}

TEST_CASE("oracle: a market remainder is cancelled while counter orders are left") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'500); // beyond the band
    d.rm(10, 3, Activity::Entry, Side::Buy, 30, 0);       // market
    d.rm_trade(11, 3, 1, 10, 10'000);
    d.rm(12, 3, Activity::Cancel, Side::Buy, 20, 0);
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.market_remainders == 1);
    CHECK(r.market_remainders_referenced == 1);
    CHECK(r.market_remainders_rested == 0);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 1); // order 2
}

namespace {

// An IOC buy for 20 that NSE stops after 10, although order 2 at its price is left.
DayBuilder ioc_stopped_early() {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 3, Activity::Entry, Side::Buy, 20, 10'000).ioc = true;
    d.rm_trade(11, 3, 1, 10, 10'000);
    d.rm(12, 3, Activity::Cancel, Side::Buy, 10, 10'000);
    return d;
}

} // namespace

TEST_CASE("oracle: an IOC stopped at an order NSE cancels at once is the resting side's self-trade") {
    DayBuilder d = ioc_stopped_early();
    d.rm(13, 2, Activity::Cancel, Side::Sell, 10, 10'000);
    const OracleReport r = d.run();
    CHECK(r.ioc_stopped_resting_cancelled == 1);
    CHECK(r.ioc_stopped_incoming_cancelled == 0);
    CHECK(r.s2_failures() == 0);
}

TEST_CASE("oracle: an IOC stopped at an order that stays is the incoming side's self-trade") {
    // docs/rules/self-trade-prevention.md, "cancel active": the BHARTIARTL case.
    DayBuilder d = ioc_stopped_early();
    d.rm(500, 2, Activity::Cancel, Side::Sell, 10, 10'000); // far outside the window
    const OracleReport r = d.run();
    CHECK(r.ioc_stopped_resting_cancelled == 0);
    CHECK(r.ioc_stopped_incoming_cancelled == 1);
    CHECK(r.s2_failures() == 0);
    REQUIRE_FALSE(r.problems.empty());
    CHECK(r.problems.front().find("IOC 3 stopped with 10 left") != std::string::npos);
}

TEST_CASE("oracle: the tail of a sweep past the trade horizon is still applied") {
    DayBuilder d;
    for (OrderId i = 0; i < 30; ++i) {
        d.rm(static_cast<Jiffies>(i), 100 + i, Activity::Entry, Side::Sell, 1, 10'000);
    }
    // A buy just before the cut sweeps all 30; NSE stamps each fill 1 jiffy later,
    // so the last one lands past window_end + 20.
    d.rm(990, 2, Activity::Entry, Side::Buy, 30, 10'000);
    for (OrderId i = 0; i < 30; ++i) {
        d.rm_trade(992 + static_cast<Jiffies>(i), 2, 100 + i, 1, 10'000);
    }
    const OracleReport r = d.run(1'000);
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.rm_trades_applied == 30);
    CHECK(r.rm_trades_sweep_tail == 1);
    CHECK(r.max_first_fill_lag == 2);
    CHECK(r.max_trade_lag == 31);
    CHECK(r.s2_failures() == 0);
    CHECK(r.resting_orders_at_end == 0);
}

// --- Disclosed quantity (icebergs), docs/rules/disclosed-quantity.md ------------

namespace {

// Runs the oracle event by event and returns the book at the end.
std::vector<RestingOrder> end_book(DayBuilder& d, const nse::replay::OracleRules& rules = {}) {
    d.rm(1'000, 999'999, Activity::Entry, Side::Buy, 1, 5'000); // dropped: final jiffy
    nse::replay::OracleReplay replay(d.day, d.bhav, rules);
    replay.open();
    for (const std::size_t i : replay.regular_events()) {
        replay.step(i);
    }
    return replay.book(d.sym).snapshot();
}

} // namespace

TEST_CASE("iceberg: a fill bigger than the shown slice while others wait is reported") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 100, 10'000).disclosed = 10;
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 3, Activity::Entry, Side::Buy, 15, 10'000);
    d.rm_trade(11, 3, 1, 15, 10'000); // only 10 were shown and order 2 waits
    const OracleReport r = d.run();
    CHECK(r.fills_over_visible == 1);
}

TEST_CASE("iceberg: a used-up slice goes to the back, so two icebergs take turns") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 100, 10'000).disclosed = 10;
    d.rm(1, 2, Activity::Entry, Side::Sell, 50, 10'000).disclosed = 5;
    d.rm(10, 3, Activity::Entry, Side::Buy, 25, 10'000);
    d.rm_trade(11, 3, 1, 10, 10'000);
    d.rm_trade(12, 3, 2, 5, 10'000);
    d.rm_trade(13, 3, 1, 10, 10'000);
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.s2_failures() == 0);
    CHECK(r.fills_over_visible == 0);
    CHECK(r.iceberg_replenishments == 3);
    CHECK(r.iceberg_fills == 3);
}

TEST_CASE("iceberg: the queue after the slices are used up") {
    auto build = [] {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Sell, 100, 10'000).disclosed = 10;
        d.rm(1, 2, Activity::Entry, Side::Sell, 50, 10'000).disclosed = 5;
        d.rm(10, 3, Activity::Entry, Side::Buy, 25, 10'000);
        d.rm_trade(11, 3, 1, 10, 10'000);
        d.rm_trade(12, 3, 2, 5, 10'000);
        d.rm_trade(13, 3, 1, 10, 10'000);
        return d;
    };
    DayBuilder requeue = build();
    CHECK(end_book(requeue) == std::vector<RestingOrder>{{Side::Sell, 10'000, 2, 45},
                                                         {Side::Sell, 10'000, 1, 80}});
    DayBuilder keep = build();
    CHECK(end_book(keep, {.iceberg_requeue = false}) ==
          std::vector<RestingOrder>{{Side::Sell, 10'000, 1, 80}, {Side::Sell, 10'000, 2, 45}});
}

TEST_CASE("iceberg: fills on the way in use up the first slice") {
    // Order 2 (100, showing 10) takes 4 as the aggressor, so it rests showing 6:
    // the next seller gets 6 from it and the rest from order 5 behind it.
    auto build = [](Qty fill_from_2) {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Sell, 4, 10'000);
        d.rm(10, 2, Activity::Entry, Side::Buy, 100, 10'000).disclosed = 10;
        d.rm_trade(11, 2, 1, 4, 10'000);
        d.rm(20, 5, Activity::Entry, Side::Buy, 50, 10'000);
        d.rm(30, 6, Activity::Entry, Side::Sell, 7, 10'000);
        d.rm_trade(31, 2, 6, fill_from_2, 10'000);
        if (fill_from_2 < 7) {
            d.rm_trade(32, 5, 6, 7 - fill_from_2, 10'000);
        }
        return d.run();
    };
    const OracleReport right = build(6);
    INFO((right.problems.empty() ? std::string("no problems") : right.problems.front()));
    CHECK(right.s2_failures() == 0);
    CHECK(right.fills_over_visible == 0);
    CHECK(build(7).fills_over_visible == 1); // 10 would have been shown without the rule
}

TEST_CASE("iceberg: a fill that uses up a slice brings a full one; the extra does not carry") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Buy, 100, 10'000).disclosed = 10;
    d.rm(10, 2, Activity::Entry, Side::Sell, 15, 10'000);
    d.rm_trade(11, 1, 2, 15, 10'000); // alone at its price: allowed past the slice
    d.rm(20, 3, Activity::Entry, Side::Buy, 50, 10'000);
    d.rm(30, 4, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm_trade(31, 1, 4, 10, 10'000); // a full 10, not 5
    const OracleReport r = d.run();
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.s2_failures() == 0);
    CHECK(r.fills_over_visible_alone == 1);
    CHECK(r.fills_over_visible == 0);
}

TEST_CASE("iceberg: a modify keeps a partly used slice only if the disclosed size is unchanged") {
    // Order 1 (100, showing 10) loses 3, then moves price. Order 5 rests behind it.
    // A seller of 10 then takes 7 from order 1 if the slice carried, 10 if it is new.
    auto build = [](Qty new_disclosed, Qty fill_from_1) {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Buy, 100, 10'000).disclosed = 10;
        d.rm(10, 2, Activity::Entry, Side::Sell, 3, 10'000);
        d.rm_trade(11, 1, 2, 3, 10'000);
        d.rm(20, 1, Activity::Modify, Side::Buy, 97, 10'005).disclosed = new_disclosed;
        d.rm(30, 5, Activity::Entry, Side::Buy, 50, 10'005);
        d.rm(40, 6, Activity::Entry, Side::Sell, 10, 10'005);
        d.rm_trade(41, 1, 6, fill_from_1, 10'005);
        if (fill_from_1 < 10) {
            d.rm_trade(42, 5, 6, 10 - fill_from_1, 10'005);
        }
        return d.run();
    };
    const OracleReport same = build(10, 7);
    INFO((same.problems.empty() ? std::string("no problems") : same.problems.front()));
    CHECK(same.s2_failures() == 0);
    CHECK(same.fills_over_visible == 0);
    CHECK(build(10, 10).fills_over_visible == 1);
    CHECK(build(20, 10).fills_over_visible == 0); // a new size: a fresh slice of 20
}

namespace {

// A pre-open book where NSE's auction ran at 100.00: market orders fill last.
DayBuilder auction_day() {
    DayBuilder d;
    d.add(kPreOpen + 1, 1, Session::PreOpen, Activity::Entry, Side::Buy, 5, 0); // market
    d.add(kPreOpen + 2, 2, Session::PreOpen, Activity::Entry, Side::Buy, 5, 10'100);
    d.add(kPreOpen + 3, 3, Session::PreOpen, Activity::Entry, Side::Buy, 5, 10'000);
    d.add(kPreOpen + 4, 4, Session::PreOpen, Activity::Entry, Side::Sell, 12, 10'000);
    d.add(kPreOpen + 5, 5, Session::PreOpen, Activity::Entry, Side::Sell, 3, 0); // market
    d.add(kPreOpen + 6, 6, Session::PreOpen, Activity::Entry, Side::Sell, 7, 10'200);
    return d;
}

} // namespace

TEST_CASE("Mode A: our auction matches NSE's and gives the same 09:15 book") {
    DayBuilder d = auction_day();
    d.trade(kAuction + 0, Session::PreOpen, 2, 4, 5, 10'000);
    d.trade(kAuction + 1, Session::PreOpen, 3, 4, 5, 10'000);
    d.trade(kAuction + 2, Session::PreOpen, 1, 4, 2, 10'000);
    d.trade(kAuction + 3, Session::PreOpen, 1, 5, 3, 10'000);
    d.rm(500, 999'999, Activity::Entry, Side::Buy, 1, 5'000); // the final-jiffy event
    const auto r = nse::replay::run_auction(d.day, d.bhav);
    INFO((r.problems.empty() ? std::string("no problems") : r.problems.front()));
    CHECK(r.nse_auctions == 1);
    CHECK(r.price_match == 1);
    CHECK(r.volume_match == 1);
    CHECK(r.order_qty_match == 5);
    CHECK(r.fill_lists_exact == 1);
    CHECK(r.s3_failures() == 0);
    CHECK(r.s4_failures() == 0);
    CHECK(r.book_at_open_identical);
    CHECK(r.oracle.s2_failures() == 0);
    CHECK(r.oracle.resting_orders_at_open == 1); // only the 102.00 sell is left
}

TEST_CASE("Mode A: the same quantities in a different order fail only the exact-list check") {
    DayBuilder d = auction_day();
    // NSE fills the market buy before the 100.00 limit buy (not what our rule does), but
    // every order still ends with the same filled quantity.
    d.trade(kAuction + 0, Session::PreOpen, 2, 4, 5, 10'000);
    d.trade(kAuction + 1, Session::PreOpen, 1, 4, 5, 10'000);
    d.trade(kAuction + 2, Session::PreOpen, 3, 4, 2, 10'000);
    d.trade(kAuction + 3, Session::PreOpen, 3, 5, 3, 10'000);
    d.rm(500, 999'999, Activity::Entry, Side::Buy, 1, 5'000);
    const auto r = nse::replay::run_auction(d.day, d.bhav);
    CHECK(r.price_match == 1);
    CHECK(r.s4_failures() == 0);
    CHECK(r.fill_lists_exact == 0);
}

TEST_CASE("Mode A: a different filled quantity is an S4 failure") {
    DayBuilder d = auction_day();
    // NSE fills the 102.00 sell instead of the market sell: impossible at 100.00 under our
    // model, and both orders' quantities differ.
    d.trade(kAuction + 0, Session::PreOpen, 2, 4, 5, 10'000);
    d.trade(kAuction + 1, Session::PreOpen, 3, 4, 5, 10'000);
    d.trade(kAuction + 2, Session::PreOpen, 1, 4, 2, 10'000);
    d.trade(kAuction + 3, Session::PreOpen, 1, 6, 3, 10'000);
    d.rm(500, 999'999, Activity::Entry, Side::Buy, 1, 5'000);
    const auto r = nse::replay::run_auction(d.day, d.bhav);
    CHECK(r.price_match == 1);
    CHECK(r.s4_failures() == 2); // order 5 (we fill 3, NSE 0) and order 6 (the reverse)
    CHECK(r.fill_lists_exact == 0);
    CHECK_FALSE(r.problems.empty());
    CHECK_FALSE(r.book_at_open_identical);
}

TEST_CASE("Mode A: a price where NSE had no auction is reported") {
    DayBuilder d = auction_day(); // crossed book, but NSE logged no auction trades
    d.rm(500, 999'999, Activity::Entry, Side::Buy, 1, 5'000);
    const auto r = nse::replay::run_auction(d.day, d.bhav);
    CHECK(r.ours_only == 1);
    CHECK(r.s3_failures() == 1);
}
