#pragma once

// The matching engine for one stock: price-time priority, limit / market / IOC
// orders, O(1) cancel, modify with NSE's priority rule. Rules: docs/matching-rules.md.
//
// Layout (since Stage 3; why each container was chosen: docs/stages/stage-3-speed.md):
//
//   bids_ / asks_   PriceLevels (price_levels.hpp): a sorted array per side, best
//                   price at the back, levels kept in a pool so they never move
//   Level           price, total quantity, order count, head/tail of a doubly linked queue
//   Order           lives in the book's pool_ (no allocation per order once the pool
//                   has grown); carries its own prev/next links (an "intrusive"
//                   list) and a pointer to the level it rests in
//   index_          OrderId -> Order*, an open-addressing hash table (order_index.hpp),
//                   so cancel and modify find an order in O(1)
//
//   asks_:  10005 -> [B 7] <-> [E 20]
//           10010 -> [F 3]
//   index_: B -> &B, E -> &E, F -> &F

#include "matching/api.hpp"
#include "matching/order_index.hpp"
#include "matching/pool.hpp"
#include "matching/price_levels.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nse {

// L is the listener type. OrderBook (below) uses the virtual Listener; code that
// knows its listener's concrete type can use BasicOrderBook<ThatType> (with
// order_book_impl.hpp) so every event is a direct call the compiler can inline.
template <class L>
class BasicOrderBook {
public:
    explicit BasicOrderBook(L& listener, Price tick_size = 5);

    BasicOrderBook(const BasicOrderBook&) = delete;
    BasicOrderBook& operator=(const BasicOrderBook&) = delete;

    void add(const NewOrder& order);
    // One leg of a multi-leg order (matching/multi_leg.hpp): like an IOC order, but it
    // trades at most `max_fill` and the rest is cancelled (IocRemainder). Never rests.
    void add_leg(const NewOrder& order, Qty max_fill);
    void cancel(OrderId id);
    // NSE's modify carries the order's whole new state, disclosed quantity included.
    void modify(OrderId id, Price new_price, Qty new_qty, Qty new_disclosed = 0);
    // Empties the book (no listener events) and keeps the memory it has grown, so a
    // book that is reused does not allocate again. Same tick size and listener.
    void reset() noexcept;

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    bool contains(OrderId id) const { return index_.contains(id); }
    // A hint (Stage 3, change 6): starts loading the memory a command for `id` will
    // look up first, so a caller that already knows its next command can overlap
    // that wait with the current one. Changes nothing in the book.
    [[gnu::always_inline]] void prefetch(OrderId id) const noexcept { index_.prefetch(id); } // see OrderIndex::prefetch
    std::size_t order_count() const { return index_.size(); }
    // What a resting order shows now (its whole quantity unless it is an iceberg); 0 if
    // it isn't resting.
    Qty shown(OrderId id) const;
    // How much of `order` would trade if it were added now: everything resting at
    // prices it crosses (an iceberg gives all of itself to an order that keeps
    // trading at its price), at most order.qty. 0 if add() would reject it.
    // Changes nothing.
    Qty fillable(const NewOrder& order) const;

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
        BadSlice,    // insert_resting: negative disclosed, or shown outside 0..qty
    };

    // Places a limit order at the back of its price level, with no matching. An
    // iceberg gives its disclosed quantity and what it shows now (0: a full slice).
    OracleResult insert_resting(OrderId id, Side side, Price price, Qty qty, Qty disclosed = 0,
                                Qty shown = 0);
    // Reduces a resting order by `qty` with no slice rules (the caller applies them);
    // removes it at zero. Keeps its queue position otherwise.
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
    using Levels = PriceLevels<Order>;
    using Level = Levels::Level;

    // Exactly one 64-byte cache line, aligned to one (change 5): matching touches a
    // single line per resting order. Its price and side are its level's, read through
    // `level`, so an order cannot disagree with the level it rests in.
    struct alignas(64) Order {
        OrderId id = 0;
        Qty qty = 0; // remaining quantity
        Qty disclosed = 0; // iceberg slice size; 0 = not an iceberg
        Qty shown = 0;     // what it shows now: qty, or the current slice of an iceberg
        Seq seq = 0; // place in the queue; only used by check_invariants to verify FIFO order
        Order* prev = nullptr;
        Order* next = nullptr; // also the pool's free-list link while the slot is free
        Level* level = nullptr; // its price and side; lets cancel reach it without a search
    };
    static_assert(sizeof(Order) == 64, "an Order is one cache line");

    Levels& levels(Side side) noexcept { return side == Side::Buy ? bids_ : asks_; }
    const Levels& levels(Side side) const noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }

    // An order being matched: what is left of it, and its own iceberg slice, which
    // its fills use up too (docs/rules/disclosed-quantity.md).
    struct Incoming {
        OrderId id = 0;
        Side side = Side::Buy;
        bool is_market = false;
        Price limit = 0;
        Qty qty = 0;
        Qty disclosed = 0;
        Qty slice = 0;
    };

    // Why add() would reject this order, if it would.
    std::optional<RejectReason> refusal(const NewOrder& o) const;
    void match(Incoming& in);
    void rest(OrderId id, Side side, Price price, Qty qty, Qty disclosed, Qty shown);
    void link_back(Order& order) noexcept;
    void unlink(Order& order) noexcept;
    void remove(Order& order);
    void debug_check() const;

    L& listener_;
    Price tick_;
    Seq next_seq_ = 0;
    Levels bids_{Side::Buy};
    Levels asks_{Side::Sell};
    OrderIndex<Order> index_;
    FreeListPool<Order> pool_; // owns every Order (nothing reads an Order while the book is destroyed)
};

using OrderBook = BasicOrderBook<Listener>;
extern template class BasicOrderBook<Listener>; // compiled once, in order_book.cpp

} // namespace nse
