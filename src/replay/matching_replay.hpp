#pragma once

// Mode M (matching replay, plan section 10.4): from the 09:15 book, every regular-market
// order event goes to OUR engine, which decides the trades itself. After each event the
// engine's fills are compared with NSE's, in order, as (buy, sell, price, quantity), and
// the engine's book for that instrument with NSE's (from the oracle, stepped in lockstep).
//
// Re-sync: at any difference the event is classified, and the engine's book for that
// instrument is replaced by NSE's, so one unknown rule doesn't poison every later trade.
// Two headline numbers come out: trades matched before each instrument's first divergence,
// and trades matched with re-sync.

#include "nse/day.hpp"
#include "replay/oracle.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace nse::replay {

// Why an event's result differed from NSE's (the first class that applies).
enum class MismatchClass : std::uint8_t {
    SelfTrade,        // NSE prevented a self-trade (the oracle saw it): known exception
    SelfTradeIncoming, // NSE stopped an IOC at orders that stay in the book: self-trade
                       // prevention cancelling the incoming order (inferred, no client IDs)
    StopLoss,         // the event is a stop-loss entry, trigger or modify
    DisclosedQty,     // an order involved shows less than its full quantity (iceberg)
    MarketOrder,      // the event is a market order
    MarketRemainder,  // NSE traded or referenced an order our engine had already dropped
    Modify,           // the event is a modify
    Ioc,              // the event is an IOC order
    Other,            // a plain limit order or cancel: unexplained
    Count
};
const char* to_string(MismatchClass c);

struct MatchingReport {
    std::size_t events = 0;
    std::size_t events_with_nse_trades = 0;
    std::size_t events_with_our_trades = 0;
    std::size_t events_matched = 0;        // same fills (both may be empty) and the same book after
    std::size_t events_fill_mismatch = 0;  // different fills
    std::size_t events_book_mismatch = 0;  // same fills, but the books differ afterwards

    std::size_t nse_trades = 0;
    std::size_t trades_matched = 0;                   // NSE trades in events whose fills matched
    std::size_t trades_matched_before_divergence = 0; // per instrument, until its first difference
    std::size_t instruments_traded = 0;               // instruments with NSE trades in the window
    std::size_t instruments_never_diverged = 0;       // of those

    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> by_class{};
    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> trades_by_class{};
    std::vector<std::string> examples; // the first few differences of each class, described

    std::size_t self_trade_events = 0;  // incoming orders that passed a same-client order
    std::size_t self_trade_removed = 0; // resting orders removed that way
    std::size_t market_orders_protected = 0; // market orders sent with a price-protection limit
    std::size_t market_remainders_rested = 0; // market day remainders left resting (no counter orders)
    std::size_t resync_bad_slices = 0;  // oracle slices the engine refused on re-sync (should be 0)

    OracleReport oracle; // the lockstep oracle's own report (must still pass S2)
};

// Rule switches: each candidate rule is run and the one NSE's trades support is kept.
struct MatchingRules {
    // Treat a resting order that NSE cancels within 20 jiffies of an incoming order's
    // arrival, without trading it, as the same client's: remove it and match past it.
    bool self_trade_prevention = true;
    // Market price protection (docs/rules/market-price-protection.md): a market order
    // trades only up to this many percent above (buy) or below (sell) the last traded
    // price, and the rest is cancelled. 0 turns it off.
    Price market_protection_pct = 3;
    // ...but never less than this many paise from it (NSE: "subject to a minimum absolute
    // value"; the sample only bounds it to 35..185 paise).
    Price market_protection_min = 50;
};

MatchingReport run_matching(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy,
                            const MatchingRules& rules = {});

} // namespace nse::replay
