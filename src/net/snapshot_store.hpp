#pragma once

// The exchange's picture of each stream's book, for snapshot recovery (Stage 4, PR 4.5).
//
// NSE's snapshot server holds the latest book of each stream, rebuilt from the feed and
// refreshed every 30 seconds (docs/nse-format.md, "Snapshot recovery"). Here the refresh
// interval is in EXCHANGE time (the messages' timestamps), 1 s by default: the sample's
// regular market is only 12 s long, so 30 s would mean one snapshot for the whole run.
//
// The store follows what the lines have published (it never shows the future), applies
// each stream's messages in sequence order to its own BookBuilder, and just before
// applying the first message at or past a refresh boundary it encodes that stream's book
// as a snapshot: 16-byte header (with the last sequence number it includes), then one
// 30-byte record per resting order. A stream's book depends only on its own messages, so
// streams advance independently.

#include "feed/book_builder.hpp"
#include "mtbt/messages.hpp"
#include "net/feed_file.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nse::net {

struct Snapshot {
    std::vector<std::byte> bytes; // header + records, exactly as sent
    std::int32_t last_seq = 0;    // the book after this stream message
    mtbt::Nanos time = 0;         // exchange time of that message
    std::size_t orders = 0;
};

class SnapshotStore {
public:
    // Each token belongs to the stream its messages are sent on, so the feed itself says
    // which stream a token is on: no master file needed.
    SnapshotStore(const FeedFile& feed, mtbt::Nanos interval);

    // Applies stream `stream`'s messages up to `published`, taking snapshots on the way.
    void advance(std::int16_t stream, std::int32_t published);

    // The latest snapshot of `stream`, or nullptr if none has been taken yet.
    const Snapshot* latest(std::int16_t stream) const noexcept;

    std::size_t taken() const noexcept { return taken_; }

private:
    void take(std::int16_t stream);

    const FeedFile& feed_;
    mtbt::Nanos interval_;
    feed::BookBuilder book_;
    std::vector<std::vector<std::uint32_t>> index_; // [stream][seq - 1] -> packet index
    std::vector<std::int32_t> applied_;             // [stream]
    std::vector<mtbt::Nanos> next_boundary_;        // [stream]; 0: not started
    std::vector<mtbt::Nanos> last_time_;            // [stream]: time of the last applied message
    std::vector<Snapshot> latest_;                  // [stream]; last_seq 0 and empty: none
    std::size_t taken_ = 0;
};

} // namespace nse::net
