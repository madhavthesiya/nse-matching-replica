#pragma once

// How the receiver takes datagrams off its sockets (Stage 4, PR 4.8). Two choices, each
// measured by scripts/latency_run.sh:
//
//   ReadCall::Recv       one recv() per datagram, plus one that finds the socket empty
//   ReadCall::Recvmmsg   recvmmsg(): up to `batch` datagrams per system call
//
//   WaitMode::BusyPoll   never sleep: every pass tries every socket
//   WaitMode::Block      sleep in epoll_wait until a socket is readable (or a timeout passes,
//                        so the caller still gets control back), then read only the
//                        sockets that are readable
//
// A datagram longer than kMaxDatagram is not an MTBT packet: it is counted and skipped.
// The sockets must be non-blocking (net/udp.hpp opens them so). Not thread-safe: one thread
// owns a reader.

#include "net/udp.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <vector>

namespace nse::net {

enum class ReadCall : std::uint8_t { Recv, Recvmmsg };
enum class WaitMode : std::uint8_t { BusyPoll, Block };

const char* to_string(ReadCall call) noexcept;
const char* to_string(WaitMode wait) noexcept;

inline constexpr std::size_t kMaxDatagram = 48; // MTBT's largest packet is 45 bytes

struct ReadCounters {
    std::size_t calls = 0;     // recv / recvmmsg system calls
    std::size_t empty = 0;     // ...that found nothing (EAGAIN)
    std::size_t datagrams = 0; // taken off the sockets, oversize ones included
    std::size_t oversize = 0;  // longer than kMaxDatagram: skipped
    std::size_t waits = 0;     // epoll_wait calls (Block)
    std::size_t timeouts = 0;  // ...that returned with nothing readable
    std::size_t errors = 0;    // epoll_wait failures other than EINTR (treated as a timeout)
};

class SocketReader {
public:
    // fds: the sockets, in the order the callback numbers them. batch: datagrams per
    // recvmmsg call (Recvmmsg only), at least 1.
    SocketReader(std::span<const int> fds, ReadCall call, WaitMode wait, std::size_t batch = 32);
    SocketReader(const SocketReader&) = delete;
    SocketReader& operator=(const SocketReader&) = delete;

    // One pass. BusyPoll: reads every socket until it is empty. Block: waits up to
    // timeout_ms for a socket to become readable, then reads those until empty.
    // Calls on(socket index, bytes, received) for each datagram, where received is now_ns()
    // just after the system call that returned it (one time for a whole recvmmsg batch), or
    // 0 when !stamp. Returns the number of datagrams passed to `on`.
    template <class OnDatagram>
    std::size_t pass(bool stamp, int timeout_ms, OnDatagram&& on);

    const ReadCounters& counters() const noexcept { return counters_; }
    ReadCall call() const noexcept { return call_; }
    WaitMode wait_mode() const noexcept { return wait_; }

private:
    using Buffer = std::array<std::byte, kMaxDatagram>;

    // Fills ready_ with the sockets to read this pass; false if none.
    bool select(int timeout_ms);
    template <class OnDatagram>
    std::size_t drain(std::uint32_t socket, bool stamp, OnDatagram& on);

    std::vector<int> fds_;
    ReadCall call_;
    WaitMode wait_;
    Fd epoll_;
    std::vector<epoll_event> events_;
    std::vector<std::uint32_t> ready_;
    std::vector<Buffer> buffers_; // one per recvmmsg slot (one for recv)
    std::vector<iovec> iovecs_;
    std::vector<mmsghdr> headers_;
    ReadCounters counters_;
};

template <class OnDatagram>
std::size_t SocketReader::pass(bool stamp, int timeout_ms, OnDatagram&& on) {
    if (!select(timeout_ms)) {
        return 0;
    }
    std::size_t n = 0;
    for (const std::uint32_t socket : ready_) {
        n += drain(socket, stamp, on);
    }
    return n;
}

template <class OnDatagram>
std::size_t SocketReader::drain(std::uint32_t socket, bool stamp, OnDatagram& on) {
    const int fd = fds_[socket];
    std::size_t n = 0;
    if (call_ == ReadCall::Recv) {
        Buffer& buffer = buffers_[0];
        for (;;) {
            ++counters_.calls;
            // MSG_TRUNC: the datagram's real length, even if it does not fit.
            const ssize_t got = ::recv(fd, buffer.data(), buffer.size(), MSG_DONTWAIT | MSG_TRUNC);
            if (got < 0) {
                ++counters_.empty; // EAGAIN: nothing more on this socket for now
                return n;
            }
            // A zero-length datagram is still a datagram: the caller's decoder rejects it.
            const std::int64_t received = stamp ? now_ns() : 0;
            ++counters_.datagrams;
            if (static_cast<std::size_t>(got) > buffer.size()) {
                ++counters_.oversize;
                continue;
            }
            ++n;
            on(socket, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(got)), received);
        }
    }
    for (;;) {
        ++counters_.calls; // the kernel sets msg_len and msg_flags of each message it returns
        const int got = ::recvmmsg(fd, headers_.data(), static_cast<unsigned>(headers_.size()), MSG_DONTWAIT, nullptr);
        if (got <= 0) {
            ++counters_.empty;
            return n;
        }
        const std::int64_t received = stamp ? now_ns() : 0;
        for (int k = 0; k < got; ++k) {
            const mmsghdr& h = headers_[static_cast<std::size_t>(k)];
            ++counters_.datagrams;
            if ((h.msg_hdr.msg_flags & MSG_TRUNC) != 0) {
                ++counters_.oversize;
                continue;
            }
            ++n;
            on(socket, std::span<const std::byte>(buffers_[static_cast<std::size_t>(k)].data(), h.msg_len), received);
        }
        if (static_cast<std::size_t>(got) < headers_.size()) {
            return n; // the socket had fewer than a batch: it is empty now, no need to ask again
        }
    }
}

} // namespace nse::net
