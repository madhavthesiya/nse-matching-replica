#pragma once

// UDP multicast and TCP sockets for the Stage 4 feed (Linux). Thin wrappers over the POSIX
// calls: each failure throws std::system_error naming the call, so a setup problem says
// exactly what went wrong.
//
// Addressing: stream s of line A is group 239.10.1.s, port 31000 + s; line B is 239.10.2.s,
// port 32000 + s. Everything travels over the loopback interface (127.0.0.1).

#include <cstdint>
#include <netinet/in.h>
#include <span>
#include <string>

namespace nse::net {

// An owned file descriptor.
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    ~Fd();
    Fd(Fd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    Fd& operator=(Fd&& other) noexcept;
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_ = -1;
};

enum class Line : std::uint8_t { A = 0, B = 1 };

struct FeedAddresses {
    std::string interface = "127.0.0.1";
    std::uint32_t group_a = 0xEF0A0100; // 239.10.1.0: stream s is 239.10.1.s
    std::uint32_t group_b = 0xEF0A0200; // 239.10.2.0
    std::uint16_t port_a = 31000;       // stream s: port_a + s
    std::uint16_t port_b = 32000;

    sockaddr_in endpoint(Line line, std::int16_t stream) const;
};

std::string to_string(const sockaddr_in& address);

// A socket that sends multicast out of `interface`, looped back to this host.
Fd open_multicast_sender(const std::string& interface);

struct ReceiverSocketInfo {
    int rcvbuf_requested = 0;
    int rcvbuf_granted = 0; // what the kernel gave (capped by net.core.rmem_max, then doubled)
};

// A non-blocking socket joined to one multicast group. It binds to the group's address, not
// INADDR_ANY, so it receives only that group even when two feeds share a port (spec 11.6).
Fd open_multicast_receiver(const sockaddr_in& group, const std::string& interface, int rcvbuf,
                           ReceiverSocketInfo* info = nullptr);

// Datagrams the kernel dropped on this socket because its receive buffer was full, from
// /proc/net/udp (matched by the socket's inode). 0 if it cannot be found.
std::uint64_t kernel_drops(int fd);

// The CLOCK_MONOTONIC time in nanoseconds: the same clock in every process on this host.
std::int64_t now_ns() noexcept;

} // namespace nse::net
