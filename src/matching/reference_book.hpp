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
    void cancel(OrderId id);
    void modify(OrderId id, Price new_price, Qty new_qty);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    bool contains(OrderId id) const;
    std::size_t order_count() const { return orders_.size(); }

    // Bids from best to worst, then asks from best to worst; queue order within a price.
    std::vector<RestingOrder> snapshot() const;

private:
    struct Entry {
        OrderId id;
        Side side;
        Price price;
        Qty qty;
        Seq seq; // priority: smaller entered the book earlier
    };

    std::optional<std::size_t> find(OrderId id) const;
    std::optional<std::size_t> best_match(Side aggressor_side, bool is_market, Price limit) const;
    Qty match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty);
    void rest(OrderId id, Side side, Price price, Qty qty);

    Listener& listener_;
    Price tick_;
    Seq next_seq_ = 0;
    std::vector<Entry> orders_;
};

} // namespace nse
