#pragma once

// A bounded single-producer, single-consumer ring (Stage 4, Version B of the receiver).
// One thread pushes, one other thread pops; nothing else may touch it.
//
// Memory ordering, the whole argument:
//   - The producer writes the slot, then publishes it with a release store of tail_.
//     The consumer reads tail_ with acquire before reading the slot, so it sees the write.
//   - The consumer reads the slot, then frees it with a release store of head_. The
//     producer reads head_ with acquire before overwriting a slot, so the read is done.
//   - Each index has one writer, so plain load-modify-store is enough: no read-modify-write
//     atomics, no compare-and-swap.
//
// Layout: each side writes only its own cache line (head_ and the consumer's cached copy of
// tail_; tail_ and the producer's cached copy of head_). The cached copies mean each side
// reads the other's line only when the ring looks full (producer) or empty (consumer), not
// on every operation. Both choices are template parameters so a benchmark can measure them
// (bench/bench_spsc.cpp): kAlign = 8 puts everything on one line (false sharing), and
// kCached = false reads the other side's index every time.
//
// Indices count up without wrapping (a 64-bit counter will not overflow); the slot is
// index & mask, so the capacity must be a power of two.

#include <atomic>
#include <bit>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace nse::net {

template <typename T, std::size_t kAlign = 64, bool kCached = true>
class SpscRing {
    static_assert(std::is_trivially_copyable_v<T>, "slots are copied in and out");
    static_assert(std::has_single_bit(kAlign) && kAlign >= alignof(std::atomic<std::size_t>));

public:
    explicit SpscRing(std::size_t capacity)
        : capacity_(capacity), mask_(capacity - 1), slots_(std::make_unique<T[]>(capacity)) {
        if (capacity < 2 || !std::has_single_bit(capacity)) {
            throw std::invalid_argument("SpscRing: the capacity must be a power of two, at least 2");
        }
    }
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    std::size_t capacity() const noexcept { return capacity_; }

    // Producer only. False if the ring is full (nothing is written).
    bool try_push(const T& value) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - head_seen() == capacity_) {
            if (tail - refresh_head() == capacity_) {
                return false;
            }
        }
        slots_[tail & mask_] = value;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Consumer only. The oldest value, or nullptr if the ring is empty. The pointer stays
    // valid until pop().
    const T* front() noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_seen()) {
            if (head == refresh_tail()) {
                return nullptr;
            }
        }
        return &slots_[head & mask_];
    }

    // Consumer only, after front() returned a value.
    void pop() noexcept { head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

    // Either thread; a snapshot that may be stale by the time it returns.
    std::size_t size_approx() const noexcept {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }

private:
    // The producer's view of head_: its cached copy, or (uncached) the real thing.
    std::size_t head_seen() noexcept {
        if constexpr (kCached) {
            return head_cache_;
        } else {
            return head_.load(std::memory_order_acquire);
        }
    }
    std::size_t refresh_head() noexcept {
        head_cache_ = head_.load(std::memory_order_acquire);
        return head_cache_;
    }
    std::size_t tail_seen() noexcept {
        if constexpr (kCached) {
            return tail_cache_;
        } else {
            return tail_.load(std::memory_order_acquire);
        }
    }
    std::size_t refresh_tail() noexcept {
        tail_cache_ = tail_.load(std::memory_order_acquire);
        return tail_cache_;
    }

    // Consumer's line.
    alignas(kAlign) std::atomic<std::size_t> head_{0};
    std::size_t tail_cache_ = 0;
    // Producer's line.
    alignas(kAlign) std::atomic<std::size_t> tail_{0};
    std::size_t head_cache_ = 0;
    // Read-only after construction: shared by both without contention.
    alignas(kAlign) const std::size_t capacity_;
    const std::size_t mask_;
    std::unique_ptr<T[]> slots_;
};

} // namespace nse::net
