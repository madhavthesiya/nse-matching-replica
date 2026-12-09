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
    if (index_.contains(o.id)) {
        listener_.on_rejected(o.id, RejectReason::DuplicateId);
        return;
    }

    listener_.on_accepted(o.id);
    const Qty left = match(o.id, o.side, is_market, o.price, o.qty);
    if (left > 0) {
        switch (o.type) {
        case OrderType::Limit:
            rest(o.id, o.side, o.price, left);
            break;
        case OrderType::Ioc:
            listener_.on_cancelled(o.id, left, CancelReason::IocRemainder);
            break;
        case OrderType::Market:
            listener_.on_cancelled(o.id, left, CancelReason::MarketRemainder);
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

void OrderBook::modify(OrderId id, Price new_price, Qty new_qty) {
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

    Order& o = *it->second;
    if (new_price == o.price && new_qty <= o.qty) {
        // Same price and not larger: update in place, keep the queue position.
        o.level->second.total_qty -= o.qty - new_qty;
        o.qty = new_qty;
        listener_.on_modified(id, new_price, new_qty, true);
        debug_check();
        return;
    }

    // Loses priority: take the order out and enter it again as an incoming limit
    // order. It may cross and trade straight away (docs/matching-rules.md section 5).
    const Side side = o.side;
    remove(it);
    listener_.on_modified(id, new_price, new_qty, false);
    const Qty left = match(id, side, false, new_price, new_qty);
    if (left > 0) {
        rest(id, side, new_price, left);
    }
    debug_check();
}

// ---------------------------------------------------------------------------
// Matching and book maintenance
// ---------------------------------------------------------------------------

// Fills the incoming order against the opposite side, best level first and oldest
// order first within a level, while it has quantity left and still crosses.
// Returns the quantity left unfilled.
Qty OrderBook::match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty) {
    LevelMap& book = levels(opposite(side));
    while (qty > 0 && !book.empty()) {
        const auto level_it = book.begin(); // best price on either side
        const Price level_price = level_it->first;
        if (!is_market && !crosses(side, limit, level_price)) {
            break;
        }
        Level& level = level_it->second;
        while (qty > 0 && level.head != nullptr) {
            Order* resting = level.head;
            const Qty fill = std::min(qty, resting->qty);
            // Report the trade before anything can free the resting order.
            listener_.on_trade(Trade{aggressor, resting->id, side, level_price, fill});
            qty -= fill;
            resting->qty -= fill;
            level.total_qty -= fill;
            if (resting->qty == 0) {
                unlink(*resting);
                const OrderId resting_id = resting->id; // copy: erase frees the order
                index_.erase(resting_id);
            }
        }
        if (level.head == nullptr) {
            book.erase(level_it); // only after we are done using `level`
        }
    }
    return qty;
}

void OrderBook::rest(OrderId id, Side side, Price price, Qty qty) {
    LevelMap& book = levels(side);
    const auto level_it = book.try_emplace(price).first;
    Level& level = level_it->second;

    auto order = std::make_unique<Order>();
    order->id = id;
    order->side = side;
    order->price = price;
    order->qty = qty;
    order->seq = next_seq_++;
    order->level = level_it;

    // Append at the tail: the newest order at this price is served last.
    order->prev = level.tail;
    if (level.tail != nullptr) {
        level.tail->next = order.get();
    } else {
        level.head = order.get();
    }
    level.tail = order.get();
    ++level.count;
    level.total_qty += qty;

    index_.emplace(id, std::move(order));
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

OrderBook::OracleResult OrderBook::insert_resting(OrderId id, Side side, Price price, Qty qty) {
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
    rest(id, side, price, qty);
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
