#pragma once

// The receiver's side of tick recovery (Stage 4, PR 4.4). When a gap has stayed open for
// `gap_timeout` (long enough that line B's copy would have arrived), the receiver asks the
// recovery server for the missing range over TCP. The policy, from the spec and the plan:
//
//   when      a gap open for gap_timeout; never sooner (line B usually fills it first)
//   what      ONE request from the first missing message to the last missing one known,
//             held packets in between included (they return as duplicates), capped at
//             max_messages (spec: 300,000); the rest is asked for next time. The spacing
//             rule makes requests scarce and bytes cheap: 1,900 separate holes asked for
//             one by one would take 19 s at 10 ms each
//   how often at least min_request_gap between requests, across all streams: the spec's
//             10 ms plus a 2 ms margin, counted from when each request was actually sent,
//             because the server measures the gap between arrivals, not between our calls
//   per conn  one request per connection, sent right after connecting (spec: within 1 s)
//   at once   at most one request per stream in flight
//   errors    'E', a dropped connection or no answer within response_timeout: counted, and
//             the gap is asked for again later, under the same spacing rule
//
//   snapshot  request_snapshot() asks for a stream's book picture ('O', answered 'B' and a
//             snapshot). If it is refused or fails, snapshots of that stream wait
//             snapshot_backoff, and tick recovery is used meanwhile
//
// Everything is non-blocking, so recovery never stalls the receiver's multicast loop: the
// receiver calls poll() on each pass, and recovered packets go through the same sequencer
// as the two lines' (a recovered message the lines delivered meanwhile is a duplicate).

#include "mtbt/codec.hpp"
#include "mtbt/messages.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace nse::net {

struct RecoveryPolicy {
    std::int64_t gap_timeout = 1'000'000;          // ns
    std::int64_t min_request_gap = 12'000'000;     // ns (spec: 10 ms; +2 ms for jitter)
    std::int32_t max_messages = 300'000;           // per request (spec)
    std::int64_t response_timeout = 2'000'000'000; // ns
    std::int64_t snapshot_backoff = 1'000'000'000; // ns after a refused or failed snapshot
};

struct RecoveryCounters {
    std::size_t requests = 0;
    std::size_t refused = 0;        // answered 'E'
    std::size_t failed = 0;         // connection failed, dropped early, or timed out
    std::size_t packets = 0;        // data packets received over TCP
    std::size_t bad_packets = 0;    // undecodable, or for another stream
    std::size_t snapshots = 0;      // snapshot requests
    std::size_t snapshots_loaded = 0;
};

class RecoveryClient {
public:
    RecoveryClient(std::string interface, std::uint16_t port, std::int16_t streams, RecoveryPolicy policy);
    ~RecoveryClient();
    RecoveryClient(const RecoveryClient&) = delete;
    RecoveryClient& operator=(const RecoveryClient&) = delete;

    const RecoveryPolicy& policy() const noexcept { return policy_; }

    // Whether a request for `stream` may start now (none in flight for it, spacing respected).
    bool may_request(std::int16_t stream, std::int64_t now) const noexcept;
    // Starts a request for [first, last], capped at max_messages. Call only if may_request.
    void request(std::int16_t stream, std::int32_t first, std::int32_t last, std::int64_t now);
    // Like may_request, and no snapshot of this stream failed within snapshot_backoff.
    bool may_snapshot(std::int16_t stream, std::int64_t now) const noexcept;
    void request_snapshot(std::int16_t stream, std::int64_t now);
    bool in_flight(std::int16_t stream) const noexcept { return slots_[static_cast<std::size_t>(stream)].fd >= 0; }

    // Moves every open request along; calls on_packet(stream, packet) for each data packet
    // received, and on_snapshot(stream, header, orders) for each snapshot. Returns true if any data packet arrived (failed attempts are not activity:
    // a receiver retrying a dead server must still be able to go idle).
    template <class F, class G>
    bool poll(std::int64_t now, F&& on_packet, G&& on_snapshot) {
        bool any = false;
        for (std::size_t s = 1; s < slots_.size(); ++s) {
            Slot& slot = slots_[s];
            if (slot.fd < 0) {
                continue;
            }
            progress(slot, now);
            while (slot.fd >= 0) {
                const std::span<const std::byte> rest = std::span<const std::byte>(slot.in).subspan(slot.in_at);
                if (slot.snapshot && slot.response_seen) {
                    mtbt::SnapshotHeader header;
                    if (rest.size() < mtbt::kSnapshotHeaderSize) {
                        break;
                    }
                    if (mtbt::decode_snapshot_header(rest, header) != mtbt::DecodeError::Ok) {
                        ++slot.counters.bad_packets;
                        close(slot, true);
                        break;
                    }
                    if (rest.size() < static_cast<std::size_t>(header.size)) {
                        break;
                    }
                    if (mtbt::decode_snapshot(rest.first(static_cast<std::size_t>(header.size)), header,
                                              snapshot_orders_) != mtbt::DecodeError::Ok ||
                        header.stream_id != static_cast<std::int16_t>(s)) {
                        ++slot.counters.bad_packets;
                        close(slot, true);
                        break;
                    }
                    slot.in_at += static_cast<std::size_t>(header.size);
                    ++slot.counters.snapshots_loaded;
                    on_snapshot(static_cast<std::int16_t>(s), header, snapshot_orders_);
                    any = true;
                    continue;
                }
                const std::optional<int> length = mtbt::next_packet_length(rest);
                if (!length || rest.size() < static_cast<std::size_t>(*length)) {
                    break;
                }
                const std::span<const std::byte> packet = rest.first(static_cast<std::size_t>(*length));
                slot.in_at += packet.size();
                if (!slot.response_seen) {
                    if (!take_response(slot, packet)) {
                        break; // refused or malformed: closed
                    }
                } else if (accept(slot, packet)) {
                    on_packet(static_cast<std::int16_t>(s), packet);
                    any = true;
                }
            }
            finish_if_done(slot);
        }
        return any;
    }

    const RecoveryCounters& counters(std::int16_t stream) const noexcept {
        return slots_[static_cast<std::size_t>(stream)].counters;
    }

private:
    struct Slot {
        int fd = -1;
        std::int16_t stream = 0;
        std::int64_t started = 0;
        std::byte request[mtbt::kRequestSize] = {};
        std::size_t request_sent = 0;
        bool response_seen = false;
        bool snapshot = false;               // this request is for a snapshot
        std::int64_t snapshot_backoff_until = 0;
        bool eof = false;
        std::vector<std::byte> in;
        std::size_t in_at = 0;
        RecoveryCounters counters;
    };

    bool progress(Slot& slot, std::int64_t now);       // send the request, read what arrived
    bool take_response(Slot& slot, std::span<const std::byte> packet);
    bool accept(Slot& slot, std::span<const std::byte> packet);
    void finish_if_done(Slot& slot);
    void close(Slot& slot, bool failed);
    void start(Slot& slot, const mtbt::Request& request, std::int64_t now);
    void connect_slot(Slot& slot);

    std::string interface_;
    std::uint16_t port_;
    RecoveryPolicy policy_;
    std::vector<Slot> slots_; // index 0 unused
    std::int64_t last_request_ = 0;
    bool requested_before_ = false;
    std::vector<mtbt::OrderMsg> snapshot_orders_; // reused for every snapshot
};

} // namespace nse::net
