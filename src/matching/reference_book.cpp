#include "matching/reference_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace nse {

ReferenceBook::ReferenceBook(Listener& listener, Price tick_size)
    : listener_(listener), tick_(tick_size) {
    if (tick_size <= 0) {
        throw std::invalid_argument("tick size must be positive");
    }
}

std::optional<std::size_t> ReferenceBook::find(OrderId id) const {
    for (std::size_t i = 0; i < orders_.size(); ++i) {
        if (orders_[i].id == id) {
            return i;
        }
    }
    return std::nullopt;
}

bool ReferenceBook::contains(OrderId id) const { return find(id).has_value(); }

// Scan every resting order on the opposite side. Keep the one with the best price,
// breaking ties by the earliest sequence number.
std::optional<std::size_t> ReferenceBook::best_match(Side aggressor_side, bool is_market,
                                                     Price limit) const {
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < orders_.size(); ++i) {
        const Entry& e = orders_[i];
        if (e.side == aggressor_side) {
            continue;
        }
        if (!is_market) {
            const bool crosses = aggressor_side == Side::Buy ? limit >= e.price : limit <= e.price;
            if (!crosses) {
                continue;
            }
        }
        if (!best) {
            best = i;
            continue;
        }
        const Entry& b = orders_[*best];
        // For a buy aggressor the best resting sell is the lowest; for a sell, the highest bid.
        const bool better_price = aggressor_side == Side::Buy ? e.price < b.price : e.price > b.price;
        if (better_price || (e.price == b.price && e.seq < b.seq)) {
            best = i;
        }
    }
    return best;
}

// Icebergs (docs/rules/disclosed-quantity.md), spelled out here on their own:
//  - a resting order gives at most what it shows, unless no other order is at its
//    price and side, when it can give everything;
//  - when a fill leaves it showing nothing (or less than nothing), it shows a fresh
//    slice of `disclosed` (or what is left, if less) and goes to the back of the queue;
//  - the incoming order's own slice shrinks with each fill the same way.
Qty ReferenceBook::match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty,
                         Qty disclosed, Qty& slice) {
    while (qty > 0) {
        const auto idx = best_match(side, is_market, limit);
        if (!idx) {
            break;
        }
        Entry& resting = orders_[*idx];
        std::size_t at_price = 0;
        for (const Entry& e : orders_) {
            if (e.side == resting.side && e.price == resting.price) {
                ++at_price;
            }
        }
        const Qty available = at_price == 1 ? resting.qty : resting.shown;
        const Qty fill = std::min(qty, available);
        listener_.on_trade(Trade{aggressor, resting.id, side, resting.price, fill});

        qty -= fill;
        if (disclosed > 0) {
            slice = fill >= slice ? disclosed : slice - fill;
        }

        resting.qty -= fill;
        if (resting.qty == 0) {
            orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*idx));
            continue;
        }
        if (fill >= resting.shown) {
            resting.shown = std::min(resting.disclosed, resting.qty);
            resting.seq = next_seq_++; // to the back of the queue
        } else {
            resting.shown -= fill;
        }
    }
    return qty;
}

// `slice` is the iceberg slice it would show (0 = everything).
void ReferenceBook::rest(OrderId id, Side side, Price price, Qty qty, Qty disclosed, Qty slice) {
    const Qty shown = slice > 0 && slice < qty ? slice : qty;
    orders_.push_back(Entry{id, side, price, qty, next_seq_++, disclosed, shown});
}

Qty ReferenceBook::shown(OrderId id) const {
    const auto idx = find(id);
    return idx ? orders_[*idx].shown : 0;
}

std::optional<RejectReason> ReferenceBook::refusal(const NewOrder& o) const {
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
    if (contains(o.id)) {
        return RejectReason::DuplicateId;
    }
    return std::nullopt;
}

// Adds up every resting order on the other side that the order's price reaches.
Qty ReferenceBook::fillable(const NewOrder& o) const {
    if (refusal(o)) {
        return 0;
    }
    const bool is_market = o.type == OrderType::Market;
    Qty total = 0;
    for (const Entry& e : orders_) {
        if (e.side == o.side) {
            continue;
        }
        if (is_market || (o.side == Side::Buy ? o.price >= e.price : o.price <= e.price)) {
            total += e.qty;
        }
    }
    return std::min(total, o.qty);
}

void ReferenceBook::add_leg(const NewOrder& o, Qty max_fill) {
    if (const auto why = refusal(o)) {
        listener_.on_rejected(o.id, *why);
        return;
    }
    listener_.on_accepted(o.id);
    const Qty to_fill = std::max<Qty>(0, std::min(max_fill, o.qty));
    Qty no_slice = 0;
    const Qty unfilled = match(o.id, o.side, o.type == OrderType::Market, o.price, to_fill, 0, no_slice);
    const Qty left = (o.qty - to_fill) + unfilled;
    if (left > 0) {
        listener_.on_cancelled(o.id, left, CancelReason::IocRemainder);
    }
}

void ReferenceBook::add(const NewOrder& o) {
    const bool is_market = o.type == OrderType::Market;
    if (const auto why = refusal(o)) {
        listener_.on_rejected(o.id, *why);
        return;
    }

    listener_.on_accepted(o.id);
    Qty slice = o.disclosed;
    const Qty left = match(o.id, o.side, is_market, o.price, o.qty, o.disclosed, slice);
    if (left == 0) {
        return;
    }
    switch (o.type) {
    case OrderType::Limit:
        rest(o.id, o.side, o.price, left, o.disclosed, slice);
        break;
    case OrderType::Ioc:
        listener_.on_cancelled(o.id, left, CancelReason::IocRemainder);
        break;
    case OrderType::Market:
        listener_.on_cancelled(o.id, left, CancelReason::MarketRemainder);
        break;
    }
}

void ReferenceBook::cancel(OrderId id) {
    const auto idx = find(id);
    if (!idx) {
        listener_.on_rejected(id, RejectReason::UnknownId);
        return;
    }
    const Qty left = orders_[*idx].qty;
    orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*idx));
    listener_.on_cancelled(id, left, CancelReason::User);
}

void ReferenceBook::modify(OrderId id, Price new_price, Qty new_qty, Qty new_disclosed) {
    const auto idx = find(id);
    if (!idx) {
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

    Entry& e = orders_[*idx];
    const bool new_is_iceberg = new_disclosed > 0 && new_disclosed < new_qty;
    if (new_price == e.price && new_qty <= e.qty) {
        // Same price, not larger: keeps its sequence number. An iceberg keeps its
        // slice, cut down to the new disclosed size; otherwise it shows everything.
        e.qty = new_qty;
        e.disclosed = new_disclosed;
        e.shown = new_is_iceberg ? std::min(e.shown, new_disclosed) : new_qty;
        listener_.on_modified(id, new_price, new_qty, true);
        return;
    }

    // Loses priority: take it out and enter it again like a new limit order. An
    // iceberg that was showing part of itself and keeps the same disclosed size
    // carries on with what is left of its slice; otherwise it starts a full one.
    const bool keeps_slice = e.shown < e.qty && new_is_iceberg && new_disclosed == e.disclosed;
    Qty slice = keeps_slice ? e.shown : new_disclosed;
    const Side side = e.side;
    orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*idx));
    listener_.on_modified(id, new_price, new_qty, false);
    const Qty left = match(id, side, false, new_price, new_qty, new_disclosed, slice);
    if (left > 0) {
        rest(id, side, new_price, left, new_disclosed, slice);
    }
}

std::optional<Price> ReferenceBook::best_bid() const {
    std::optional<Price> best;
    for (const Entry& e : orders_) {
        if (e.side == Side::Buy && (!best || e.price > *best)) {
            best = e.price;
        }
    }
    return best;
}

std::optional<Price> ReferenceBook::best_ask() const {
    std::optional<Price> best;
    for (const Entry& e : orders_) {
        if (e.side == Side::Sell && (!best || e.price < *best)) {
            best = e.price;
        }
    }
    return best;
}

std::vector<RestingOrder> ReferenceBook::snapshot() const {
    std::vector<Entry> sorted = orders_;
    std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        if (a.side != b.side) {
            return a.side == Side::Buy; // bids first
        }
        if (a.price != b.price) {
            return a.side == Side::Buy ? a.price > b.price : a.price < b.price;
        }
        return a.seq < b.seq;
    });
    std::vector<RestingOrder> out;
    out.reserve(sorted.size());
    for (const Entry& e : sorted) {
        out.push_back(RestingOrder{e.side, e.price, e.id, e.qty});
    }
    return out;
}

} // namespace nse
