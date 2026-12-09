#pragma once

// The matching engine for one stock: price-time priority, limit / market / IOC
// orders, O(1) cancel, modify with NSE's priority rule. Rules: docs/matching-rules.md.
//
// Layout (Stage 1; Stage 3 replaces the containers and measures the gain):
//
//   bids_ / asks_   std::map<Price, Level>, best price at begin() on both sides
//   Level           total quantity, order count, head/tail of a doubly linked queue
//   Order           lives on the heap; carries its own prev/next links (an
//                   "intrusive" list) and an iterator to the level it rests in
//   index_          OrderId -> Order, so cancel and modify find an order in O(1)
//
//   asks_:  10005 -> [B 7] <-> [E 20]
//           10010 -> [F 3]
//   index_: B -> &B, E -> &E, F -> &F

#include "matching/api.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace nse {

class OrderBook {
public:
    explicit OrderBook(Listener& listener, Price tick_size = 5);

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    void add(const NewOrder& order);
    void cancel(OrderId id);
    void modify(OrderId id, Price new_price, Qty new_qty);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    bool contains(OrderId id) const { return index_.contains(id); }
    std::size_t order_count() const { return index_.size(); }

    // Bids from best to worst, then asks from best to worst; queue order within a price.
    std::vector<RestingOrder> snapshot() const;

    // --- Oracle operations ----------------------------------------------------
    // Change the book WITHOUT running the matching logic and without listener
    // events. Used to replay NSE's own trades (replay Mode O) and to re-sync after
    // a mismatch (Mode M). They keep every invariant: an insert that would cross
    // the book is refused rather than performed.

    enum class OracleResult : std::uint8_t {
        Ok,
        NonPositiveQty,
        NonPositivePrice,
        OffTick,
        DuplicateId,
        UnknownId,
        WouldCross,  // insert_resting: the price crosses the opposite best price
        ExceedsQty,  // reduce_resting: the fill is larger than the order's remaining quantity
    };

    // Places a limit order at the back of its price level, with no matching.
    OracleResult insert_resting(OrderId id, Side side, Price price, Qty qty);
    // Reduces a resting order by `qty` as if it had traded; removes it at zero.
    // Keeps its queue position otherwise.
    OracleResult reduce_resting(OrderId id, Qty qty);
    // Removes a resting order silently (no listener event).
    OracleResult remove_resting(OrderId id);
    // The resting order with this ID, if any.
    std::optional<RestingOrder> find(OrderId id) const;

    // Walks the whole book and checks every structural rule (see the .cpp).
    // Returns false and fills *why on the first violation. O(number of orders).
    bool check_invariants(std::string* why = nullptr) const;

private:
    friend struct OrderBookTestAccess; // lets tests corrupt a book to test check_invariants

    struct Order;

    struct Level {
        Qty total_qty = 0;
        std::uint32_t count = 0;
        Order* head = nullptr; // oldest order: matched first
        Order* tail = nullptr; // newest order: new arrivals go here
    };

    // One comparator type for both sides, so bids and asks are the same map type and an
    // order can store an iterator into either. Bids sort descending, asks ascending,
    // which puts the best price at begin() on both sides.
    struct PriceOrder {
        bool descending = false;
        bool operator()(Price a, Price b) const noexcept { return descending ? a > b : a < b; }
    };
    using LevelMap = std::map<Price, Level, PriceOrder>;

    struct Order {
        OrderId id = 0;
        Side side = Side::Buy;
        Price price = 0;
        Qty qty = 0; // remaining quantity
        Seq seq = 0; // entry stamp; only used by check_invariants to verify FIFO order
        Order* prev = nullptr;
        Order* next = nullptr;
        LevelMap::iterator level; // lets cancel erase an empty level without a search
    };

    using Index = std::unordered_map<OrderId, std::unique_ptr<Order>>;

    LevelMap& levels(Side side) noexcept { return side == Side::Buy ? bids_ : asks_; }
    const LevelMap& levels(Side side) const noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }

    Qty match(OrderId aggressor, Side side, bool is_market, Price limit, Qty qty);
    void rest(OrderId id, Side side, Price price, Qty qty);
    void unlink(Order& order) noexcept;
    void remove(Index::iterator it);
    void debug_check() const;

    Listener& listener_;
    Price tick_;
    Seq next_seq_ = 0;
    LevelMap bids_{PriceOrder{true}};
    LevelMap asks_{PriceOrder{false}};
    Index index_;
};

} // namespace nse
