#pragma once

// Mode O (oracle replay): apply every NSE order event and NSE's OWN trades to
// per-instrument order books, without our matching logic, and check that the
// result is always consistent. It proves the parser, the event model and the book
// before any of our matching is judged (plan section 10.2).
//
// Both segments: CM starts from the pre-open auction; F&O has no pre-open in the sample,
// so its books start empty at 09:15. An order is named by (order number, instrument),
// because each leg of an F&O multi-leg or spread order is its own record on its own
// contract, under one order number.
//
// Checks (success criterion S2):
//   - no event or trade refers to an order that isn't live
//   - no fill is larger than the order's remaining quantity
//   - after each event and the trades it caused, the book is not crossed
//   - each trade's resting order sits in the book at the trade price
//   - IOC remainders are cancelled by a later cancel record
//
// The algorithm is described step by step in oracle.cpp.

#include "matching/order_book.hpp"
#include "nse/day.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nse::replay {

// One order in one book. A CM order has one instrument for life; an F&O multi-leg or
// spread order has one key per leg, all with the same order number.
struct OrderKey {
    OrderId id = 0;
    SymbolId symbol = 0;
    friend bool operator==(const OrderKey&, const OrderKey&) = default;
};

struct OrderKeyHash {
    std::size_t operator()(const OrderKey& k) const noexcept {
        return std::hash<std::uint64_t>{}(k.id * 0x9E3779B97F4A7C15ULL ^ k.symbol);
    }
};

struct OracleReport {
    Jiffies window_end = 0; // last regular-market order time; that final jiffy is dropped

    // --- pre-open and the auction -------------------------------------------
    std::size_t po_events = 0;
    std::size_t po_auction_trades = 0;
    std::size_t po_conversions = 0;       // market -> limit modifies, incl. NSE's post-auction ones
    std::size_t carried_orders = 0;       // pre-open orders moved into the 09:15 books
    std::size_t carried_still_market = 0; // never converted: priced at prev close (see .cpp)
    std::size_t carry_refused = 0;        // would have crossed the 09:15 book, or off tick

    // --- regular market -----------------------------------------------------
    std::size_t rm_events = 0;
    std::size_t rm_events_final_jiffy = 0; // dropped: the file is cut inside this jiffy
    std::size_t rm_trades_considered = 0;  // up to window_end + 20 jiffies, plus sweep tails
    std::size_t rm_trades_sweep_tail = 0;  // past that horizon, continuing a sweep
    std::size_t rm_trades_applied = 0;
    std::size_t rm_trades_boundary = 0;    // caused by an event at/after the cut
    std::size_t rm_trades_at_open = 0;     // between two carried-over orders, applied at 09:15
    Jiffies max_first_fill_lag = 0;        // event time to its first trade's time
    Jiffies max_trade_lag = 0;             // event time to its last trade's time (sweeps)

    std::size_t ioc_remainders = 0;
    // An IOC stopped although the book still crossed its price (self-trade prevention):
    std::size_t ioc_stopped_resting_cancelled = 0;  // ...and NSE cancels those resting orders
    std::size_t ioc_stopped_incoming_cancelled = 0; // ...and they stay: the incoming was cancelled
    std::size_t ioc_remainders_cancelled = 0; // by their later cancel record (expected: all)
    // A market day order's remainder (docs/rules/market-price-protection.md): cancelled
    // when counter orders are left beyond the protection band, otherwise it rests.
    std::size_t market_remainders = 0;            // cancelled (counter orders left)
    std::size_t market_remainders_referenced = 0; // of those, with a later record (cancel)
    std::size_t market_remainders_rested = 0;     // no counter orders left: rests in the book
    std::size_t self_trade_events = 0;  // an order met the same client: NSE cancelled the resting side
    std::size_t self_trade_cancels = 0; // resting orders cancelled that way
    Jiffies max_self_trade_lag = 0;     // arrival to the resting order's cancel record
    std::size_t iceberg_fills = 0;          // fills of a resting order showing less than it has
    std::size_t fills_over_visible = 0;     // a fill larger than the shown slice, others waiting (should be 0)
    std::size_t fills_over_visible_alone = 0; // the same while alone at its price: allowed
    std::size_t iceberg_replenishments = 0; // shown slice used up, next slice shown
    std::size_t stop_loss_parked = 0;         // entered with a trigger, waiting
    std::size_t stop_loss_trigger_records = 0; // NSE repeats the entry record on trigger
    std::size_t stop_loss_activated = 0;       // traded while waiting, with no trigger record

    // --- F&O only (docs/data-format.md) -----------------------------------------
    std::size_t multi_leg_entries = 0;     // entry records of 2-leg and 3-leg order legs
    std::size_t legs_stopped_crossing = 0; // a leg's IOC remainder although its book still
                                           // crossed (the multi-leg rule's doing)
    // The multi-leg rule (docs/rules/multi-leg-orders.md), checked against NSE's own fills,
    // one order at a time at its first leg: every leg trades the same whole number of
    // units, the most that every leg's book can fill at its limit (a unit = the legs'
    // quantity ratio times one lot).
    std::size_t multi_leg_orders = 0;
    std::size_t multi_leg_full = 0;          // traded every unit
    std::size_t multi_leg_partial = 0;       // traded some units, not all
    std::size_t multi_leg_rule_failures = 0; // NSE's fills differ from the rule (should be 0)
    // Orders whose outcome tells the candidate rules apart (each is what NSE did and
    // the other rule would not have done):
    std::size_t multi_leg_not_independent = 0; // a leg could trade alone, but the order didn't
    std::size_t multi_leg_lot_decided = 0;     // without whole lots the rule gives other fills
    std::size_t spread_records = 0;        // spread-order records, kept out of the books
    std::size_t spread_fills = 0;          // trades naming a spread leg (none in the sample)

    // --- S2 failures (all must be zero) ----------------------------------------
    std::size_t unknown_order_events = 0; // modify/cancel of an order that isn't live
    std::size_t unknown_trade_parties = 0;
    std::size_t overfills = 0;
    std::size_t crossed = 0;              // a limit order's remainder would cross the book
    std::size_t insert_refused = 0;       // the book refused a remainder for another reason (tick, price)
    std::size_t resting_price_mismatches = 0;
    std::size_t wrong_side = 0;           // a trade's buy order is not a buy, or vice versa
    std::size_t ioc_unresolved = 0;       // IOC remainder with no cancel record before the cut

    // --- end state ------------------------------------------------------------
    std::size_t resting_orders_at_open = 0; // 09:15:00, after carry-over
    std::uint64_t book_hash_at_open = 0;    // FNV-1a over every book's snapshot at 09:15
    std::vector<std::uint64_t> book_hash_at_open_by_instrument; // the same, one book at a time
    std::vector<std::size_t> resting_at_open_by_instrument;
    std::size_t resting_orders_at_end = 0;
    std::uint64_t book_hash_at_end = 0;
    std::vector<std::uint64_t> book_hash_at_end_by_instrument; // at the window's end, one book at a time
    std::vector<std::size_t> resting_at_end_by_instrument;
    std::size_t parked_at_end = 0;

    std::vector<std::string> problems; // the first few S2 failures, described

    std::size_t s2_failures() const {
        return unknown_order_events + unknown_trade_parties + overfills + crossed + insert_refused +
               resting_price_mismatches + wrong_side + ioc_unresolved;
    }
};

struct OracleRules {
    // When a resting iceberg's shown slice is used up, the next slice goes to the back of
    // its price's queue (docs/rules/disclosed-quantity.md). Off: it keeps its place.
    bool iceberg_requeue = true;
};

// `bhavcopy` gives CM's previous closes; F&O passes an empty one.
OracleReport run_oracle(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy,
                        const OracleRules& rules = {});

// The same replay, one regular-market event at a time, so another replay (Mode M) can
// compare against NSE's state after every event:
//
//   OracleReplay o(day, bhav);
//   o.open();                                   // state at 09:15:00
//   for (auto i : o.regular_events()) { ...; o.step(i); ... o.book(symbol) ... }
//   OracleReport r = o.finish();
//
// `day` and `bhavcopy` must outlive the object.
// A resting order's iceberg state in the oracle (docs/rules/disclosed-quantity.md).
struct OrderSlice {
    Qty disclosed = 0; // as NSE logged it; 0 = not an iceberg
    Qty shown = 0;     // what it shows now; 0 if the order is not in the book
};

class OracleReplay {
public:
    OracleReplay(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy,
                 const OracleRules& rules = {});
    ~OracleReplay();
    OracleReplay(const OracleReplay&) = delete;
    OracleReplay& operator=(const OracleReplay&) = delete;

    void open();
    // Indexes into day.orders of the regular-market events to replay (final jiffy excluded).
    const std::vector<std::size_t>& regular_events() const;
    void step(std::size_t event_index);
    // Indexes into day.trades of the NSE trades this event caused, in NSE's order.
    const std::vector<std::size_t>& trades_of(std::size_t event_index) const;
    const OrderBook& book(SymbolId symbol) const;
    OrderSlice slice(OrderId id, SymbolId symbol) const;
    const OracleReport& report() const;
    OracleReport finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nse::replay
