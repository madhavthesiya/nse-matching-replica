#pragma once

// The sender's clock readings, shared with the receiver to measure one-way latency
// (Stage 4). The sender writes the CLOCK_MONOTONIC time at which it took each data packet
// off the schedule; the receiver reads it when the packet's message is applied. Both run
// on one host, so one clock serves both and no clock sync is needed.
//
// The table is a file in /dev/shm (shared memory), mapped by both processes:
//   int64 magic, int64 streams, int64 base[streams + 1], int64 count[streams + 1],
//   then one int64 per (stream, seq): base[s] + seq - 1. 0 means "not sent yet".
// Slots are written and read through std::atomic_ref (release / acquire), so a receiver
// that sees a time also sees it whole.

#include <cstdint>
#include <span>
#include <string>

namespace nse::net {

class SendTimes {
public:
    // The sender: creates (or replaces) the table for streams with these last sequence
    // numbers. last_seq[0] is unused.
    static SendTimes create(const std::string& path, std::span<const std::int32_t> last_seq);
    // The receiver: opens an existing table.
    static SendTimes open(const std::string& path);

    SendTimes() = default;
    SendTimes(SendTimes&& other) noexcept;
    SendTimes& operator=(SendTimes&& other) noexcept;
    SendTimes(const SendTimes&) = delete;
    SendTimes& operator=(const SendTimes&) = delete;
    ~SendTimes();

    explicit operator bool() const noexcept { return base_ != nullptr; }

    void set(std::int16_t stream, std::int32_t seq, std::int64_t ns) noexcept;
    // 0 if unknown (outside the table or not sent yet).
    std::int64_t get(std::int16_t stream, std::int32_t seq) const noexcept;

private:
    std::int64_t* slot(std::int16_t stream, std::int32_t seq) const noexcept;

    std::int64_t* base_ = nullptr;
    std::size_t bytes_ = 0;
    std::int64_t streams_ = 0;
};

} // namespace nse::net
