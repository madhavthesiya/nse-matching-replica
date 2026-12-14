// Mode O (oracle replay) on F&O days.
//
// Part 1: small hand-built days for what F&O adds: multi-leg orders (one order number,
// one leg per contract), spread orders (kept out of the regular books) and the
// disclosed-quantity field (not an iceberg in F&O).
//
// Part 2: the synthetic F&O sample (fo_sample.hpp) loaded back with load_day and replayed
// by Mode O. Each contract's book must come out exactly as the engine left it.

#include "fo_sample.hpp"
#include "nse/day.hpp"
#include "replay/oracle.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace nse;
using namespace nse::data;
using namespace nse::testing;
using nse::replay::OracleReplay;
using nse::replay::OracleReport;

namespace {

OracleReport run(FoDay& d) {
    d.end();
    return replay::run_oracle(d.day, {});
}

// Runs event by event; returns the report and every book at the end.
OracleReport run(FoDay& d, std::vector<std::vector<RestingOrder>>& books) {
    d.end();
    OracleReplay replay(d.day, {});
    replay.open();
    for (const std::size_t i : replay.regular_events()) {
        replay.step(i);
    }
    for (SymbolId s = 0; s < d.day.instruments.size(); ++s) {
        books.push_back(replay.book(s).snapshot());
    }
    return replay.finish();
}

std::string first_problem(const OracleReport& r) {
    return r.problems.empty() ? std::string("no problems") : r.problems.front();
}

} // namespace

// --- Part 1: hand-built days ----------------------------------------------------

TEST_CASE("oracle F&O: each leg of a multi-leg order is its own order on its own contract",
          "[oracle][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'000);
    // 2-leg order 10 buys both; NSE logs one entry per leg, same number, same jiffy, and
    // F&O trades carry the jiffy of the event that caused them.
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.trade(10, fut, 10, 1, 550, 146'000);
    d.trade(10, call, 10, 2, 550, 3'000);

    const OracleReport r = run(d);
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.rm_trades_applied == 2);
    CHECK(r.multi_leg_entries == 2);
    CHECK(r.max_first_fill_lag == 0);
    CHECK(r.ioc_remainders == 0);
    CHECK(r.resting_orders_at_end == 0);
}

TEST_CASE("oracle F&O: an unfilled leg is counted apart from IOC self-trade cases",
          "[oracle][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'100);
    // The future leg could fill, the call leg can't (its limit is below the ask), and
    // NSE cancels both legs: the multi-leg rule (docs/rules/multi-leg-orders.md).
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.rm(11, 10, fut, Activity::Cancel, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(11, 10, call, Activity::Cancel, Side::Buy, 550, 3'000, Combination::TwoLeg);

    const OracleReport r = run(d);
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.ioc_remainders == 2);
    CHECK(r.ioc_remainders_cancelled == 2);
    CHECK(r.legs_stopped_crossing == 1);
    CHECK(r.ioc_stopped_incoming_cancelled == 0);
    CHECK(r.ioc_stopped_resting_cancelled == 0);
    CHECK(r.resting_orders_at_end == 2);
    CHECK(r.multi_leg_orders == 1);
    CHECK(r.multi_leg_not_independent == 1);
    CHECK(r.multi_leg_full + r.multi_leg_partial == 0);
    CHECK(r.multi_leg_rule_failures == 0);
}

TEST_CASE("oracle F&O: multi-leg fills that break the rule are counted", "[oracle][fo]") {
    // As if NSE had traded the future leg alone, though the call leg can't fill.
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'100);
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.trade(10, fut, 10, 1, 550, 146'000);
    d.rm(11, 10, call, Activity::Cancel, Side::Buy, 550, 3'000, Combination::TwoLeg);

    const OracleReport r = run(d);
    CHECK(r.s2_failures() == 0); // the trade itself is consistent with the books
    CHECK(r.multi_leg_orders == 1);
    CHECK(r.multi_leg_rule_failures == 1);
    CHECK(r.multi_leg_full + r.multi_leg_partial == 0);
}

TEST_CASE("oracle F&O: spread orders stay out of the regular books", "[oracle][fo]") {
    FoDay d;
    const SymbolId near = d.contract(kFut);
    const SymbolId far = d.contract(kFarFut);
    d.rm(0, 1, near, Activity::Entry, Side::Buy, 550, 146'000);
    // A calendar spread: sell near, buy far, priced as the difference (Rs 2.05). In the
    // regular book its sell leg would cross the bid at Rs 1,460.
    d.rm(5, 20, near, Activity::Entry, Side::Sell, 550, 205, Combination::Spread);
    d.rm(5, 20, far, Activity::Entry, Side::Buy, 550, 205, Combination::Spread);
    d.rm(6, 20, near, Activity::Modify, Side::Sell, 550, -105, Combination::Spread);
    d.rm(6, 20, far, Activity::Modify, Side::Buy, 550, -105, Combination::Spread);
    d.rm(7, 2, far, Activity::Entry, Side::Sell, 550, 147'000);

    std::vector<std::vector<RestingOrder>> books;
    const OracleReport r = run(d, books);
    INFO(first_problem(r));
    CHECK(r.s2_failures() == 0);
    CHECK(r.spread_records == 4);
    CHECK(r.spread_fills == 0);
    CHECK(books[near] == std::vector<RestingOrder>{{Side::Buy, 146'000, 1, 550}});
    CHECK(books[far] == std::vector<RestingOrder>{{Side::Sell, 147'000, 2, 550}});
    CHECK(r.parked_at_end == 2); // the two spread legs
}

TEST_CASE("oracle F&O: the disclosed-quantity field is not an iceberg slice", "[oracle][fo]") {
    // Order 1 shows "50 of 200". A fill of 150 from it while order 2 waits behind it
    // breaks CM's iceberg rule; in F&O it is an ordinary fill and order 1 keeps its place.
    for (const Segment segment : {Segment::Fo, Segment::Cm}) {
        FoDay d;
        d.day.segment = segment;
        const SymbolId fut = d.contract(kFut);
        d.rm(0, 1, fut, Activity::Entry, Side::Sell, 200, 146'000).disclosed = 50;
        d.rm(1, 2, fut, Activity::Entry, Side::Sell, 100, 146'000);
        d.rm(10, 3, fut, Activity::Entry, Side::Buy, 150, 146'000);
        d.trade(10, fut, 3, 1, 150, 146'000);

        std::vector<std::vector<RestingOrder>> books;
        const OracleReport r = run(d, books);
        INFO((segment == Segment::Fo ? "F&O" : "CM"));
        CHECK(r.s2_failures() == 0);
        if (segment == Segment::Fo) {
            CHECK(r.iceberg_fills == 0);
            CHECK(r.fills_over_visible == 0);
            CHECK(books[fut] == std::vector<RestingOrder>{{Side::Sell, 146'000, 1, 50},
                                                          {Side::Sell, 146'000, 2, 100}});
        } else {
            CHECK(r.iceberg_fills == 1);
            CHECK(r.fills_over_visible == 1);
        }
    }
}

// --- Part 2: a synthetic F&O sample through the whole path -------------------------

TEST_CASE("oracle F&O: a synthetic sample written in NSE's layout replays to the engine's books",
          "[oracle][fo]") {
    for (const std::uint64_t seed : {1U, 2U, 3U}) {
        INFO("seed " << seed);
        FoSampleWriter w({kFut, kFarFut, kCall});
        build_fo_sample(w, seed);

        TempDir dir;
        const auto [orders, trades] = w.write(dir.path);
        const Day day = load_day(orders, trades, Segment::Fo);
        REQUIRE(day.orders.size() == w.order_records());
        REQUIRE(day.trades.size() == w.trades);
        REQUIRE(day.contracts.size() == 3);
        // The loader numbers contracts in order of first appearance; map ours to its ids.
        const Contract contracts[] = {kFut, kFarFut, kCall};
        std::vector<SymbolId> id_of(3);
        for (SymbolId s = 0; s < 3; ++s) {
            const Contract& c = contracts[s];
            const auto found = day.instruments.find(c.symbol, contract_series(c));
            REQUIRE(found.has_value());
            id_of[s] = *found;
        }

        OracleReplay replay(day, {});
        replay.open();
        for (const std::size_t i : replay.regular_events()) {
            replay.step(i);
        }
        for (SymbolId s = 0; s < 3; ++s) {
            INFO("contract " << s);
            CHECK(replay.book(id_of[s]).snapshot() == w.book(s).snapshot());
        }
        const OracleReport r = replay.finish();
        INFO(first_problem(r));
        CHECK(r.s2_failures() == 0);
        CHECK(r.rm_trades_applied == w.trades);
        CHECK(r.max_first_fill_lag == 0);
        CHECK(r.ioc_remainders == w.iocs_cancelled);
        CHECK(r.ioc_remainders_cancelled == w.iocs_cancelled);
        CHECK(r.multi_leg_entries == w.legs);
        // The writer's engine follows the multi-leg rule, so the oracle finds it everywhere.
        CHECK(r.multi_leg_orders == w.multi_leg_orders);
        CHECK(r.multi_leg_rule_failures == 0);
        CHECK(r.multi_leg_full + r.multi_leg_partial == w.multi_leg_traded);
        CHECK(r.multi_leg_partial == w.multi_leg_partial);
        CHECK(r.legs_stopped_crossing > 0);
        CHECK(r.spread_records == w.spread_records);
        CHECK(r.spread_fills == 0);
        // The sample exercises what it is meant to.
        CHECK(w.trades > 300);
        CHECK(w.legs > 100);
        CHECK(w.spread_records > 20);
    }
}
