#pragma once

// One side of a book: its price levels, best first (Stage 3, change 3).
//
//   keys_:   [ worst ... second best, best ]   sorted ascending, contiguous
//   levels_: [ Level*  ... Level*,      Level* ] the same order
//   pool_:   the Level objects themselves; they never move, so an order keeps a
//            plain Level* to the level it rests in
//
// The key is the price for bids and minus the price for asks, so both sides sort
// ascending and the best price is always at the back. Most activity is at or near
// the best price: adding or removing a level there moves almost nothing, and the
// matching loop takes levels off the back.
//
// Lookup by price scans keys_ from the best price backwards for at most kScan
// levels, then binary-searches the rest (change 3c). Most lookups land at or near
// the best, where the scan is a few steps whose branch the CPU predicts; a binary
// search takes log2(levels) steps that are each a coin flip (change 3: 9.4 branch
// mispredicts per event, against 6.7 with a scan). A scan of the whole side (3b)
// was faster on average but slower in the tail, for orders resting deep in the book,
// so the scan is bounded. keys_ holds nothing but the keys: consecutive memory.
// Replaces std::map, whose every level was a separate heap node (a pointer chase per step, and a rebalance per insert/erase).
// clear() keeps all memory: a reused side allocates only when it grows past its
// largest size so far.

#include "matching/api.hpp"
#include "matching/pool.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nse {

template <class OrderT>
struct PriceLevel {
    Price price = 0;
    Qty total_qty = 0;
    std::uint32_t count = 0;
    Side side = Side::Buy; // fits in the padding after count: the level stays 48 bytes
    OrderT* head = nullptr; // oldest order: matched first
    OrderT* tail = nullptr; // newest order: new arrivals go here
    PriceLevel* next = nullptr; // the pool's free-list link while the slot is free
};

template <class OrderT>
class PriceLevels {
public:
    using Level = PriceLevel<OrderT>;
    static constexpr std::size_t kScan = 32; // levels scanned from the best before a binary search

    explicit PriceLevels(Side side) noexcept : side_(side) {}
    PriceLevels(const PriceLevels&) = delete;
    PriceLevels& operator=(const PriceLevels&) = delete;

    bool empty() const noexcept { return levels_.empty(); }
    std::size_t size() const noexcept { return levels_.size(); }

    // The best level. The side must not be empty.
    Level& best() const noexcept { return *levels_.back(); }
    // The i-th level from the best (0 = best).
    Level& level(std::size_t i) const noexcept { return *levels_[levels_.size() - 1 - i]; }

    // The level at `price`, or nullptr.
    Level* find(Price price) const noexcept {
        const std::size_t i = position(key(price));
        return i < keys_.size() && keys_[i] == key(price) ? levels_[i] : nullptr;
    }

    // The level at `price`, created empty if there is none.
    Level& find_or_add(Price price) {
        const std::int64_t k = key(price);
        const std::size_t i = position(k);
        if (i < keys_.size() && keys_[i] == k) {
            return *levels_[i];
        }
        Level* level = pool_.allocate();
        *level = Level{.price = price, .side = side_};
        keys_.insert(keys_.begin() + static_cast<std::ptrdiff_t>(i), k);
        levels_.insert(levels_.begin() + static_cast<std::ptrdiff_t>(i), level);
        return *level;
    }

    // Removes a level of this side (it should be empty: its orders are not touched).
    void erase(Level& level) noexcept {
        if (&level == levels_.back()) {
            pop_best();
            return;
        }
        const std::size_t i = position(key(level.price));
        keys_.erase(keys_.begin() + static_cast<std::ptrdiff_t>(i));
        levels_.erase(levels_.begin() + static_cast<std::ptrdiff_t>(i));
        pool_.release(&level);
    }

    void pop_best() noexcept {
        pool_.release(levels_.back());
        keys_.pop_back();
        levels_.pop_back();
    }

    void clear() noexcept {
        keys_.clear();
        levels_.clear();
        pool_.reset();
    }

private:
    std::int64_t key(Price price) const noexcept {
        return side_ == Side::Buy ? static_cast<std::int64_t>(price) : -static_cast<std::int64_t>(price);
    }

    // The first position whose key is not less than `k` (std::lower_bound's answer):
    // a scan of up to kScan keys from the back, where the best price is, then a binary
    // search of the keys before them.
    std::size_t position(std::int64_t k) const noexcept {
        std::size_t i = keys_.size();
        const std::size_t stop = i > kScan ? i - kScan : 0;
        while (i > stop && keys_[i - 1] >= k) {
            --i;
        }
        if (i > stop || i == 0) {
            return i; // found within the scan (keys_[i - 1] < k), or reached the front
        }
        return static_cast<std::size_t>(std::lower_bound(keys_.begin(), keys_.begin() + static_cast<std::ptrdiff_t>(i), k) -
                                        keys_.begin());
    }

    Side side_;
    std::vector<std::int64_t> keys_;
    std::vector<Level*> levels_;
    FreeListPool<Level> pool_;
};

} // namespace nse
