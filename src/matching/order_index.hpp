#pragma once

// OrderId -> T*, an open-addressing hash table (Stage 3, change 2).
//
//   slots_: [id 17 | ptr] [empty] [id 3 | ptr] [id 40 | ptr] [empty] ...
//
// Key and pointer sit side by side in one flat array, so a lookup is usually one
// cache line: no per-entry node and no pointer chase, unlike std::unordered_map.
//
// - Linear probing from a multiplicative ("Fibonacci") hash of the ID. NSE order
//   numbers are consecutive across the exchange, so the hash must spread nearby IDs.
// - At most half full: probes stay short. Growing doubles the array and re-inserts.
// - Erase shifts later entries of the same probe run back (no "deleted" markers), so
//   lookups never slow down as orders come and go.
// - clear() keeps the array: a reused table allocates only when it outgrows its
//   largest size so far.
// An empty slot holds a null pointer, so a stored pointer must never be null.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nse {

template <class T>
class OrderIndex {
public:
    static constexpr std::size_t kMinCapacity = 16;

    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return slots_.size(); }
    bool contains(std::uint64_t id) const noexcept { return find(id) != nullptr; }

    // The pointer stored for `id`, or nullptr.
    T* find(std::uint64_t id) const noexcept {
        if (size_ == 0) {
            return nullptr;
        }
        for (std::size_t i = home(id);; i = (i + 1) & mask_) {
            const Slot& s = slots_[i];
            if (s.value == nullptr) {
                return nullptr;
            }
            if (s.id == id) {
                return s.value;
            }
        }
    }

    // Asks the CPU to start loading the slot where a lookup of `id` begins (a hint:
    // no effect on the table). Lets a caller overlap the memory wait with other work.
    // Must be inlined: GCC treats __builtin_prefetch as free of side effects, so it
    // marks an out-of-line function that only prefetches "pure" and deletes every
    // call to it (found in -fdump-tree-all: "found to be looping pure").
    [[gnu::always_inline]] void prefetch(std::uint64_t id) const noexcept {
        if (!slots_.empty()) {
            __builtin_prefetch(&slots_[home(id)]);
        }
    }

    // Adds `id`, which must not be present, with a non-null pointer.
    void insert(std::uint64_t id, T* value) {
        if (2 * (size_ + 1) > slots_.size()) {
            grow();
        }
        place(id, value);
        ++size_;
    }

    // Removes `id` if present; returns whether it was.
    bool erase(std::uint64_t id) noexcept {
        if (size_ == 0) {
            return false;
        }
        std::size_t i = home(id);
        while (slots_[i].id != id || slots_[i].value == nullptr) {
            if (slots_[i].value == nullptr) {
                return false;
            }
            i = (i + 1) & mask_;
        }
        // Backward shift: walk the rest of the run; an entry that may live in the
        // hole (the hole is no further from its home than it is) moves into it.
        for (std::size_t j = (i + 1) & mask_; slots_[j].value != nullptr; j = (j + 1) & mask_) {
            const std::size_t from_home = (j - home(slots_[j].id)) & mask_;
            const std::size_t from_hole = (j - i) & mask_;
            if (from_home >= from_hole) {
                slots_[i] = slots_[j];
                i = j;
            }
        }
        slots_[i] = Slot{};
        --size_;
        return true;
    }

    // Empties the table and keeps its capacity.
    void clear() noexcept {
        if (size_ != 0) {
            for (Slot& s : slots_) {
                s = Slot{};
            }
            size_ = 0;
        }
    }

private:
    struct Slot {
        std::uint64_t id = 0;
        T* value = nullptr; // null: empty
    };

    std::size_t home(std::uint64_t id) const noexcept {
        return static_cast<std::size_t>((id * 0x9E3779B97F4A7C15ULL) >> shift_);
    }

    // Puts an entry in the first empty slot of its run. No size check.
    void place(std::uint64_t id, T* value) noexcept {
        std::size_t i = home(id);
        while (slots_[i].value != nullptr) {
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{id, value};
    }

    void grow() {
        const std::size_t capacity = slots_.empty() ? kMinCapacity : 2 * slots_.size();
        std::vector<Slot> old(capacity);
        old.swap(slots_);
        mask_ = capacity - 1;
        shift_ = 64 - std::countr_zero(capacity);
        for (const Slot& s : old) {
            if (s.value != nullptr) {
                place(s.id, s.value);
            }
        }
    }

    std::vector<Slot> slots_;
    std::size_t size_ = 0;
    std::size_t mask_ = 0;
    int shift_ = 64;
};

} // namespace nse
