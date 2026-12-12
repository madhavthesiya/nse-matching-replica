#include "matching/order_book.hpp"

#include "matching/event_recorder.hpp" // to_string(Side) for invariant messages

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace nse {

namespace {

bool crosses(Side aggressor_side, Price limit, Price resting_price) {
    return aggressor_side == Side::Buy ? limit >= resting_price : limit <= resting_price;
}

} // namespace

OrderBook::OrderBook(Listener& listener, Price tick_size) : listener_(listener), tick_(tick_size) {
    if (tick_size <= 0) {
        throw std::invalid_argument("tick size must be positive");
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void OrderBook::add(const NewOrder& o) {
    const bool is_market = o.type == OrderType::Market;
    if (o.qty <= 0) {
        listener_.on_rejected(o.id, RejectReason::NonPositiveQty);
        return;
    }
    if (!is_market && o.price <= 0) {
        listener_.on_rejected(o.id, RejectReason::NonPositivePrice);
        return;
    }
    if (!is_market && o.price % tick_ != 0) {
        listener_.on_rejected(o.id, RejectReason::OffTick);
        return;
    }
    if (o.disclosed < 0) {
        listener_.on_rejected(o.id, RejectReason::NegativeDisclosedQty);
        return;
    }
    if (index_.contains(o.id)) {
        listener_.on_rejected(o.id, RejectReason::DuplicateId);
        return;
    }

    listener_.on_accepted(o.id);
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

void OrderBook::cancel(OrderId id) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        listener_.on_rejected(id, RejectReason::UnknownId);
        return;
    }
    const Qty left = it->second->qty;
    remove(it);
    listener_.on_cancelled(id, left, CancelReason::User);
    debug_check();
}

void OrderBook::modify(OrderId id, Price new_price, Qty new_qty, Qty new_disclosed) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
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

    Order& o = *it->second;
    const bool new_is_iceberg = new_disclosed > 0 && new_disclosed < new_qty;
    if (new_price == o.price && new_qty <= o.qty) {
        // Same price and not larger: update in place, keep the queue position. An
        // iceberg keeps its current slice, cut down to the new disclosed size.
        o.level->second.total_qty -= o.qty - new_qty;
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
    Incoming in{id, o.side, false, new_price, new_qty, new_disclosed,
                keeps_slice ? o.shown : new_disclosed};
    remove(it);
    listener_.on_modified(id, new_price, new_qty, false);
    match(in);
    if (in.qty > 0) {
        rest(id, in.side, new_price, in.qty, new_disclosed, iceberg::shown(in.slice, in.qty));
    }
    debug_check();
}

void OrderBook::reset() noexcept {
    bids_.clear();
    asks_.clear();
    index_.clear();
    next_seq_ = 0;
}

Qty OrderBook::shown(OrderId id) const {
    const auto it = index_.find(id);
    return it == index_.end() ? 0 : it->second->shown;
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
void OrderBook::match(Incoming& in) {
    LevelMap& book = levels(opposite(in.side));
    while (in.qty > 0 && !book.empty()) {
        const auto level_it = book.begin(); // best price on either side
        const Price level_price = level_it->first;
        if (!in.is_market && !crosses(in.side, in.limit, level_price)) {
            break;
        }
        Level& level = level_it->second;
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
                const OrderId resting_id = resting->id; // copy: erase frees the order
                index_.erase(resting_id);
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
            book.erase(level_it); // only after we are done using `level`
        }
    }
}

void OrderBook::rest(OrderId id, Side side, Price price, Qty qty, Qty disclosed, Qty shown) {
    auto order = std::make_unique<Order>();
    order->id = id;
    order->side = side;
    order->price = price;
    order->qty = qty;
    order->disclosed = disclosed;
    order->shown = shown;
    order->level = levels(side).try_emplace(price).first;
    link_back(*order);
    index_.emplace(id, std::move(order));
}

// Appends an order at the tail of its level's queue: the newest at a price is served
// last. A new sequence number keeps the queue in increasing order for check_invariants.
void OrderBook::link_back(Order& o) noexcept {
    Level& level = o.level->second;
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

// Takes an order out of its level's queue in O(1). Leaves the level in the map
// (even if now empty) and the order in the index: callers decide what happens next.
void OrderBook::unlink(Order& o) noexcept {
    Level& level = o.level->second;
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

// Removes a resting order completely: queue, empty level and index. O(1):
// erasing a map element through an iterator needs no search.
void OrderBook::remove(Index::iterator it) {
    Order& o = *it->second;
    const auto level_it = o.level;
    unlink(o);
    if (level_it->second.head == nullptr) {
        levels(o.side).erase(level_it);
    }
    index_.erase(it); // frees the order; `o` is dangling after this line
}

// ---------------------------------------------------------------------------
// Oracle operations (no matching, no listener events)
// ---------------------------------------------------------------------------

OrderBook::OracleResult OrderBook::insert_resting(OrderId id, Side side, Price price, Qty qty,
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
    const LevelMap& opposite_side = levels(opposite(side));
    if (!opposite_side.empty() && crosses(side, price, opposite_side.begin()->first)) {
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

OrderBook::OracleResult OrderBook::reduce_resting(OrderId id, Qty qty) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return OracleResult::UnknownId;
    }
    if (qty <= 0) {
        return OracleResult::NonPositiveQty;
    }
    Order& o = *it->second;
    if (qty > o.qty) {
        return OracleResult::ExceedsQty;
    }
    if (qty == o.qty) {
        remove(it);
    } else {
        o.qty -= qty;
        o.level->second.total_qty -= qty;
        o.shown = o.disclosed == 0 ? o.qty : std::min(o.shown, o.qty);
    }
    debug_check();
    return OracleResult::Ok;
}

OrderBook::OracleResult OrderBook::remove_resting(OrderId id) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return OracleResult::UnknownId;
    }
    remove(it);
    debug_check();
    return OracleResult::Ok;
}

std::optional<RestingOrder> OrderBook::find(OrderId id) const {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return std::nullopt;
    }
    const Order& o = *it->second;
    return RestingOrder{o.side, o.price, o.id, o.qty};
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

std::vector<RestingOrder> OrderBook::snapshot() const {
    std::vector<RestingOrder> out;
    out.reserve(index_.size());
    for (const LevelMap* book : {&bids_, &asks_}) {
        for (const auto& [price, level] : *book) {
            for (const Order* o = level.head; o != nullptr; o = o->next) {
                out.push_back(RestingOrder{o->side, price, o->id, o->qty});
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Invariants
// ---------------------------------------------------------------------------

bool OrderBook::check_invariants(std::string* why) const {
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
        const LevelMap& book = levels(side);
        for (auto it = book.begin(); it != book.end(); ++it) {
            const Price price = it->first;
            const Level& level = it->second;
            const auto where = [&] { return to_string(side) + " level " + std::to_string(price); };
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
                if (o->side != side || o->price != price) {
                    return fail(at() + ": side or price differs from its level");
                }
                if (o->level != it) {
                    return fail(at() + ": level iterator points elsewhere");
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
                const auto found = index_.find(o->id);
                if (found == index_.end() || found->second.get() != o) {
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
    if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) {
        return fail("book is crossed: best bid " + std::to_string(bids_.begin()->first) +
                    " >= best ask " + std::to_string(asks_.begin()->first));
    }
    return true;
}

// Debug builds (NSE_INVARIANTS) check the whole book after every command and stop
// immediately on the first violation, so a bug is caught where it happens.
void OrderBook::debug_check() const {
#ifdef NSE_INVARIANTS
    std::string why;
    if (!check_invariants(&why)) {
        std::fprintf(stderr, "OrderBook invariant violated: %s\n", why.c_str());
        std::abort();
    }
#endif
}

} // namespace nse
