// Mode M (matching replay) on F&O days.
//
// Part 1: one hand-built day per rule the F&O adapter adds (src/replay/matching_replay.hpp):
// the disclosed-quantity field is ignored, spread orders stay out of the books, each leg of
// a multi-leg order is an IOC order whose difference is classified as multi-leg (never as a
// self-trade), and no market price band applies.
//
// Part 2: the synthetic F&O sample (fo_sample.hpp). Our engine wrote it, so Mode M must
// reproduce every trade and every book, legs and spreads included.

#include "fo_sample.hpp"
#include "nse/day.hpp"
#include "replay/matching_replay.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <vector>

using namespace nse;
using namespace nse::data;
using namespace nse::testing;
using nse::replay::MatchingReport;
using nse::replay::MatchingRules;
using nse::replay::MismatchClass;
using nse::replay::TradeKind;

namespace {

MatchingReport run(FoDay& d, const MatchingRules& rules = {}) {
    d.end();
    return replay::run_matching(d.day, {}, rules);
}

std::size_t of_class(const MatchingReport& r, MismatchClass c) { return r.by_class[static_cast<std::size_t>(c)]; }
std::size_t of_kind(const std::array<std::size_t, MatchingReport::kKinds>& a, TradeKind k) {
    return a[static_cast<std::size_t>(k)];
}

std::string first_example(const MatchingReport& r) {
    return r.examples.empty() ? std::string("no differences") : r.examples.front();
}

bool all_matched(const MatchingReport& r) {
    return r.events_fill_mismatch == 0 && r.events_book_mismatch == 0 && r.oracle.s2_failures() == 0;
}

} // namespace

// --- Part 1: hand-built days ----------------------------------------------------

TEST_CASE("Mode M F&O: the disclosed-quantity field is not an iceberg", "[matching][fo]") {
    // docs/rules/disclosed-quantity.md. Order 1 would show "50 of 200" in CM; NSE's F&O
    // trade takes 150 from it while order 2 waits behind it.
    for (const Segment segment : {Segment::Fo, Segment::Cm}) {
        FoDay d;
        d.day.segment = segment;
        const SymbolId fut = d.contract(kFut);
        d.rm(0, 1, fut, Activity::Entry, Side::Sell, 200, 146'000).disclosed = 50;
        d.rm(1, 2, fut, Activity::Entry, Side::Sell, 100, 146'000);
        d.rm(10, 3, fut, Activity::Entry, Side::Buy, 150, 146'000);
        d.trade(10, fut, 3, 1, 150, 146'000);
        const MatchingReport r = run(d);
        INFO((segment == Segment::Fo ? "F&O" : "CM") << ": " << first_example(r));
        if (segment == Segment::Fo) {
            CHECK(all_matched(r));
            CHECK(r.trades_matched == 1);
        } else {
            // CM's reading: 50 from order 1's slice, then 100 from order 2.
            CHECK(r.events_fill_mismatch == 1);
            CHECK(of_class(r, MismatchClass::DisclosedQty) == 1);
        }
    }
}

TEST_CASE("Mode M F&O: spread orders stay out of the books", "[matching][fo]") {
    FoDay d;
    const SymbolId near = d.contract(kFut);
    const SymbolId far = d.contract(kFarFut);
    d.rm(0, 1, near, Activity::Entry, Side::Buy, 550, 146'000);
    // Priced as the difference (Rs 2.05): as a plain order its sell leg would hit the bid.
    d.rm(5, 20, near, Activity::Entry, Side::Sell, 550, 205, Combination::Spread);
    d.rm(5, 20, far, Activity::Entry, Side::Buy, 550, 205, Combination::Spread);
    d.rm(6, 20, near, Activity::Modify, Side::Sell, 550, -105, Combination::Spread);
    d.rm(6, 20, far, Activity::Modify, Side::Buy, 550, -105, Combination::Spread);
    d.rm(7, 2, far, Activity::Entry, Side::Sell, 550, 147'000);
    const MatchingReport r = run(d);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.spread_events == 4);
    CHECK(r.events_with_our_trades == 0);
    CHECK(r.engine_rejections == 0);
}

TEST_CASE("Mode M F&O: each leg of a multi-leg order is an IOC order on its own contract",
          "[matching][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 1'100, 3'000);
    // Order 10 buys both legs under one number; the call leg takes half of order 2,
    // and the rest of order 2 stays.
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.trade(10, fut, 10, 1, 550, 146'000);
    d.trade(10, call, 10, 2, 550, 3'000);
    const MatchingReport r = run(d);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.multi_leg_events == 2);
    CHECK(of_kind(r.nse_trades_by_kind, TradeKind::MultiLeg) == 2);
    CHECK(of_kind(r.trades_matched_by_kind, TradeKind::MultiLeg) == 2);
}

TEST_CASE("Mode M F&O: a leg NSE stops is a multi-leg difference, not a self-trade",
          "[matching][fo]") {
    FoDay d;
    const SymbolId fut = d.contract(kFut);
    const SymbolId call = d.contract(kCall);
    d.rm(0, 1, fut, Activity::Entry, Side::Sell, 550, 146'000);
    d.rm(1, 2, call, Activity::Entry, Side::Sell, 550, 3'100);
    // The call leg can't fill, so NSE fills neither leg (all-or-none, PR 5.4). Order 1 is
    // cancelled 2 jiffies later: to the self-trade rule that looks like the same client.
    d.rm(10, 10, fut, Activity::Entry, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(10, 10, call, Activity::Entry, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.rm(11, 10, fut, Activity::Cancel, Side::Buy, 550, 146'000, Combination::TwoLeg);
    d.rm(11, 10, call, Activity::Cancel, Side::Buy, 550, 3'000, Combination::TwoLeg);
    d.rm(12, 1, fut, Activity::Cancel, Side::Sell, 550, 146'000);
    const MatchingReport r = run(d);
    INFO(first_example(r));
    CHECK(r.events_fill_mismatch == 1); // our future leg fills
    CHECK(of_class(r, MismatchClass::MultiLeg) == 1);
    CHECK(r.self_trade_events == 0);
    CHECK(r.oracle.s2_failures() == 0);
    CHECK(r.engine_rejections == 0);
}

TEST_CASE("Mode M F&O: no market price band", "[matching][fo]") {
    // docs/rules/market-price-protection.md: an F&O option sold at market trades 21.67%
    // below its last price (HINDALCO 61000 CE in the sample: 12.00 -> 9.40). CM's band
    // (3%, at least 50 paise) would stop it at 11.50.
    const auto build = [] {
        FoDay d;
        const SymbolId call = d.contract(kCall);
        d.rm(0, 1, call, Activity::Entry, Side::Sell, 1'400, 1'200);
        d.rm(1, 2, call, Activity::Entry, Side::Buy, 1'400, 1'200);
        d.trade(1, call, 2, 1, 1'400, 1'200); // last price 12.00
        d.rm(2, 3, call, Activity::Entry, Side::Buy, 1'400, 940);
        d.rm(10, 4, call, Activity::Entry, Side::Sell, 1'400, 0).market = true;
        d.trade(10, call, 3, 4, 1'400, 940);
        return d;
    };
    FoDay without_band = build();
    const MatchingReport r = run(without_band);
    INFO(first_example(r));
    CHECK(all_matched(r));
    CHECK(r.market_orders_protected == 0);

    FoDay cm_band = build();
    const MatchingReport banded = run(cm_band, {.market_protection_fo = true});
    CHECK(banded.events_fill_mismatch == 1);
    CHECK(of_class(banded, MismatchClass::MarketOrder) == 1);
}

// --- Part 2: the synthetic F&O sample ------------------------------------------------

TEST_CASE("Mode M F&O: the synthetic sample is reproduced trade for trade", "[matching][fo]") {
    for (const std::uint64_t seed : {1U, 2U, 3U}) {
        INFO("seed " << seed);
        FoSampleWriter w({kFut, kFarFut, kCall});
        build_fo_sample(w, seed);
        TempDir dir;
        const auto [orders, trades] = w.write(dir.path);
        const Day day = load_day(orders, trades, Segment::Fo);

        const MatchingReport r = replay::run_matching(day, {});
        INFO(first_example(r));
        CHECK(all_matched(r));
        CHECK(r.nse_trades == w.trades);
        CHECK(r.trades_matched_before_divergence == w.trades);
        CHECK(r.multi_leg_events == w.legs);
        CHECK(r.spread_events == w.spread_records);
        CHECK(r.engine_rejections == 0);
        CHECK(r.invariant_failures == 0);
        CHECK(of_kind(r.nse_trades_by_kind, TradeKind::MultiLeg) > 20);
    }
}
