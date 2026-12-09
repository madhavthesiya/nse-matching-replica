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

Qty ReferenceBook::match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty) {
    while (qty > 0) {
        const auto idx = best_match(side, is_market, limit);
        if (!idx) {
            break;
        }
        Entry& resting = orders_[*idx];
        const Qty fill = std::min(qty, resting.qty);
        listener_.on_trade(Trade{aggressor, resting.id, side, resting.price, fill});
        qty -= fill;
        resting.qty -= fill;
        if (resting.qty == 0) {
            orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*idx));
        }
    }
    return qty;
}

void ReferenceBook::rest(OrderId id, Side side, Price price, Qty qty) {
    orders_.push_back(Entry{id, side, price, qty, next_seq_++});
}

void ReferenceBook::add(const NewOrder& o) {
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
    if (contains(o.id)) {
        listener_.on_rejected(o.id, RejectReason::DuplicateId);
        return;
    }

    listener_.on_accepted(o.id);
    const Qty left = match(o.id, o.side, is_market, o.price, o.qty);
    if (left == 0) {
        return;
    }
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

void ReferenceBook::modify(OrderId id, Price new_price, Qty new_qty) {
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

    Entry& e = orders_[*idx];
    if (new_price == e.price && new_qty <= e.qty) {
        e.qty = new_qty; // same price, not larger: keeps its sequence number
        listener_.on_modified(id, new_price, new_qty, true);
        return;
    }

    // Loses priority: take it out and enter it again like a new limit order.
    const Side side = e.side;
    orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*idx));
    listener_.on_modified(id, new_price, new_qty, false);
    const Qty left = match(id, side, false, new_price, new_qty);
    if (left > 0) {
        rest(id, side, new_price, left);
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
