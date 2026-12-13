#pragma once

// The feed receiver (Stage 4). Version A: one thread does everything. It joins both lines
// of every stream, busy-polls the sockets without blocking, puts each stream's packets back
// in order (net/sequencer.hpp: the first copy of each message wins, the other line's copy
// is dropped as a duplicate) and applies them to a BookBuilder, the receiver's book.
//
// It can record each stream's book hash after every message it applies, so a run can be
// checked message by message against the feed file (net/verify.hpp). With a send-time
// table it measures one-way latency: from the sender taking a packet off its schedule to
// the receiver having applied it to the book.
//
// A message lost on BOTH lines leaves a gap that only tick recovery can fill: with a
// recovery port set, the receiver asks the recovery server for it over TCP
// (net/recovery_client.hpp) and puts the answer through the same sequencer as the lines'
// packets. Without one, the stream stays stuck at the gap (counted and reported).
//
// Version B (config.pipeline): a second thread only receives. It stamps each datagram and
// hands it through an SPSC ring (net/spsc_ring.hpp) to the calling thread, which does
// everything else exactly as Version A does. Either thread can be pinned to a CPU. The
// receiving thread never drops: when the ring is full it waits (counted), and the kernel's
// receive buffer absorbs the burst.
//
// How the sockets are read (net/socket_reader.hpp), in either version: one recv() per
// datagram or recvmmsg() batches, busy-polling or blocking in epoll_wait. Blocking applies to
// the thread that reads the sockets; Version B's applying thread always spins on the ring.
// While blocked, the receiver wakes at least every millisecond to run recovery and to
// notice that the run is over, so a recovery answer can wait up to 1 ms for it.

#include "feed/book_builder.hpp"
#include "mtbt/messages.hpp"
#include "net/recovery_client.hpp"
#include "net/send_times.hpp"
#include "net/sequencer.hpp"
#include "net/socket_reader.hpp"
#include "net/udp.hpp"
#include "timing/histogram.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nse::net {

struct ReceiverConfig {
    FeedAddresses addresses;
    std::vector<std::int16_t> stream_of_token; // from the contract master; index 0 unused
    bool line_a = true;
    bool line_b = true;
    int rcvbuf = 8 << 20;                       // requested; the kernel caps it at net.core.rmem_max
    std::size_t ring = 1 << 16;                 // sequencer capacity per stream
    std::int64_t idle_exit = 1'000'000'000;     // ns without a packet, after the first, before giving up
    std::int64_t start_timeout = 30'000'000'000; // ns to wait for the first packet
    std::int64_t max_run = 0;                   // ns; stop after this long whatever happens; 0: no limit
    // When set (index 0 unused): stop as soon as every stream has applied this far.
    std::vector<std::int32_t> expect_last_seq;
    bool record_states = false;                 // keep each stream's hash after every message
    std::string send_times;                     // the sender's send-time table; empty: no latency
    std::uint16_t recovery_port = 0;            // the tick-recovery server; 0: no recovery
    RecoveryPolicy recovery;
    // Ask for a snapshot instead of ticks when a stream is this many messages behind, or
    // has applied nothing yet (a late join). 0: never ask for snapshots.
    std::int32_t snapshot_behind = 0;
    // Version B: a receiving thread feeds the applying (calling) thread through a ring.
    bool pipeline = false;
    std::size_t pipeline_ring = 1 << 16;        // slots of 64 bytes; a power of two
    int rx_cpu = -1;                            // pin the receiving thread; -1: no pin
    int apply_cpu = -1;                         // pin the calling thread during run(); -1: no pin
    // How the sockets are read (PR 4.8).
    ReadCall read_call = ReadCall::Recv;
    std::size_t read_batch = 32;                // datagrams per recvmmsg call
    WaitMode wait = WaitMode::BusyPoll;
};

struct StreamReport {
    SequencerCounters sequencer;
    std::int32_t applied_through = 0; // the last seq applied (all before it were applied too)
    std::int32_t highest_known = 0;   // from data or heartbeats
    std::size_t heartbeats = 0;
    std::size_t gaps = 0;             // times a gap opened
    std::int64_t gap_ns_max = 0;      // the longest a gap stayed open
    std::int64_t gap_ns_total = 0;
    bool gap_open = false;            // still open at the end: lost on both lines
    RecoveryCounters recovery;        // tick-recovery requests for this stream
    std::size_t recovered = 0;        // messages whose first copy came over TCP
    std::size_t snapshots_loaded = 0;
    std::size_t snapshots_stale = 0;  // not newer than what was already applied: ignored
    std::size_t skipped = 0;          // messages a snapshot covered (never applied one by one)
    std::vector<std::pair<std::int32_t, std::int32_t>> skipped_ranges; // [first, last] seqs
    std::vector<std::uint64_t> states; // states[seq - 1]: the stream's hash after message seq
};

struct ReceiverReport {
    feed::BookCounters book;
    std::vector<StreamReport> streams; // index 0 unused
    std::size_t datagrams[2] = {0, 0}; // per line, everything received
    std::size_t decode_errors = 0;
    std::size_t wrong_stream = 0;      // a packet whose header names another stream
    std::size_t unexpected = 0;        // decodable but not a feed message (a TCP response)
    std::size_t ring_full = 0;         // Version B: times the receiving thread found the ring full
    int rx_cpus = 0;                   // Version B: CPUs the receiving thread may run on
    std::uint64_t kernel_drops[2] = {0, 0};
    int rcvbuf_granted = 0;
    timing::Histogram first_copy_ns;   // send -> first copy received (either line)
    timing::Histogram applied_ns;      // send -> applied to the book
    std::size_t latency_unknown = 0;   // applied, but the send time was not in the table
    ReadCounters reads;                // system calls made to read the sockets
    std::int64_t elapsed_ns = 0;       // first packet to last
    // CPU time the whole process (every thread) used from the first packet to the end of
    // the run: what busy-polling costs. cpu_ns / elapsed_ns is the number of cores kept busy.
    std::int64_t cpu_ns = 0;
    bool started = false;              // anything arrived
    bool complete = false;             // no stream stuck, and every expected seq applied

    std::size_t applied() const;
};

class Receiver {
public:
    explicit Receiver(ReceiverConfig config); // opens and joins the sockets
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    // Receives until done (expected seqs reached), idle, or the start timeout. Call once.
    // With apply_cpu set, the calling thread is pinned during the run, then restored.
    ReceiverReport run();

    const feed::BookBuilder& book() const noexcept { return book_; }

private:
    struct Socket {
        Fd fd;
        Line line;
        std::int16_t stream;
    };

    // The loop's clock: when it started, and the first and last pass with any activity.
    struct RunClock {
        std::int64_t start = 0;
        std::int64_t first = 0;
        std::int64_t last = 0;
        std::int64_t cpu_first = 0; // the process's CPU time at the first packet
    };

    std::vector<int> socket_fds() const;

    ReceiverReport run_single();
    ReceiverReport run_pipeline();
    // After a pass of either loop: polls recovery; true when the run is over.
    bool pass_done(bool any, std::int64_t now, RunClock& clock);
    ReceiverReport finish(const RunClock& clock);
    // received: when the datagram was taken off the socket (0 if not measured).
    void on_datagram(std::size_t socket, std::span<const std::byte> bytes, std::int64_t received);
    void handle(const Socket& socket, std::span<const std::byte> bytes, std::int64_t received);
    // A data packet, from a line or from tick recovery.
    void on_data(std::int16_t stream, const mtbt::Packet& packet, std::span<const std::byte> bytes,
                 std::int64_t received, bool recovered);
    void update_gap(std::int16_t stream);
    void ask_for_gaps(std::int64_t now);
    bool poll_recovery(std::int64_t now);
    void on_snapshot(std::int16_t stream, const mtbt::SnapshotHeader& header,
                     const std::vector<mtbt::OrderMsg>& orders);
    void apply(std::int16_t stream, const mtbt::Packet& packet);
    void apply_held(std::int16_t stream, std::span<const std::byte> packet);
    bool all_done() const noexcept;

    ReceiverConfig config_;
    feed::BookBuilder book_;
    std::vector<Socket> sockets_;
    std::vector<StreamSequencer> sequencers_; // index 0 unused (a 2-slot placeholder)
    std::vector<std::int64_t> gap_opened_at_;
    SendTimes send_times_;
    std::optional<RecoveryClient> recovery_;
    int send_times_attempts_ = 0;
    ReceiverReport report_;
};

} // namespace nse::net
