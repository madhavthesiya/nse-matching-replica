#pragma once

// Everything a user of an order book needs: commands in, events out.
// Both nse::OrderBook (fast) and nse::ReferenceBook (slow, obviously correct)
// implement exactly this contract, described in docs/matching-rules.md.

#include "core/types.hpp"

namespace nse {

enum class RejectReason : std::uint8_t {
    NonPositiveQty,
    NonPositivePrice,
    OffTick,
    DuplicateId, // a new order reuses the ID of an order still resting in the book
    UnknownId,   // cancel or modify of an order that isn't resting
    NegativeDisclosedQty,
};

enum class CancelReason : std::uint8_t {
    User,            // an explicit cancel command
    IocRemainder,    // the unfilled part of an IOC order
    MarketRemainder, // the unfilled part of a market order
};

struct NewOrder {
    OrderId id = 0;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    Price price = 0; // ignored for market orders
    Qty qty = 0;
    // Iceberg: only this much is shown at a time; 0 (or qty or more) shows everything.
    // docs/rules/disclosed-quantity.md
    Qty disclosed = 0;
};

// Disclosed-quantity rules shared by the engine and the oracle
// (docs/rules/disclosed-quantity.md).
namespace iceberg {

// What an order with `remaining` left shows when its slice is `slice` (0 = everything).
constexpr Qty shown(Qty slice, Qty remaining) noexcept {
    return slice > 0 && slice < remaining ? slice : remaining;
}

// The slice after one fill: smaller by the fill, or a full new one if the fill used it
// up (any extra does not carry over).
constexpr Qty slice_after_fill(Qty disclosed, Qty slice, Qty fill) noexcept {
    return fill >= slice ? disclosed : slice - fill;
}

} // namespace iceberg

struct Trade {
    OrderId aggressor_id = 0; // the incoming order
    OrderId resting_id = 0;   // the order that was waiting in the book
    Side aggressor_side = Side::Buy;
    Price price = 0; // always the resting order's price
    Qty qty = 0;

    friend bool operator==(const Trade&, const Trade&) = default;
};

// One resting order, as reported by snapshot(): used by tests to compare books.
struct RestingOrder {
    Side side = Side::Buy;
    Price price = 0;
    OrderId id = 0;
    Qty qty = 0;

    friend bool operator==(const RestingOrder&, const RestingOrder&) = default;
};

// The book reports what happened through this interface, in the order given in
// docs/matching-rules.md section 6. It never returns allocated containers.
// A listener must not call back into the book from inside a callback.
class Listener {
public:
    virtual ~Listener() = default;

    virtual void on_accepted(OrderId id) = 0;
    virtual void on_rejected(OrderId id, RejectReason reason) = 0;
    virtual void on_trade(const Trade& trade) = 0;
    virtual void on_cancelled(OrderId id, Qty remaining, CancelReason reason) = 0;
    virtual void on_modified(OrderId id, Price price, Qty qty, bool kept_priority) = 0;

protected:
    Listener() = default;
    Listener(const Listener&) = default;
    Listener& operator=(const Listener&) = default;
};

// Ignores every event. Used by benchmarks.
class NullListener final : public Listener {
public:
    void on_accepted(OrderId) override {}
    void on_rejected(OrderId, RejectReason) override {}
    void on_trade(const Trade&) override {}
    void on_cancelled(OrderId, Qty, CancelReason) override {}
    void on_modified(OrderId, Price, Qty, bool) override {}
};

} // namespace nse
