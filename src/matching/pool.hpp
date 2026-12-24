#pragma once

// A pool of T slots with a free list (Stage 3, change 1: no allocator in the hot path).
//
//   chunks_:  [16 slots] [32 slots] [64 slots] ...   never move, never shrink
//   free_:    a released slot -> another released slot -> ... (linked through T::next)
//
// allocate() takes the most recently released slot, else the next never-used slot
// of the current chunk, else moves to the next chunk (allocating it only the first
// time a chunk is needed). release() pushes the slot on the free list. reset() makes
// every slot free in O(1) and keeps the chunks, so a reused pool allocates nothing
// once it has grown to the largest size it has needed.
//
// T must be default constructible, trivially destructible (a released slot is never
// destroyed) and have a member `T* next`, which the pool overwrites while the slot is
// free. allocate() returns a slot whose contents are unspecified: assign all of it.
//
// The pool keeps its memory, so AddressSanitizer cannot see a read of a released slot,
// and the old contents would still look right. Builds with NSE_INVARIANTS (debug and
// asan-ubsan) therefore wipe a slot on release, so that such a read gives a wrong answer.

#include <algorithm>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <vector>

namespace nse {

template <class T>
class FreeListPool {
    static_assert(std::is_trivially_destructible_v<T>, "released slots are never destroyed");

public:
    static constexpr std::size_t kFirstChunk = 16;  // most books hold few orders
    static constexpr std::size_t kMaxChunk = 4096;  // 256 KiB of 64-byte orders per chunk at most

    FreeListPool() = default;
    FreeListPool(const FreeListPool&) = delete;
    FreeListPool& operator=(const FreeListPool&) = delete;

    T* allocate() {
        if (free_ != nullptr) {
            T* slot = free_;
            free_ = slot->next;
            ++in_use_;
            return slot;
        }
        if (chunk_ == chunks_.size() || used_ == chunks_[chunk_].size) {
            next_chunk();
        }
        ++in_use_;
        return &chunks_[chunk_].slots[used_++];
    }

    void release(T* slot) noexcept {
#ifdef NSE_INVARIANTS
        *slot = T{}; // a stale read must show (see the top of this file)
#endif
        slot->next = free_;
        free_ = slot;
        --in_use_;
    }

    // Every slot becomes free; the chunks stay. Pointers handed out before are invalid.
    void reset() noexcept {
        free_ = nullptr;
        chunk_ = 0;
        used_ = 0;
        in_use_ = 0;
    }

    std::size_t in_use() const noexcept { return in_use_; }
    std::size_t capacity() const noexcept {
        std::size_t n = 0;
        for (const Chunk& c : chunks_) {
            n += c.size;
        }
        return n;
    }

private:
    struct Chunk {
        std::unique_ptr<T[]> slots;
        std::size_t size = 0;
    };

    // Moves to the next chunk, allocating it if this pool has never been this large.
    // Called when the current chunk has no never-used slot left (or there is none).
    void next_chunk() {
        if (!chunks_.empty() && chunk_ < chunks_.size()) {
            ++chunk_;
        }
        if (chunk_ == chunks_.size()) {
            const std::size_t size =
                chunks_.empty() ? kFirstChunk : std::min(2 * chunks_.back().size, kMaxChunk);
            chunks_.push_back(Chunk{std::make_unique<T[]>(size), size});
        }
        used_ = 0;
    }

    std::vector<Chunk> chunks_;
    T* free_ = nullptr;
    std::size_t chunk_ = 0;  // the chunk never-used slots come from
    std::size_t used_ = 0;   // slots of chunks_[chunk_] handed out since it became current
    std::size_t in_use_ = 0;
};

} // namespace nse
