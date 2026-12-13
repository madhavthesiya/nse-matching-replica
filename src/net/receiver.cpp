#include "net/receiver.hpp"

#include "mtbt/codec.hpp"
#include "net/spsc_ring.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <exception>
#include <limits>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <time.h>
#include <utility>
#include <variant>

namespace nse::net {

namespace {

// While blocked in epoll_wait, wake at least this often (recovery, the end of the run).
constexpr int kBlockTimeoutMs = 1;

// CPU time used so far by every thread of this process.
std::int64_t process_cpu_ns() noexcept {
    timespec ts{};
    ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

// One ring slot: a datagram and where it came from. 64 bytes, one cache line, so the two
// threads never share a line except the slot being handed over.
struct alignas(64) Datagram {
    std::int64_t received;
    std::uint16_t socket;
    std::uint8_t length;
    std::byte bytes[kMaxDatagram];
};
static_assert(sizeof(Datagram) == 64);

void set_affinity(pthread_t thread, const cpu_set_t& set, int cpu) {
    if (const int e = pthread_setaffinity_np(thread, sizeof set, &set); e != 0) {
        throw std::runtime_error("receiver: cannot pin a thread to CPU " + std::to_string(cpu) + ": " +
                                 std::strerror(e));
    }
}

void pin(pthread_t thread, int cpu) {
    if (cpu < 0 || cpu >= CPU_SETSIZE) {
        throw std::invalid_argument("receiver: no CPU " + std::to_string(cpu));
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<std::size_t>(cpu), &set);
    set_affinity(thread, set, cpu);
}

// Pins the calling thread for its lifetime, then puts its old CPU set back.
class ScopedPin {
public:
    explicit ScopedPin(int cpu) : active_(cpu >= 0) {
        if (active_) {
            if (const int e = pthread_getaffinity_np(pthread_self(), sizeof old_, &old_); e != 0) {
                throw std::runtime_error(std::string("receiver: cannot read this thread's CPUs: ") + std::strerror(e));
            }
            pin(pthread_self(), cpu);
        }
    }
    ~ScopedPin() {
        if (active_) {
            pthread_setaffinity_np(pthread_self(), sizeof old_, &old_);
        }
    }
    ScopedPin(const ScopedPin&) = delete;
    ScopedPin& operator=(const ScopedPin&) = delete;

private:
    bool active_;
    cpu_set_t old_{};
};

} // namespace

std::size_t ReceiverReport::applied() const {
    std::size_t n = 0;
    for (std::size_t s = 1; s < streams.size(); ++s) {
        n += static_cast<std::size_t>(streams[s].applied_through);
    }
    return n;
}

Receiver::Receiver(ReceiverConfig config)
    : config_(std::move(config)), book_(std::vector<std::int16_t>(config_.stream_of_token)) {
    const std::int16_t streams = book_.stream_count();
    if (streams < 1) {
        throw std::invalid_argument("receiver: the contract master has no streams");
    }
    if (!config_.line_a && !config_.line_b) {
        throw std::invalid_argument("receiver: no line to listen on");
    }
    report_.streams.resize(static_cast<std::size_t>(streams) + 1);
    if (config_.recovery_port != 0) {
        recovery_.emplace(config_.addresses.interface, config_.recovery_port, streams, config_.recovery);
    }
    gap_opened_at_.assign(static_cast<std::size_t>(streams) + 1, 0);
    sequencers_.emplace_back(2);
    for (std::int16_t s = 1; s <= streams; ++s) {
        sequencers_.emplace_back(config_.ring);
        if (config_.record_states) {
            const std::size_t expect = s < static_cast<std::int16_t>(config_.expect_last_seq.size())
                                           ? static_cast<std::size_t>(config_.expect_last_seq[static_cast<std::size_t>(s)])
                                           : 0;
            report_.streams[static_cast<std::size_t>(s)].states.reserve(expect);
        }
        for (const Line line : {Line::A, Line::B}) {
            if ((line == Line::A && !config_.line_a) || (line == Line::B && !config_.line_b)) {
                continue;
            }
            ReceiverSocketInfo info;
            Fd fd = open_multicast_receiver(config_.addresses.endpoint(line, s), config_.addresses.interface,
                                            config_.rcvbuf, &info);
            report_.rcvbuf_granted = info.rcvbuf_granted;
            sockets_.push_back(Socket{std::move(fd), line, s});
        }
    }
}

bool Receiver::all_done() const noexcept {
    if (config_.expect_last_seq.empty()) {
        return false;
    }
    for (std::size_t s = 1; s < sequencers_.size(); ++s) {
        const std::int32_t want = s < config_.expect_last_seq.size() ? config_.expect_last_seq[s] : 0;
        if (sequencers_[s].expected() <= want) {
            return false;
        }
    }
    return true;
}

void Receiver::apply_held(std::int16_t stream, std::span<const std::byte> packet) {
    mtbt::Packet p;
    if (mtbt::decode_packet(packet, p) != mtbt::DecodeError::Ok) {
        ++report_.decode_errors; // cannot happen: it decoded when it arrived
        return;
    }
    apply(stream, p);
}

void Receiver::apply(std::int16_t stream, const mtbt::Packet& p) {
    if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
        book_.apply(*o);
    } else if (const auto* t = std::get_if<mtbt::TradeMsg>(&p.body)) {
        book_.apply(*t);
    }
    StreamReport& r = report_.streams[static_cast<std::size_t>(stream)];
    r.applied_through = p.header.seq;
    if (config_.record_states) {
        r.states.push_back(book_.stream_hash(stream));
    }
    if (send_times_) {
        const std::int64_t sent = send_times_.get(stream, p.header.seq);
        if (sent > 0) {
            const std::int64_t now = now_ns();
            report_.applied_ns.record(static_cast<std::uint64_t>(std::max<std::int64_t>(0, now - sent)));
        } else {
            ++report_.latency_unknown;
        }
    }
}

void Receiver::on_datagram(std::size_t i, std::span<const std::byte> bytes, std::int64_t received) {
    const Socket& socket = sockets_[i];
    ++report_.datagrams[static_cast<int>(socket.line)];
    if (!send_times_ && !config_.send_times.empty() && send_times_attempts_ < 3) {
        ++send_times_attempts_;
        try { // the sender creates the table just before it sends
            send_times_ = SendTimes::open(config_.send_times);
        } catch (const std::exception&) {
        }
    }
    handle(socket, bytes, received);
}

void Receiver::handle(const Socket& socket, std::span<const std::byte> bytes, std::int64_t received) {
    mtbt::Packet p;
    if (mtbt::decode_packet(bytes, p) != mtbt::DecodeError::Ok) {
        ++report_.decode_errors;
        return;
    }
    if (p.header.stream_id != socket.stream) {
        ++report_.wrong_stream;
        return;
    }
    const auto s = static_cast<std::size_t>(socket.stream);
    if (const auto* hb = std::get_if<mtbt::HeartbeatMsg>(&p.body)) {
        ++report_.streams[s].heartbeats;
        sequencers_[s].note_last_seq(hb->last_seq);
    } else if (std::holds_alternative<mtbt::ResponseMsg>(p.body)) {
        ++report_.unexpected;
        return;
    } else {
        on_data(socket.stream, p, bytes, received, false);
    }
    update_gap(socket.stream);
}

void Receiver::on_data(std::int16_t stream, const mtbt::Packet& p, std::span<const std::byte> bytes,
                       std::int64_t received, bool recovered) {
    const auto s = static_cast<std::size_t>(stream);
    StreamSequencer& seq = sequencers_[s];
    const Offer offer = seq.offer(p.header.seq, bytes);
    if (offer == Offer::Next || offer == Offer::Held) {
        report_.streams[s].recovered += recovered ? 1 : 0;
        if (send_times_) {
            const std::int64_t sent = send_times_.get(stream, p.header.seq);
            if (sent > 0) {
                report_.first_copy_ns.record(static_cast<std::uint64_t>(std::max<std::int64_t>(0, received - sent)));
            }
        }
    }
    if (offer == Offer::Next) {
        apply(stream, p);
        seq.advance();
        std::span<const std::byte> held;
        while (seq.drain(held)) {
            apply_held(stream, held);
        }
    }
}

void Receiver::update_gap(std::int16_t stream) {
    const auto s = static_cast<std::size_t>(stream);
    const StreamSequencer& seq = sequencers_[s];
    StreamReport& r = report_.streams[s];
    // Gap timing: a gap is open while something beyond `expected` is known to exist.
    if (seq.has_gap() != r.gap_open) {
        const std::int64_t now = now_ns();
        if (seq.has_gap()) {
            ++r.gaps;
            gap_opened_at_[s] = now;
        } else {
            const std::int64_t open_for = now - gap_opened_at_[s];
            r.gap_ns_max = std::max(r.gap_ns_max, open_for);
            r.gap_ns_total += open_for;
        }
        r.gap_open = seq.has_gap();
    }
}

void Receiver::ask_for_gaps(std::int64_t now) {
    for (std::size_t s = 1; s < sequencers_.size(); ++s) {
        const auto stream = static_cast<std::int16_t>(s);
        const StreamSequencer& seq = sequencers_[s];
        if (!seq.has_gap() || recovery_->in_flight(stream) || now - gap_opened_at_[s] < recovery_->policy().gap_timeout) {
            continue;
        }
        const std::int64_t behind = static_cast<std::int64_t>(seq.highest_known()) - seq.expected() + 1;
        const bool late_join = seq.expected() == 1;
        if (config_.snapshot_behind > 0 && (late_join || behind >= config_.snapshot_behind) &&
            recovery_->may_snapshot(stream, now)) {
            recovery_->request_snapshot(stream, now);
        } else if (recovery_->may_request(stream, now)) {
            // One request spans every hole up to the last one known, held packets included
            // (they come back as duplicates): under the 10 ms rule, requests are the scarce
            // resource, not bytes.
            const std::int32_t cap = static_cast<std::int32_t>(
                std::min<std::int64_t>(std::numeric_limits<std::int32_t>::max(),
                                       static_cast<std::int64_t>(seq.expected()) + recovery_->policy().max_messages - 1));
            recovery_->request(stream, seq.expected(), seq.last_missing(cap), now);
        }
    }
}

void Receiver::on_snapshot(std::int16_t stream, const mtbt::SnapshotHeader& header,
                           const std::vector<mtbt::OrderMsg>& orders) {
    const auto s = static_cast<std::size_t>(stream);
    StreamSequencer& seq = sequencers_[s];
    StreamReport& r = report_.streams[s];
    if (header.last_seq < seq.expected()) {
        ++r.snapshots_stale; // the lines got us at least this far meanwhile
        return;
    }
    book_.clear_stream(stream);
    for (const mtbt::OrderMsg& o : orders) {
        book_.apply(o);
    }
    const std::int32_t first = seq.expected();
    if (header.last_seq > first) {
        r.skipped_ranges.emplace_back(first, header.last_seq - 1);
        r.skipped += static_cast<std::size_t>(header.last_seq - first);
    }
    if (config_.record_states) { // the state at last_seq is the snapshot's, and is checked
        r.states.resize(static_cast<std::size_t>(header.last_seq) - 1, 0);
        r.states.push_back(book_.stream_hash(stream));
    }
    r.applied_through = header.last_seq;
    ++r.snapshots_loaded;
    seq.skip_to(header.last_seq);
    std::span<const std::byte> held;
    while (seq.drain(held)) {
        apply_held(stream, held);
    }
    update_gap(stream);
}

bool Receiver::poll_recovery(std::int64_t now) {
    ask_for_gaps(now);
    return recovery_->poll(
        now,
        [this](std::int16_t stream, std::span<const std::byte> packet) {
            mtbt::Packet p;
            if (mtbt::decode_packet(packet, p) == mtbt::DecodeError::Ok) {
                on_data(stream, p, packet, send_times_ ? now_ns() : 0, true);
                update_gap(stream);
            }
        },
        [this](std::int16_t stream, const mtbt::SnapshotHeader& header, const std::vector<mtbt::OrderMsg>& orders) {
            on_snapshot(stream, header, orders);
        });
}

ReceiverReport Receiver::run() {
    if (config_.pipeline) {
        return run_pipeline(); // pins the caller itself, once the receiving thread exists
    }
    const ScopedPin pinned(config_.apply_cpu);
    return run_single();
}

bool Receiver::pass_done(bool any, std::int64_t now, RunClock& clock) {
    if (recovery_ && poll_recovery(now)) {
        any = true;
    }
    if (any) {
        if (!report_.started) {
            clock.first = now;
            clock.cpu_first = process_cpu_ns();
        }
        report_.started = true;
        clock.last = now;
        if (all_done()) {
            return true;
        }
    } else if (report_.started ? now - clock.last >= config_.idle_exit : now - clock.start >= config_.start_timeout) {
        return true;
    }
    // max_run: e.g. recovery that keeps returning packets that never fill the gap.
    return config_.max_run > 0 && now - clock.start >= config_.max_run;
}

std::vector<int> Receiver::socket_fds() const {
    std::vector<int> fds;
    fds.reserve(sockets_.size());
    for (const Socket& s : sockets_) {
        fds.push_back(s.fd.get());
    }
    return fds;
}

ReceiverReport Receiver::run_single() {
    SocketReader reader(socket_fds(), config_.read_call, config_.wait, config_.read_batch);
    const bool stamp = !config_.send_times.empty();
    RunClock clock{now_ns(), 0, 0, 0};
    const auto on = [this](std::uint32_t socket, std::span<const std::byte> bytes, std::int64_t received) {
        on_datagram(socket, bytes, received);
    };
    for (;;) {
        const bool any = reader.pass(stamp, kBlockTimeoutMs, on) > 0;
        if (pass_done(any, now_ns(), clock)) {
            break;
        }
    }
    report_.reads = reader.counters();
    return finish(clock);
}

ReceiverReport Receiver::run_pipeline() {
    SpscRing<Datagram> ring(config_.pipeline_ring);
    // Built here, used only by the receiving thread until join(); then its counters are read.
    SocketReader reader(socket_fds(), config_.read_call, config_.wait, config_.read_batch);
    std::atomic<bool> stop{false};
    std::size_t full = 0; // the receiving thread's counter: read only after join()
    std::thread rx([&] {
        Datagram d{};
        const auto push = [&](std::uint32_t socket, std::span<const std::byte> bytes, std::int64_t received) {
            d.received = received;
            d.socket = static_cast<std::uint16_t>(socket);
            d.length = static_cast<std::uint8_t>(bytes.size()); // the reader caps it at kMaxDatagram
            std::memcpy(d.bytes, bytes.data(), bytes.size());
            if (!ring.try_push(d)) {
                ++full; // wait for the consumer; the kernel buffer takes the burst
                while (!ring.try_push(d)) {
                    if (stop.load(std::memory_order_relaxed)) {
                        return; // the run is over: this datagram is not needed
                    }
                }
            }
        };
        while (!stop.load(std::memory_order_relaxed)) {
            reader.pass(true, kBlockTimeoutMs, push);
        }
    });
    // Whatever happens below, the receiving thread is stopped and joined.
    struct Joiner {
        std::atomic<bool>& stop;
        std::thread& thread;
        ~Joiner() {
            stop.store(true, std::memory_order_relaxed);
            if (thread.joinable()) {
                thread.join();
            }
        }
    } joiner{stop, rx};
    if (config_.rx_cpu >= 0) {
        pin(rx.native_handle(), config_.rx_cpu);
    }
    // Only now pin the caller: a thread inherits its creator's CPU set, so pinning the caller
    // before starting the receiving thread would put an unpinned receiving thread on the
    // applying thread's CPU, two busy-polling threads on one core.
    const ScopedPin pinned(config_.apply_cpu);
    if (cpu_set_t set; pthread_getaffinity_np(rx.native_handle(), sizeof set, &set) == 0) {
        report_.rx_cpus = CPU_COUNT(&set);
    }

    RunClock clock{now_ns(), 0, 0, 0};
    for (;;) {
        bool any = false;
        for (int k = 0; k < 256; ++k) { // a batch, then the bookkeeping
            const Datagram* d = ring.front();
            if (d == nullptr) {
                break;
            }
            any = true;
            on_datagram(d->socket, std::span<const std::byte>(d->bytes, d->length), d->received);
            ring.pop(); // the slot was read in place: free it only now
        }
        if (pass_done(any, now_ns(), clock)) {
            break;
        }
    }
    stop.store(true, std::memory_order_relaxed);
    rx.join(); // before reading its counters
    report_.reads = reader.counters();
    report_.ring_full = full;
    return finish(clock);
}

ReceiverReport Receiver::finish(const RunClock& clock) {
    report_.elapsed_ns = clock.last - clock.first;
    report_.cpu_ns = report_.started ? process_cpu_ns() - clock.cpu_first : 0;
    report_.decode_errors += report_.reads.oversize; // not MTBT packets
    report_.book = book_.counters();
    bool stuck = false;
    for (std::size_t s = 1; s < sequencers_.size(); ++s) {
        StreamReport& r = report_.streams[s];
        r.sequencer = sequencers_[s].counters();
        r.highest_known = sequencers_[s].highest_known();
        if (recovery_) {
            r.recovery = recovery_->counters(static_cast<std::int16_t>(s));
        }
        stuck = stuck || r.gap_open;
    }
    for (const Socket& socket : sockets_) {
        report_.kernel_drops[static_cast<int>(socket.line)] += kernel_drops(socket.fd.get());
    }
    report_.complete = report_.started && !stuck &&
                       (config_.expect_last_seq.empty() || all_done());
    return std::move(report_);
}

} // namespace nse::net
