#pragma once

// The receiver's view of the market: every visible order, rebuilt from MTBT messages alone,
// following the spec's rules for receivers (docs/nse-format.md, "Rules a receiver must
// follow"). It is an order-id book, not a matching engine: it never decides a trade, and
// it may be crossed for a moment (the spec says so) until the trades arrive.
//
// Orders live in a FreeListPool and are found through an OrderIndex (both from Stage 3),
// so once it has grown to the day's largest book, applying a message allocates nothing.
//
// Book identity is checked by hashing. Each order hashes on its own (order_hash), and a
// book's hash is the SUM of its orders' hashes, mod 2^64. A sum does not depend on order,
// so it updates in O(1) per message, and two books built along different paths compare in
// O(1). Different books collide only by accident: about 1 in 2^64.

#include "core/types.hpp"
#include "matching/order_index.hpp"
#include "matching/pool.hpp"
#include "mtbt/messages.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nse::feed {

// One visible order as the feed shows it.
struct BookOrder {
    OrderId id = 0;
    std::int32_t token = 0;
    Side side = Side::Buy;
    std::int32_t price = 0;
    std::int32_t qty = 0; // what the order shows: an iceberg's visible slice

    friend bool operator==(const BookOrder&, const BookOrder&) = default;
};

std::uint64_t order_hash(const BookOrder& order) noexcept;

// What the builder did with each kind of message. Unusual cases are counted, never fatal:
// the spec says when to ignore a message, and a feed handler must keep running.
struct BookCounters {
    std::size_t added = 0;
    std::size_t modified = 0;
    std::size_t modify_as_new = 0;       // modify for an unknown id: treated as new (spec)
    std::size_t cancelled = 0;
    std::size_t cancel_unknown = 0;      // cancel for an unknown id: ignored (spec)
    std::size_t trades = 0;
    std::size_t trade_side_filled = 0;   // a known order reduced by a trade
    std::size_t trade_side_removed = 0;  // ...to nothing, so removed
    std::size_t trade_side_unknown = 0;  // a trade side naming an unknown id: ignored (spec)
    std::size_t trade_side_zero = 0;     // a trade side with id 0: ignored (spec)
    std::size_t trade_cancels = 0;       // C: no book effect
    std::size_t new_duplicate = 0;       // N for an id already in the book: treated as modify
    std::size_t bad_token = 0;           // token outside the master file: ignored
    std::size_t bad_qty = 0;             // N or M with quantity <= 0: the order is removed
};

class BookBuilder {
public:
    // stream_of_token[t] is token t's stream (the master file); index 0 is unused.
    // Streams are numbered from 1.
    explicit BookBuilder(std::vector<std::int16_t> stream_of_token);

    BookBuilder(const BookBuilder&) = delete;
    BookBuilder& operator=(const BookBuilder&) = delete;

    void apply(const mtbt::OrderMsg& message);
    void apply(const mtbt::TradeMsg& message);

    // Removes every order of one stream: the first step of loading its snapshot.
    void clear_stream(std::int16_t stream) noexcept;

    std::optional<BookOrder> find(OrderId id) const noexcept;

    std::int32_t max_token() const noexcept { return static_cast<std::int32_t>(tokens_.size()) - 1; }
    std::int16_t stream_count() const noexcept { return static_cast<std::int16_t>(streams_.size() - 1); }
    std::int16_t stream_of(std::int32_t token) const noexcept { return tokens_[static_cast<std::size_t>(token)].stream; }

    std::uint64_t token_hash(std::int32_t token) const noexcept { return tokens_[static_cast<std::size_t>(token)].hash; }
    std::size_t token_orders(std::int32_t token) const noexcept { return tokens_[static_cast<std::size_t>(token)].count; }
    std::uint64_t stream_hash(std::int16_t stream) const noexcept { return streams_[static_cast<std::size_t>(stream)].hash; }
    std::size_t stream_orders(std::int16_t stream) const noexcept { return streams_[static_cast<std::size_t>(stream)].count; }
    std::size_t orders() const noexcept { return index_.size(); }

    // Every order of one stream, by token, oldest first within a token. Used to build snapshots.
    template <class F>
    void for_each_order(std::int16_t stream, F&& f) const {
        for (const std::int32_t token : streams_[static_cast<std::size_t>(stream)].tokens) {
            for (const Entry* e = tokens_[static_cast<std::size_t>(token)].head; e != nullptr; e = e->next) {
                f(e->order);
            }
        }
    }

    const BookCounters& counters() const noexcept { return counters_; }

private:
    struct Entry {
        Entry* next = nullptr; // the token's list while live; the pool's free list while free
        Entry* prev = nullptr;
        BookOrder order;
    };
    struct TokenBook {
        Entry* head = nullptr;
        Entry* tail = nullptr;
        std::size_t count = 0;
        std::uint64_t hash = 0;
        std::int16_t stream = 0;
    };
    struct StreamBook {
        std::vector<std::int32_t> tokens;
        std::size_t count = 0;
        std::uint64_t hash = 0;
    };

    bool valid_token(std::int32_t token) const noexcept {
        return token >= 1 && static_cast<std::size_t>(token) < tokens_.size();
    }
    void insert(const BookOrder& order);
    void erase(Entry* e) noexcept;
    // Changes a live order's image; moves it to another token if the token changed.
    void update(Entry* e, const BookOrder& order);
    void add_hash(const BookOrder& o) noexcept;
    void remove_hash(const BookOrder& o) noexcept;

    std::vector<TokenBook> tokens_;
    std::vector<StreamBook> streams_;
    FreeListPool<Entry> pool_;
    OrderIndex<Entry> index_;
    BookCounters counters_;
};

} // namespace nse::feed
