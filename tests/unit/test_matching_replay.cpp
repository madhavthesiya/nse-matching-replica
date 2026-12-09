// Mode M (matching replay) on small hand-built days. Each test logs what NSE did, lets
// our engine decide the same events, and checks where the two agree. Most tests also
// turn the rule off, to show the difference it makes.

#include "day_builder.hpp"
#include "replay/matching_replay.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace nse;
using namespace nse::data;
using namespace nse::testing;
using nse::replay::MatchingReport;
using nse::replay::MatchingRules;
using nse::replay::MismatchClass;

namespace {

MatchingReport run(DayBuilder& d, const MatchingRules& rules = {}) {
    d.rm(1'000, 999'999, Activity::Entry, Side::Buy, 1, 5'000); // dropped: final jiffy
    return replay::run_matching(d.day, d.bhav, rules);
}

std::size_t of_class(const MatchingReport& r, MismatchClass c) { return r.by_class[static_cast<std::size_t>(c)]; }

std::string first_example(const MatchingReport& r) {
    return r.examples.empty() ? std::string("no differences") : r.examples.front();
}

bool all_matched(const MatchingReport& r) {
    return r.events_fill_mismatch == 0 && r.events_book_mismatch == 0 && r.oracle.s2_failures() == 0;
}

} // namespace

TEST_CASE("Mode M: a market buy trades only up to 3% above the last price") {
    // docs/rules/market-price-protection.md. No trade yet, so the last price is the
    // previous close, 100.00: the band ends at 103.00, and 104.00 is out of reach.
    const auto build = [] {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
        d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'200);
        d.rm(2, 3, Activity::Entry, Side::Sell, 10, 10'400);
        d.rm(10, 4, Activity::Entry, Side::Buy, 30, 0); // market
        d.rm_trade(11, 4, 1, 10, 10'000);
        d.rm_trade(12, 4, 2, 10, 10'200);
        d.rm(13, 4, Activity::Cancel, Side::Buy, 10, 0); // counter orders left: cancelled
        return d;
    };
    DayBuilder with = build();
    const MatchingReport r = run(with);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.market_orders_protected == 1);

    DayBuilder without = build();
    const MatchingReport off = run(without, {.market_protection_pct = 0});
    CHECK(off.events_fill_mismatch == 1); // sweeps 104.00 too
    CHECK(of_class(off, MismatchClass::MarketOrder) == 1);
}

TEST_CASE("Mode M: the band is at least the minimum absolute value") {
    // A cheap stock: last price 2.00, so 3% is 6 paise, but the band is 50 paise wide.
    const auto build = [] {
        DayBuilder d;
        d.bhav.front().prev_close = 200;
        d.rm(0, 1, Activity::Entry, Side::Sell, 10, 240);
        d.rm(10, 2, Activity::Entry, Side::Buy, 10, 0); // market
        d.rm_trade(11, 2, 1, 10, 240);
        return d;
    };
    DayBuilder with = build();
    const MatchingReport r = run(with);
    INFO(first_example(r));
    CHECK(all_matched(r));

    DayBuilder without = build();
    const MatchingReport off = run(without, {.market_protection_min = 0});
    CHECK(off.events_fill_mismatch == 1); // 2.40 is beyond 2.06
}

TEST_CASE("Mode M: a market remainder with no counter orders left rests at the best bid") {
    const auto build = [] {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Buy, 10, 9'990);
        d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
        d.rm(10, 3, Activity::Entry, Side::Buy, 30, 0); // market: 20 left, nothing to sell
        d.rm_trade(11, 3, 2, 10, 10'000);
        d.rm(20, 4, Activity::Entry, Side::Sell, 25, 9'990);
        d.rm_trade(21, 1, 4, 10, 9'990);
        d.rm_trade(22, 3, 4, 15, 9'990);
        return d;
    };
    DayBuilder with = build();
    const MatchingReport r = run(with);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.market_remainders_rested == 1);

    DayBuilder without = build(); // the Stage 1 rule: cancel the rest
    const MatchingReport off = run(without, {.market_protection_pct = 0});
    CHECK(off.events_book_mismatch == 1); // the remainder is missing from our book
}

TEST_CASE("Mode M: a stop-loss modified into a plain order goes into the book at once") {
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    auto& sl = d.rm(1, 2, Activity::Entry, Side::Buy, 10, 10'100);
    sl.stop_loss = true;
    sl.trigger = 10'050;
    d.rm(10, 2, Activity::Modify, Side::Buy, 10, 10'000); // the trigger is dropped
    d.rm_trade(11, 2, 1, 10, 10'000);
    const MatchingReport r = run(d);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.nse_trades == 1);
}

TEST_CASE("Mode M: an incoming order skips a resting order that NSE cancels at once") {
    // docs/rules/self-trade-prevention.md, "skip and continue": order 1 is the same
    // client's, so NSE passes it and trades order 2, then cancels order 1.
    const auto build = [] {
        DayBuilder d;
        d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
        d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
        d.rm(10, 3, Activity::Entry, Side::Buy, 10, 10'000);
        d.rm_trade(11, 3, 2, 10, 10'000);
        d.rm(12, 1, Activity::Cancel, Side::Sell, 10, 10'000);
        return d;
    };
    DayBuilder with = build();
    const MatchingReport r = run(with);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.self_trade_events == 1);
    CHECK(r.self_trade_removed == 1);

    DayBuilder without = build();
    const MatchingReport off = run(without, {.self_trade_prevention = false});
    CHECK(off.events_fill_mismatch == 1); // we trade order 1
}

TEST_CASE("Mode M: an IOC stopped at an order that stays is an inferred self-trade, not unexplained") {
    // NSE stops the IOC after 10 although order 2 at its price stays in the book: the
    // incoming order was cancelled ("cancel active"). Mode M cannot predict that.
    DayBuilder d;
    d.rm(0, 1, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(1, 2, Activity::Entry, Side::Sell, 10, 10'000);
    d.rm(10, 3, Activity::Entry, Side::Buy, 20, 10'000).ioc = true;
    d.rm_trade(11, 3, 1, 10, 10'000);
    d.rm(12, 3, Activity::Cancel, Side::Buy, 10, 10'000);
    const MatchingReport r = run(d);
    INFO(first_example(r));
    CHECK(r.events_fill_mismatch == 1);
    CHECK(of_class(r, MismatchClass::SelfTradeIncoming) == 1);
    CHECK(of_class(r, MismatchClass::Ioc) == 0);
    CHECK(of_class(r, MismatchClass::Other) == 0);
}
