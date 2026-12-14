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
//
// F&O (day.segment == Fo): the books start empty at 09:15 and there is no bhavcopy. The
// NSE adapter differs from CM's in four places: an order is named by (order number,
// contract), because every leg of a multi-leg order carries the order's number; the
// disclosed-quantity field is ignored (docs/rules/disclosed-quantity.md); spread orders
// stay out of the books, as in Mode O; market orders get no price band
// (docs/rules/market-price-protection.md). A 2-leg or 3-leg order follows the multi-leg
// rule (docs/rules/multi-leg-orders.md): at its first leg the engine works out, for all
// legs at once, how many units the order trades (multi_leg_units), and each leg then
// trades its share at its own record (add_leg), because NSE logs, and Mode M compares,
// one record per leg. No other event comes between an order's legs.

#include "nse/day.hpp"
#include "matching/api.hpp"
#include "replay/fnv.hpp"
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
    MultiLeg,         // F&O: the event is a leg of a 2-leg or 3-leg order (sent by the
                      // multi-leg rule, or as a lone IOC with --without multi-leg)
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

// The kind of orders an NSE trade involves. S5 asks for 100% on plain trades, and for
// trades with icebergs, stop-loss or multi-leg orders to be reported separately.
enum class TradeKind : std::uint8_t {
    Plain,    // only plain limit, market and IOC orders
    Iceberg,  // either side shows less than its full quantity (first, if both apply)
    StopLoss, // either side is a stop-loss order
    MultiLeg, // F&O: either side is a leg of a 2-leg or 3-leg order
    Count
};
const char* to_string(TradeKind k);

// One instrument's result. The hash covers every fill our engine made, in order, as
// (buy, sell, price, quantity): with re-sync, a later difference cannot change it.
struct InstrumentResult {
    std::size_t nse_trades = 0;
    std::size_t trades_matched = 0;                   // with re-sync
    std::size_t trades_matched_before_divergence = 0;
    std::size_t differences = 0;                      // events whose result differed
    std::size_t our_trades = 0;
    std::uint64_t our_trades_hash = kFnvOffset;
};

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
    Qty nse_qty = 0;
    Qty qty_matched = 0;
    Qty qty_matched_before_divergence = 0;

    static constexpr std::size_t kKinds = static_cast<std::size_t>(TradeKind::Count);
    std::array<std::size_t, kKinds> nse_trades_by_kind{};
    std::array<std::size_t, kKinds> trades_matched_by_kind{};
    std::array<std::size_t, kKinds> trades_matched_before_divergence_by_kind{};

    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> by_class{};
    std::array<std::size_t, static_cast<std::size_t>(MismatchClass::Count)> trades_by_class{};
    std::array<Qty, static_cast<std::size_t>(MismatchClass::Count)> qty_by_class{};
    std::array<std::vector<SymbolId>, static_cast<std::size_t>(MismatchClass::Count)>
        instruments_by_class; // each instrument once, in order of first difference
    std::vector<std::string> examples; // the first few differences of each class, described
    struct Difference {
        MismatchClass cls = MismatchClass::Other;
        std::string what; // time, instrument, event, then our fills and NSE's
    };
    std::vector<Difference> differences; // every one, in replay order

    std::size_t self_trade_events = 0;  // incoming orders that passed a same-client order
    std::size_t self_trade_removed = 0; // resting orders removed that way
    std::size_t market_orders_protected = 0; // market orders sent with a price-protection limit
    std::size_t market_remainders_rested = 0; // market day remainders left resting (no counter orders)
    std::size_t resync_bad_slices = 0;  // oracle slices the engine refused on re-sync (should be 0)
    std::size_t multi_leg_events = 0;   // F&O: leg entry records
    std::size_t multi_leg_orders = 0;   // F&O: 2-leg and 3-leg orders sent by the multi-leg rule
    std::size_t multi_leg_orders_traded = 0; // ...that traded at least one unit
    std::size_t spread_events = 0;      // F&O: spread-order records, kept out of the books

    // Engine-bug signals (S6): each must be 0.
    std::size_t engine_rejections = 0;  // commands built from NSE's events that our engine refused
    std::size_t invariant_failures = 0; // engine books failing their invariant check (after
                                        // every difference, and every book at the end)

    std::vector<InstrumentResult> instruments; // indexed by SymbolId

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
    // Apply that CM band to F&O market orders too. Off: F&O options traded up to 21.67%
    // past the last price, and no F&O market order was stopped early, so the sample shows
    // no F&O band (docs/rules/market-price-protection.md).
    bool market_protection_fo = false;
    // F&O: send 2-leg and 3-leg orders by the multi-leg rule (docs/rules/multi-leg-orders.md).
    // Off: every leg is its own IOC order, as if the legs had nothing to do with each other.
    bool multi_leg = true;
};

// One call Mode M made into an engine book, in order: replaying the log on fresh books
// repeats exactly the engine's work, without the NSE adapter and the comparisons. The
// speed baseline (apps/replay_bench) times that.
struct EngineCommand {
    enum class Op : std::uint8_t {
        ResetBook,     // a new, empty book for `symbol` (start, and every re-sync)
        InsertResting, // id, side, price, qty, disclosed, shown
        Add,           // order
        Modify,        // id, price, qty, disclosed
        Cancel,        // id
        RemoveResting, // id (self-trade prevention)
        AddLeg,        // order, qty = its share (a multi-leg order's leg: add_leg)
        EndEvent,      // one NSE order event is done
    };
    Op op = Op::EndEvent;
    SymbolId symbol = 0;
    NewOrder order{};
    OrderId id = 0;
    Side side = Side::Buy;
    Price price = 0;
    Qty qty = 0;
    Qty disclosed = 0;
    Qty shown = 0;
    data::Activity activity = data::Activity::Entry; // EndEvent: what the NSE event was
};

MatchingReport run_matching(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy,
                            const MatchingRules& rules = {}, std::vector<EngineCommand>* engine_log = nullptr);

// The tick size of each instrument's book (as Mode M builds them), for replaying a log.
std::vector<Price> engine_tick_sizes(const data::Day& day);

} // namespace nse::replay
