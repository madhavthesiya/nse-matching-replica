#include "net/sequencer.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace nse::net {

StreamSequencer::StreamSequencer(std::size_t capacity)
    : slots_(capacity >= 2 && (capacity & (capacity - 1)) == 0 ? std::make_unique<Slot[]>(capacity)
                                                                : nullptr),
      mask_(capacity - 1) {
    if (!slots_) {
        throw std::invalid_argument("StreamSequencer: capacity must be a power of two, at least 2");
    }
}

Offer StreamSequencer::offer(std::int32_t seq, std::span<const std::byte> packet) noexcept {
    highest_ = std::max(highest_, seq);
    if (seq < expected_) {
        ++counters_.duplicates;
        return Offer::Duplicate;
    }
    if (seq == expected_) {
        if (slot(seq).seq == seq) { // already held (the caller has not drained yet)
            ++counters_.duplicates;
            return Offer::Duplicate;
        }
        ++counters_.next;
        return Offer::Next;
    }
    if (static_cast<std::int64_t>(seq) - expected_ >= static_cast<std::int64_t>(capacity())) {
        ++counters_.too_far;
        return Offer::TooFar;
    }
    Slot& s = slot(seq);
    if (s.seq == seq) {
        ++counters_.duplicates;
        return Offer::Duplicate;
    }
    // Any older occupant is below expected (the ring spans [expected, expected + cap)), so
    // it was already applied or skipped: overwrite it.
    s.seq = seq;
    s.length = static_cast<std::uint8_t>(std::min(packet.size(), sizeof s.bytes));
    std::memcpy(s.bytes, packet.data(), s.length);
    ++held_;
    ++counters_.held;
    counters_.held_peak = std::max(counters_.held_peak, held_);
    return Offer::Held;
}

void StreamSequencer::advance() noexcept { ++expected_; }

bool StreamSequencer::drain(std::span<const std::byte>& packet) noexcept {
    Slot& s = slot(expected_);
    if (s.seq != expected_) {
        return false;
    }
    s.seq = 0;
    --held_;
    ++counters_.drained;
    ++expected_;
    packet = std::span<const std::byte>(s.bytes, s.length);
    return true;
}

void StreamSequencer::note_last_seq(std::int32_t last_seq) noexcept { highest_ = std::max(highest_, last_seq); }

void StreamSequencer::skip_to(std::int32_t seq) noexcept {
    if (seq < expected_) {
        return;
    }
    // Discard held packets in [expected, seq]: at most `capacity` slots to look at.
    const std::int64_t span = std::min<std::int64_t>(static_cast<std::int64_t>(seq) - expected_ + 1,
                                                     static_cast<std::int64_t>(capacity()));
    for (std::int64_t i = 0; i < span; ++i) {
        Slot& s = slot(static_cast<std::int32_t>(expected_ + i));
        if (s.seq != 0 && s.seq <= seq) {
            s.seq = 0;
            --held_;
        }
    }
    counters_.skipped += static_cast<std::size_t>(seq - expected_ + 1);
    expected_ = seq + 1;
    highest_ = std::max(highest_, seq);
}

std::int32_t StreamSequencer::first_held_after_gap() const noexcept {
    const std::int32_t end = static_cast<std::int32_t>(
        std::min<std::int64_t>(highest_, static_cast<std::int64_t>(expected_) + static_cast<std::int64_t>(mask_)));
    for (std::int32_t seq = expected_ + 1; seq <= end; ++seq) {
        if (slot(seq).seq == seq) {
            return seq;
        }
    }
    return highest_ + 1;
}

std::int32_t StreamSequencer::last_missing(std::int32_t limit) const noexcept {
    const std::int64_t end = std::min<std::int64_t>(limit, highest_);
    const std::int64_t ring_end = static_cast<std::int64_t>(expected_) + static_cast<std::int64_t>(mask_);
    for (std::int64_t seq = end; seq >= expected_; --seq) {
        if (seq > ring_end || slot(static_cast<std::int32_t>(seq)).seq != seq) {
            return static_cast<std::int32_t>(seq);
        }
    }
    return expected_ - 1;
}

} // namespace nse::net
