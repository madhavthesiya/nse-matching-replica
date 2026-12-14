#pragma once

// The definitions of BasicOrderBook<L> (declared in order_book.hpp). Included by
// order_book.cpp, which instantiates OrderBook = BasicOrderBook<Listener> once, and
// by code that instantiates a book with its own concrete listener type (Stage 3,
// change 4: apps/replay_bench), so the listener calls are direct and can be inlined.

#include "matching/order_book.hpp"

#include "matching/event_recorder.hpp" // to_string(Side) for invariant messages

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace nse {

namespace detail {

inline bool crosses(Side aggressor_side, Price limit, Price resting_price) {
    return aggressor_side == Side::Buy ? limit >= resting_price : limit <= resting_price;
}

} // namespace detail

template <class L>
BasicOrderBook<L>::BasicOrderBook(L& listener, Price tick_size) : listener_(listener), tick_(tick_size) {
    if (tick_size <= 0) {
        throw std::invalid_argument("tick size must be positive");
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

template <class L>
std::optional<RejectReason> BasicOrderBook<L>::refusal(const NewOrder& o) const {
    const bool is_market = o.type == OrderType::Market;
    if (o.qty <= 0) {
        return RejectReason::NonPositiveQty;
    }
    if (!is_market && o.price <= 0) {
        return RejectReason::NonPositivePrice;
    }
    if (!is_market && o.price % tick_ != 0) {
        return RejectReason::OffTick;
    }
    if (o.disclosed < 0) {
        return RejectReason::NegativeDisclosedQty;
    }
    if (index_.contains(o.id)) {
        return RejectReason::DuplicateId;
    }
    return std::nullopt;
}

template <class L>
void BasicOrderBook<L>::add(const NewOrder& o) {
    if (const auto why = refusal(o)) {
        listener_.on_rejected(o.id, *why);
        return;
    }

    listener_.on_accepted(o.id);
    const bool is_market = o.type == OrderType::Market;
    Incoming in{o.id, o.side, is_market, o.price, o.qty, o.disclosed, o.disclosed};
    match(in);
    if (in.qty > 0) {
        switch (o.type) {
        case OrderType::Limit:
            rest(o.id, o.side, o.price, in.qty, o.disclosed, iceberg::shown(in.slice, in.qty));
            break;
        case OrderType::Ioc:
            listener_.on_cancelled(o.id, in.qty, CancelReason::IocRemainder);
            break;
        case OrderType::Market:
            listener_.on_cancelled(o.id, in.qty, CancelReason::MarketRemainder);
            break;
        }
    }
    debug_check();
}

// A leg of a multi-leg order (docs/rules/multi-leg-orders.md). The caller has already
// decided how much every leg trades; this leg trades that much and cancels the rest.
template <class L>
void BasicOrderBook<L>::add_leg(const NewOrder& o, Qty max_fill) {
    if (const auto why = refusal(o)) {
        listener_.on_rejected(o.id, *why);
        return;
    }

    listener_.on_accepted(o.id);
    const Qty to_fill = std::clamp<Qty>(max_fill, 0, o.qty);
    Incoming in{o.id, o.side, o.type == OrderType::Market, o.price, to_fill, 0, 0};
    match(in);
    const Qty left = o.qty - to_fill + in.qty;
    if (left > 0) {
        listener_.on_cancelled(o.id, left, CancelReason::IocRemainder);
    }
    debug_check();
}

template <class L>
void BasicOrderBook<L>::cancel(OrderId id) {
    Order* const found = index_.find(id);
    if (found == nullptr) {
        listener_.on_rejected(id, RejectReason::UnknownId);
        return;
    }
    const Qty left = found->qty;
    remove(*found);
    listener_.on_cancelled(id, left, CancelReason::User);
    debug_check();
}

template <class L>
void BasicOrderBook<L>::modify(OrderId id, Price new_price, Qty new_qty, Qty new_disclosed) {
    Order* const found = index_.find(id);
    if (found == nullptr) {
        listener_.on_rejected(id, RejectReason::UnknownId);
        return;
    }
    if (new_qty <= 0) {
        listener_.on_rejected(id, RejectReason::NonPositiveQty);
        return;
    }
    if (new_price <= 0) {
        listener_.on_rejected(id, RejectReason::NonPositivePrice);
        return;
    }
    if (new_price % tick_ != 0) {
        listener_.on_rejected(id, RejectReason::OffTick);
        return;
    }
    if (new_disclosed < 0) {
        listener_.on_rejected(id, RejectReason::NegativeDisclosedQty);
        return;
    }

    Order& o = *found;
    const bool new_is_iceberg = new_disclosed > 0 && new_disclosed < new_qty;
    if (new_price == o.level->price && new_qty <= o.qty) {
        // Same price and not larger: update in place, keep the queue position. An
        // iceberg keeps its current slice, cut down to the new disclosed size.
        o.level->total_qty -= o.qty - new_qty;
        o.qty = new_qty;
        o.disclosed = new_disclosed;
        o.shown = new_is_iceberg ? std::min(o.shown, new_disclosed) : new_qty;
        listener_.on_modified(id, new_price, new_qty, true);
        debug_check();
        return;
    }

    // Loses priority: take the order out and enter it again as an incoming limit
    // order. It may cross and trade straight away (docs/matching-rules.md section 5).
    // An iceberg whose disclosed size is unchanged keeps what is left of its slice
    // (docs/rules/disclosed-quantity.md); otherwise it starts a full one.
    const bool keeps_slice = o.shown < o.qty && new_is_iceberg && new_disclosed == o.disclosed;
    Incoming in{id, o.level->side, false, new_price, new_qty, new_disclosed,
                keeps_slice ? o.shown : new_disclosed};
    remove(*found);
    listener_.on_modified(id, new_price, new_qty, false);
    match(in);
    if (in.qty > 0) {
        rest(id, in.side, new_price, in.qty, new_disclosed, iceberg::shown(in.slice, in.qty));
    }
    debug_check();
}

template <class L>
void BasicOrderBook<L>::reset() noexcept {
    bids_.clear();
    asks_.clear();
    index_.clear();
    pool_.reset();
    next_seq_ = 0;
}

template <class L>
Qty BasicOrderBook<L>::shown(OrderId id) const {
    const Order* found = index_.find(id);
    return found == nullptr ? 0 : found->shown;
}

// match() keeps trading at a level until the incoming order is done or the level is
// empty (an iceberg's next slice joins the same level), so every level the order
// crosses can give its whole total.
template <class L>
Qty BasicOrderBook<L>::fillable(const NewOrder& o) const {
    if (refusal(o)) {
        return 0;
    }
    const bool is_market = o.type == OrderType::Market;
    const Levels& book = levels(opposite(o.side));
    Qty total = 0;
    for (std::size_t i = 0; i < book.size() && total < o.qty; ++i) {
        const Level& level = book.level(i);
        if (!is_market && !detail::crosses(o.side, o.price, level.price)) {
            break;
        }
        total += level.total_qty;
    }
    return std::min(total, o.qty);
}

// ---------------------------------------------------------------------------
// Matching and book maintenance
// ---------------------------------------------------------------------------

// Fills the incoming order against the opposite side, best level first and oldest
// order first within a level, while it has quantity left and still crosses. Leaves
// in.qty at the quantity left unfilled.
//
// Icebergs (docs/rules/disclosed-quantity.md): a resting order gives at most its
// shown slice while other orders wait at its price; alone there, it can give more.
// A fill that uses up a slice shows a full new one at the back of the queue. The
// incoming order's own slice is used up by its fills the same way.
template <class L>
void BasicOrderBook<L>::match(Incoming& in) {
    Levels& book = levels(opposite(in.side));
    while (in.qty > 0 && !book.empty()) {
        Level& level = book.best();
        const Price level_price = level.price;
        if (!in.is_market && !detail::crosses(in.side, in.limit, level_price)) {
            break;
        }
        while (in.qty > 0 && level.head != nullptr) {
            Order* resting = level.head;
            const Qty available = level.count == 1 ? resting->qty : resting->shown;
            const Qty fill = std::min(in.qty, available);
            // Report the trade before anything can free the resting order.
            listener_.on_trade(Trade{in.id, resting->id, in.side, level_price, fill});
            in.qty -= fill;
            if (in.disclosed > 0) {
                in.slice = iceberg::slice_after_fill(in.disclosed, in.slice, fill);
            }
            resting->qty -= fill;
            level.total_qty -= fill;
            if (resting->qty == 0) {
                unlink(*resting);
                index_.erase(resting->id);
                pool_.release(resting);
            } else if (fill >= resting->shown) {
                // Only an iceberg gets here: a non-iceberg shows all it has.
                resting->shown = iceberg::shown(resting->disclosed, resting->qty);
                unlink(*resting);
                link_back(*resting);
            } else {
                resting->shown -= fill;
            }
        }
        if (level.head == nullptr) {
            book.pop_best(); // only after we are done using `level`
        }
    }
}

template <class L>
void BasicOrderBook<L>::rest(OrderId id, Side side, Price price, Qty qty, Qty disclosed, Qty shown) {
    Order* order = pool_.allocate();
    *order = Order{.id = id, .qty = qty, .disclosed = disclosed, .shown = shown,
                   .level = &levels(side).find_or_add(price)};
    link_back(*order);
    index_.insert(id, order);
}

// Appends an order at the tail of its level's queue: the newest at a price is served
// last. A new sequence number keeps the queue in increasing order for check_invariants.
template <class L>
void BasicOrderBook<L>::link_back(Order& o) noexcept {
    Level& level = *o.level;
    o.seq = next_seq_++;
    o.prev = level.tail;
    o.next = nullptr;
    if (level.tail != nullptr) {
        level.tail->next = &o;
    } else {
        level.head = &o;
    }
    level.tail = &o;
    ++level.count;
    level.total_qty += o.qty;
}

// Takes an order out of its level's queue in O(1). Leaves the level in the book
// (even if now empty) and the order in the index: callers decide what happens next.
template <class L>
void BasicOrderBook<L>::unlink(Order& o) noexcept {
    Level& level = *o.level;
    if (o.prev != nullptr) {
        o.prev->next = o.next;
    } else {
        level.head = o.next;
    }
    if (o.next != nullptr) {
        o.next->prev = o.prev;
    } else {
        level.tail = o.prev;
    }
    o.prev = nullptr;
    o.next = nullptr;
    --level.count;
    level.total_qty -= o.qty;
}

// Removes a resting order completely: queue, empty level, index and pool slot.
// Erasing an empty level scans from the best price (O(1) for the best level).
template <class L>
void BasicOrderBook<L>::remove(Order& o) {
    unlink(o);
    if (o.level->head == nullptr) {
        levels(o.level->side).erase(*o.level);
    }
    index_.erase(o.id);
    pool_.release(&o); // `o` is a free slot after this line
}

// ---------------------------------------------------------------------------
// Oracle operations (no matching, no listener events)
// ---------------------------------------------------------------------------

template <class L>
typename BasicOrderBook<L>::OracleResult BasicOrderBook<L>::insert_resting(OrderId id, Side side, Price price, Qty qty,
                                                  Qty disclosed, Qty shown) {
    if (qty <= 0) {
        return OracleResult::NonPositiveQty;
    }
    if (price <= 0) {
        return OracleResult::NonPositivePrice;
    }
    if (price % tick_ != 0) {
        return OracleResult::OffTick;
    }
    if (index_.contains(id)) {
        return OracleResult::DuplicateId;
    }
    const Levels& opposite_side = levels(opposite(side));
    if (!opposite_side.empty() && detail::crosses(side, price, opposite_side.best().price)) {
        return OracleResult::WouldCross;
    }
    const Qty full = iceberg::shown(disclosed, qty);
    if (disclosed < 0 || shown < 0 || shown > full || (disclosed == 0 && shown != 0 && shown != qty)) {
        return OracleResult::BadSlice;
    }
    rest(id, side, price, qty, disclosed, shown == 0 ? full : shown);
    debug_check();
    return OracleResult::Ok;
}

template <class L>
typename BasicOrderBook<L>::OracleResult BasicOrderBook<L>::reduce_resting(OrderId id, Qty qty) {
    Order* const found = index_.find(id);
    if (found == nullptr) {
        return OracleResult::UnknownId;
    }
    if (qty <= 0) {
        return OracleResult::NonPositiveQty;
    }
    Order& o = *found;
    if (qty > o.qty) {
        return OracleResult::ExceedsQty;
    }
    if (qty == o.qty) {
        remove(*found);
    } else {
        o.qty -= qty;
        o.level->total_qty -= qty;
        o.shown = o.disclosed == 0 ? o.qty : std::min(o.shown, o.qty);
    }
    debug_check();
    return OracleResult::Ok;
}

template <class L>
typename BasicOrderBook<L>::OracleResult BasicOrderBook<L>::remove_resting(OrderId id) {
    Order* const found = index_.find(id);
    if (found == nullptr) {
        return OracleResult::UnknownId;
    }
    remove(*found);
    debug_check();
    return OracleResult::Ok;
}

template <class L>
std::optional<RestingOrder> BasicOrderBook<L>::find(OrderId id) const {
    Order* const found = index_.find(id);
    if (found == nullptr) {
        return std::nullopt;
    }
    const Order& o = *found;
    return RestingOrder{o.level->side, o.level->price, o.id, o.qty};
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

template <class L>
std::optional<Price> BasicOrderBook<L>::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.best().price;
}

template <class L>
std::optional<Price> BasicOrderBook<L>::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.best().price;
}

template <class L>
std::vector<RestingOrder> BasicOrderBook<L>::snapshot() const {
    std::vector<RestingOrder> out;
    out.reserve(index_.size());
    for (const Levels* book : {&bids_, &asks_}) {
        for (std::size_t i = 0; i < book->size(); ++i) {
            const Level& level = book->level(i);
            for (const Order* o = level.head; o != nullptr; o = o->next) {
                out.push_back(RestingOrder{level.side, level.price, o->id, o->qty});
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Invariants
// ---------------------------------------------------------------------------

template <class L>
bool BasicOrderBook<L>::check_invariants(std::string* why) const {
    const auto fail = [why](const std::string& message) {
        if (why != nullptr) {
            *why = message;
        }
        return false;
    };

    // Messages are only built when a check fails: this runs after every command in
    // debug builds, so the passing path must stay cheap.
    std::size_t orders_seen = 0;
    for (const Side side : {Side::Buy, Side::Sell}) {
        const Levels& book = levels(side);
        for (std::size_t i = 0; i < book.size(); ++i) {
            const Level& level = book.level(i);
            const Price price = level.price;
            const auto where = [&] { return to_string(side) + " level " + std::to_string(price); };
            // Best first: each level strictly worse than the one before it.
            if (i > 0 && (side == Side::Buy ? book.level(i - 1).price <= price
                                            : book.level(i - 1).price >= price)) {
                return fail(where() + ": levels out of price order");
            }
            if (book.find(price) != &level) {
                return fail(where() + ": not found by its own price");
            }
            if (level.side != side) {
                return fail(where() + ": level on the wrong side");
            }
            if (level.head == nullptr || level.count == 0) {
                return fail(where() + ": empty level left in the book");
            }
            Qty total = 0;
            std::uint32_t count = 0;
            const Order* prev = nullptr;
            for (const Order* o = level.head; o != nullptr; o = o->next) {
                const auto at = [&] { return where() + ", order " + std::to_string(o->id); };
                if (o->prev != prev) {
                    return fail(at() + ": prev link broken");
                }
                if (o->level != &level) {
                    return fail(at() + ": level pointer points elsewhere");
                }
                if (o->qty <= 0) {
                    return fail(at() + ": non-positive quantity");
                }
                // Shown slice: everything for a plain order; for an iceberg, part of
                // what is left and no more than its disclosed quantity.
                if (o->disclosed < 0 || o->shown <= 0 || o->shown > o->qty ||
                    (o->disclosed == 0 && o->shown != o->qty) ||
                    (o->disclosed > 0 && o->shown > o->disclosed)) {
                    return fail(at() + ": shown " + std::to_string(o->shown) + " of " +
                                std::to_string(o->qty) + " with disclosed " +
                                std::to_string(o->disclosed));
                }
                if (prev != nullptr && prev->seq >= o->seq) {
                    return fail(at() + ": queue not in entry order (FIFO broken)");
                }
                if (index_.find(o->id) != o) {
                    return fail(at() + ": missing from the index");
                }
                total += o->qty;
                ++count;
                prev = o;
            }
            if (level.tail != prev) {
                return fail(where() + ": tail is not the last order");
            }
            if (level.total_qty != total) {
                return fail(where() + ": total_qty " + std::to_string(level.total_qty) +
                            " but orders sum to " + std::to_string(total));
            }
            if (level.count != count) {
                return fail(where() + ": count " + std::to_string(level.count) + " but " +
                            std::to_string(count) + " orders");
            }
            orders_seen += count;
        }
    }
    if (orders_seen != index_.size()) {
        return fail("index has " + std::to_string(index_.size()) + " orders but the book has " +
                    std::to_string(orders_seen));
    }
    if (!bids_.empty() && !asks_.empty() && bids_.best().price >= asks_.best().price) {
        return fail("book is crossed: best bid " + std::to_string(bids_.best().price) +
                    " >= best ask " + std::to_string(asks_.best().price));
    }
    return true;
}

// Debug builds (NSE_INVARIANTS) check the whole book after every command and stop
// immediately on the first violation, so a bug is caught where it happens.
template <class L>
void BasicOrderBook<L>::debug_check() const {
#ifdef NSE_INVARIANTS
    std::string why;
    if (!check_invariants(&why)) {
        std::fprintf(stderr, "OrderBook invariant violated: %s\n", why.c_str());
        std::abort();
    }
#endif
}

} // namespace nse
