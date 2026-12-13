#pragma once

// Puts one stream's packets back in order (Stage 4). Each stream arrives on two lines, A and
// B, and B lags A on purpose (docs/nse-format.md, "Redundant lines"). So the receiver sees
// most messages twice, and when A loses one, B's copy arrives late, after A has delivered
// the messages that follow it. The sequencer handles all of that:
//
//   seq <  expected               a duplicate (the other line's copy, or a repeat): dropped
//   seq == expected               the next message: the caller applies it, then drains
//   expected < seq < expected+cap early: held in a ring until the gap before it fills
//   seq >= expected + cap         too far ahead: the ring cannot hold it (overflow)
//
// The ring is a fixed array of packet-sized slots indexed by seq mod capacity (a power of
// two), allocated once: holding and draining packets allocates nothing.
//
// A GAP is a missing `expected` while something later is known to exist: a later packet
// was held, or a heartbeat announced a higher last sequence number. The receiver times how
// long a gap stays open; tick recovery (PR 4.4) starts from there.

#include "mtbt/messages.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace nse::net {

enum class Offer : std::uint8_t {
    Next,      // seq == expected: apply it now, then call drain()
    Held,      // early: stored until the gap before it fills
    Duplicate, // already applied or already held: dropped
    TooFar,    // beyond the ring: dropped (the caller must recover some other way)
};

struct SequencerCounters {
    std::size_t next = 0;
    std::size_t held = 0;
    std::size_t duplicates = 0;
    std::size_t too_far = 0;
    std::size_t drained = 0;      // held packets applied later
    std::size_t held_peak = 0;    // the most packets held at once: the ring's high-water mark
    std::size_t skipped = 0;      // sequence numbers jumped over by skip_to (snapshots)
};

class StreamSequencer {
public:
    // capacity: a power of two, at least 2.
    explicit StreamSequencer(std::size_t capacity);

    // Sorts one data packet. `packet` is the whole packet; only Held copies it.
    Offer offer(std::int32_t seq, std::span<const std::byte> packet) noexcept;

    // The caller applied the message `expected` (an Offer::Next): move past it.
    void advance() noexcept;

    // If the message `expected` is held, hands it out, moves past it and returns true.
    // The span stays valid until the next offer().
    bool drain(std::span<const std::byte>& packet) noexcept;

    // A heartbeat said the stream has sent up to `last_seq`.
    void note_last_seq(std::int32_t last_seq) noexcept;

    // After a snapshot that covers up to `seq`: everything up to it is done. Held packets
    // at or below it are discarded. Later ones stay and drain as usual.
    void skip_to(std::int32_t seq) noexcept;

    std::int32_t expected() const noexcept { return expected_; }
    std::int32_t highest_known() const noexcept { return highest_; }
    bool has_gap() const noexcept { return highest_ >= expected_; }
    std::size_t held() const noexcept { return held_; }
    std::size_t capacity() const noexcept { return mask_ + 1; }

    // The first held seq after `expected`, or highest_known() + 1 if none is held: the
    // missing range is [expected(), first_held_after_gap() - 1]. O(gap length).
    std::int32_t first_held_after_gap() const noexcept;

    // The last missing seq at or below `limit`: the largest seq in [expected(), min(limit,
    // highest_known())] that is not held (anything past the ring counts as missing, since
    // it was dropped as too far). expected() - 1 if nothing is missing. O(ring) at most.
    std::int32_t last_missing(std::int32_t limit) const noexcept;

    const SequencerCounters& counters() const noexcept { return counters_; }

private:
    struct Slot {
        std::int32_t seq = 0; // 0: empty (data sequence numbers start at 1)
        std::uint8_t length = 0;
        std::byte bytes[mtbt::kLargestPacket];
    };

    Slot& slot(std::int32_t seq) noexcept { return slots_[static_cast<std::size_t>(seq) & mask_]; }
    const Slot& slot(std::int32_t seq) const noexcept { return slots_[static_cast<std::size_t>(seq) & mask_]; }

    std::unique_ptr<Slot[]> slots_;
    std::size_t mask_;
    std::int32_t expected_ = 1;
    std::int32_t highest_ = 0;
    std::size_t held_ = 0;
    SequencerCounters counters_;
};

} // namespace nse::net
