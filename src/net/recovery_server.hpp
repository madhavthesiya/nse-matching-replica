#pragma once

// The tick-recovery server (Stage 4, PR 4.4): resends messages a receiver lost on both lines,
// over TCP, following NSE's rules (docs/nse-format.md, "Tick recovery over TCP"):
//
//   1. The client connects and must send its request within 1 second, or it is disconnected
//      without an answer.
//   2. The request is 11 bytes, no header: 'R', stream, first seq, last seq.
//   3. The server answers with a 10-byte response, type 'Y', status 'S' or 'E'. After 'S'
//      come the requested messages, as normal packets, back to back. Then the server closes
//      the connection: one request per connection.
//
// Limits (spec): at most 300,000 messages per request; at least 10 ms between requests from
// one address; at most 13 connections at once and 100 a second from one address. A request
// for messages not yet sent on the multicast lines is refused with 'E': the server only
// resends what the exchange has already published.
//
// The same server also answers snapshot requests ('O', both sequence fields 0) when given a
// snapshot interval: response 'B', then the stream's latest snapshot (net/snapshot_store.hpp).
// NSE runs the snapshot server separately; one service is enough here.
//
// The server runs on its own thread with poll(), serving many clients at once; output that
// the socket cannot take yet is kept and sent when it can. Snapshots are refreshed by the
// same thread, so they need no lock.

#include "mtbt/messages.hpp"
#include "net/feed_file.hpp"
#include "net/snapshot_store.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace nse::net {

struct RecoveryLimits {
    std::int32_t max_messages = 300'000;
    std::int64_t min_request_gap = 10'000'000;    // ns between requests from one address
    std::int64_t request_deadline = 1'000'000'000; // ns from connecting to a complete request
    int max_connections = 13;                     // at once, per address
    int max_connects_per_second = 100;            // per address
};

// Why a request was refused ('E'), or a connection dropped.
enum class Refusal : std::uint8_t {
    BadRequest,    // not 'R', or a malformed request
    BadStream,     // no such stream
    BadRange,      // first < 1 or last < first
    TooMany,       // more than max_messages
    NotSentYet,    // asks for messages the lines have not carried yet
    TooSoon,       // under min_request_gap after this address's previous request
    NoSnapshot,    // a snapshot request before the first snapshot of that stream
    kCount
};

const char* to_string(Refusal refusal) noexcept;

struct RecoveryServerStats {
    std::size_t connections = 0;        // accepted
    std::size_t refused_connections = 0; // over the connection limits: closed at once
    std::size_t deadline_closed = 0;    // no complete request within the deadline
    std::size_t requests = 0;
    std::size_t served = 0;             // requests answered 'S'
    std::size_t messages = 0;           // messages resent
    std::size_t snapshots_served = 0;
    std::size_t snapshots_taken = 0;
    std::size_t refusals[static_cast<int>(Refusal::kCount)] = {};
};

class RecoveryServer {
public:
    // Listens on interface:port (port 0: any free port; see port()). snapshot_interval: the
    // snapshot refresh interval in exchange time (ns); 0: no snapshot service.
    RecoveryServer(const FeedFile& feed, const std::string& interface, std::uint16_t port,
                   RecoveryLimits limits = {}, mtbt::Nanos snapshot_interval = 0);
    ~RecoveryServer(); // stops the thread
    RecoveryServer(const RecoveryServer&) = delete;
    RecoveryServer& operator=(const RecoveryServer&) = delete;

    std::uint16_t port() const noexcept { return port_; }

    // The lines have carried stream `stream` up to `seq` (called by the sender).
    void publish(std::int16_t stream, std::int32_t seq) noexcept;
    // Everything in the feed counts as sent (for tests and for serving after a run).
    void publish_all() noexcept;

    void start();
    void stop();

    RecoveryServerStats stats() const;

private:
    struct Client;
    void run();
    void accept_clients(std::int64_t now);
    // Returns false when the client is finished and should be closed.
    bool serve(Client& client, std::int64_t now);
    void answer(Client& client, std::int64_t now);

    const FeedFile& feed_;
    RecoveryLimits limits_;
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::vector<std::vector<std::uint32_t>> index_; // [stream][seq - 1]: packet index in the feed
    std::unique_ptr<std::atomic<std::int32_t>[]> published_; // [stream]
    struct Peer { // what the limits track per client address
        int connections = 0;
        std::vector<std::int64_t> recent_connects; // accept times within the last second
        std::int64_t last_request = 0;
    };
    std::vector<std::unique_ptr<Client>> clients_;
    std::unordered_map<std::uint32_t, Peer> peers_;
    std::optional<SnapshotStore> snapshots_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    mutable std::mutex stats_mutex_;
    RecoveryServerStats stats_;
};

} // namespace nse::net
