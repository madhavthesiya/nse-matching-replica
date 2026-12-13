#include "net/sender.hpp"

#include "mtbt/codec.hpp"
#include "net/send_times.hpp"

#include <algorithm>
#include <limits>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <time.h>

namespace nse::net {

namespace {

void sleep_ns(std::int64_t ns) {
    timespec ts{};
    ts.tv_sec = static_cast<time_t>(ns / 1'000'000'000);
    ts.tv_nsec = static_cast<long>(ns % 1'000'000'000);
    ::nanosleep(&ts, nullptr);
}

class LineSender {
public:
    LineSender(Line line, const FeedFile& feed, const SenderConfig& config, SenderStats& stats)
        : line_(line), feed_(feed), stats_(stats), line_stats_(stats.line[static_cast<int>(line)]),
          fd_(open_multicast_sender(config.addresses.interface)),
          faults_(line == Line::A ? config.faults_a : config.faults_b),
          last_seq_(static_cast<std::size_t>(feed.streams()) + 1, 0) {
        for (std::int16_t s = 0; s <= feed.streams(); ++s) {
            endpoints_.push_back(config.addresses.endpoint(line, s));
        }
        pending_.reserve(64);
    }

    // The packet's turn on this line: apply the line's fault, then send.
    void take(std::size_t index) {
        const PacketRef& r = feed_.ref(index);
        last_seq_[static_cast<std::size_t>(r.stream)] = r.seq;
        const Fault fault = faults_.config().any() ? faults_.next() : Fault::None;
        if (fault != Fault::None) {
            stats_.faults.push_back({line_, r.stream, r.seq, fault});
        }
        switch (fault) {
        case Fault::Drop:
            ++line_stats_.dropped;
            return;
        case Fault::BurstDrop:
            ++line_stats_.burst_dropped;
            return;
        case Fault::Reorder:
            ++line_stats_.reordered;
            pending_.push_back({index, faults_.config().reorder_depth});
            return;
        case Fault::Duplicate:
            ++line_stats_.duplicated;
            send(index);
            send_and_release(index);
            return;
        case Fault::None:
            send_and_release(index);
            return;
        }
    }

    // Sends anything still held back for reordering.
    void flush() {
        for (const Pending& p : pending_) {
            send(p.index);
        }
        pending_.clear();
    }

    void heartbeat(std::int16_t stream) {
        const auto bytes = mtbt::encode_heartbeat(stream, mtbt::HeartbeatMsg{last_seq_[static_cast<std::size_t>(stream)]});
        send_bytes(stream, bytes.data(), bytes.size());
        ++line_stats_.heartbeats;
    }

private:
    struct Pending {
        std::size_t index;
        int left; // packets still to overtake it
    };

    void send(std::size_t index) {
        const PacketRef& r = feed_.ref(index);
        if (send_bytes(r.stream, feed_.packet(index).data(), r.length)) {
            ++line_stats_.sent;
        } else {
            ++line_stats_.send_errors;
        }
    }

    void send_and_release(std::size_t index) {
        send(index);
        if (pending_.empty()) {
            return;
        }
        for (Pending& p : pending_) {
            --p.left;
        }
        // Release, in the order they were held, the ones that have been overtaken enough.
        std::size_t kept = 0;
        for (const Pending& p : pending_) {
            if (p.left <= 0) {
                send(p.index);
            } else {
                pending_[kept++] = p;
            }
        }
        pending_.resize(kept);
    }

    bool send_bytes(std::int16_t stream, const std::byte* data, std::size_t length) {
        const sockaddr_in& to = endpoints_[static_cast<std::size_t>(stream)];
        return ::sendto(fd_.get(), data, length, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to) ==
               static_cast<ssize_t>(length);
    }

    Line line_;
    const FeedFile& feed_;
    SenderStats& stats_;
    LineStats& line_stats_;
    Fd fd_;
    FaultInjector faults_;
    std::vector<sockaddr_in> endpoints_;
    std::vector<std::int32_t> last_seq_; // the last seq this line has taken, per stream
    std::vector<Pending> pending_;
};

} // namespace

SenderStats run_sender(const FeedFile& feed, const SenderConfig& config) {
    SenderStats stats;
    stats.packets = feed.size();
    stats.faults.reserve(1024);
    if (config.line_b_delay < 0) {
        throw std::invalid_argument("sender: the line B delay must be >= 0");
    }
    const std::vector<std::int64_t> due = schedule(feed.times(), config.pace);

    SendTimes send_times;
    if (!config.send_times.empty()) {
        std::vector<std::int32_t> last(static_cast<std::size_t>(feed.streams()) + 1, 0);
        for (std::int16_t s = 1; s <= feed.streams(); ++s) {
            last[static_cast<std::size_t>(s)] = feed.last_seq(s);
        }
        send_times = SendTimes::create(config.send_times, last);
    }

    LineSender a(Line::A, feed, config, stats);
    LineSender b(Line::B, feed, config, stats);
    const std::size_t streams = static_cast<std::size_t>(feed.streams());
    std::vector<std::int64_t> last_activity(streams + 1, 0); // data or heartbeat, either line

    const std::int64_t start = now_ns();
    const auto heartbeats_due = [&](std::int64_t now) {
        for (std::size_t s = 1; s <= streams; ++s) {
            if (now - last_activity[s] >= config.heartbeat_idle) {
                a.heartbeat(static_cast<std::int16_t>(s));
                b.heartbeat(static_cast<std::int16_t>(s));
                last_activity[s] = now;
            }
        }
    };
    std::fill(last_activity.begin(), last_activity.end(), start);

    // Line B sends each packet `line_b_delay` after line A actually sent it (not after it was
    // due: at full speed everything is due at once, and B must still trail A by the delay).
    constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::max();
    const std::size_t n = feed.size();
    std::vector<std::int64_t> sent_a(n, 0);
    std::size_t ia = 0; // next packet for line A
    std::size_t ib = 0; // next packet for line B (always behind ia)
    std::int64_t last_send = start;
    std::int64_t last_a = start;
    while (ia < n || ib < n) {
        // A packet cannot be due before line A's previous send: when A is behind schedule
        // (always, at full speed), this lets B's due copies interleave instead of waiting
        // for A to finish the whole feed.
        const std::int64_t ta = ia < n ? std::max(start + due[ia], last_a) : kNever;
        const std::int64_t tb = ib < ia ? sent_a[ib] + config.line_b_delay : kNever;
        const bool line_a = ta <= tb;
        const std::int64_t target = line_a ? ta : tb;
        std::int64_t now = now_ns();
        while (now < target) {
            heartbeats_due(now);
            const std::int64_t wait = target - now;
            if (wait > 2'000'000) {
                sleep_ns(std::min<std::int64_t>(wait - 1'000'000, config.heartbeat_idle));
            }
            now = now_ns();
        }
        const std::size_t index = line_a ? ia++ : ib++;
        const PacketRef& r = feed.ref(index);
        if (line_a) {
            sent_a[index] = now;
            last_a = now;
            const std::int64_t late = now - (start + due[index]); // against the schedule itself
            stats.max_late_ns = std::max(stats.max_late_ns, late);
            stats.total_late_ns += late;
            send_times.set(r.stream, r.seq, now);
            a.take(index);
            if (config.recovery != nullptr) {
                config.recovery->publish(r.stream, r.seq);
            }
        } else {
            b.take(index);
        }
        last_activity[static_cast<std::size_t>(r.stream)] = now;
        last_send = now;
    }
    a.flush();
    b.flush();
    stats.elapsed_ns = last_send - start;

    for (int round = 0; round < config.linger_heartbeats; ++round) {
        for (std::size_t s = 1; s <= streams; ++s) {
            a.heartbeat(static_cast<std::int16_t>(s));
            b.heartbeat(static_cast<std::int16_t>(s));
        }
        if (round + 1 < config.linger_heartbeats) {
            sleep_ns(config.linger_interval);
        }
    }
    return stats;
}

} // namespace nse::net
