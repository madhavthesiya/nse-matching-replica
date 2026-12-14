#pragma once

// The answer key. A deliberately simple, slow order book: every resting order sits
// in one flat vector, and finding the best match scans all of them. It is easy to
// read and therefore easy to trust. The fast OrderBook must produce exactly the
// same events and book state for every sequence of commands (the differential tester).
//
// Do not optimise this class. Its only job is to be obviously correct.

#include "matching/api.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace nse {

class ReferenceBook {
public:
    explicit ReferenceBook(Listener& listener, Price tick_size = 5);

    void add(const NewOrder& order);
    void add_leg(const NewOrder& order, Qty max_fill); // see OrderBook::add_leg
    void cancel(OrderId id);
    void modify(OrderId id, Price new_price, Qty new_qty, Qty new_disclosed = 0);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    bool contains(OrderId id) const;
    std::size_t order_count() const { return orders_.size(); }
    Qty shown(OrderId id) const; // 0 if not resting
    Qty fillable(const NewOrder& order) const; // see OrderBook::fillable

    // Bids from best to worst, then asks from best to worst; queue order within a price.
    std::vector<RestingOrder> snapshot() const;

private:
    struct Entry {
        OrderId id;
        Side side;
        Price price;
        Qty qty;
        Seq seq;       // priority: smaller is served first
        Qty disclosed; // iceberg slice size; 0 = not an iceberg
        Qty shown;     // what it shows now
    };

    std::optional<std::size_t> find(OrderId id) const;
    std::optional<RejectReason> refusal(const NewOrder& o) const; // why add() would reject it
    std::optional<std::size_t> best_match(Side aggressor_side, bool is_market, Price limit) const;
    // Matches an incoming order; `slice` is the incoming order's own iceberg slice,
    // which its fills use up. Returns the quantity left.
    Qty match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty, Qty disclosed,
              Qty& slice);
    void rest(OrderId id, Side side, Price price, Qty qty, Qty disclosed, Qty slice);

    Listener& listener_;
    Price tick_;
    Seq next_seq_ = 0;
    std::vector<Entry> orders_;
};

} // namespace nse
