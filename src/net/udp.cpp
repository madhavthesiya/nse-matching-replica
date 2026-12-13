#include "net/udp.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#include <time.h>
#include <unistd.h>

namespace nse::net {

namespace {

[[noreturn]] void fail(const std::string& what) {
    throw std::system_error(errno, std::generic_category(), what);
}

in_addr parse_ipv4(const std::string& text) {
    in_addr a{};
    if (inet_pton(AF_INET, text.c_str(), &a) != 1) {
        throw std::invalid_argument("not an IPv4 address: " + text);
    }
    return a;
}

template <class T>
void set_option(int fd, int level, int name, const T& value, const char* what) {
    if (setsockopt(fd, level, name, &value, sizeof value) != 0) {
        fail(std::string("setsockopt ") + what);
    }
}

} // namespace

Fd::~Fd() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

Fd& Fd::operator=(Fd&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

sockaddr_in FeedAddresses::endpoint(Line line, std::int16_t stream) const {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    const std::uint32_t base = line == Line::A ? group_a : group_b;
    const std::uint16_t port = line == Line::A ? port_a : port_b;
    a.sin_addr.s_addr = htonl(base + static_cast<std::uint32_t>(stream));
    a.sin_port = htons(static_cast<std::uint16_t>(port + stream));
    return a;
}

std::string to_string(const sockaddr_in& address) {
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &address.sin_addr, text, sizeof text);
    return std::string(text) + ":" + std::to_string(ntohs(address.sin_port));
}

Fd open_multicast_sender(const std::string& interface) {
    Fd fd(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!fd) {
        fail("socket");
    }
    const in_addr iface = parse_ipv4(interface);
    set_option(fd.get(), IPPROTO_IP, IP_MULTICAST_IF, iface, "IP_MULTICAST_IF");
    set_option(fd.get(), IPPROTO_IP, IP_MULTICAST_LOOP, static_cast<unsigned char>(1), "IP_MULTICAST_LOOP");
    set_option(fd.get(), IPPROTO_IP, IP_MULTICAST_TTL, static_cast<unsigned char>(0), "IP_MULTICAST_TTL"); // this host only
    return fd;
}

Fd open_multicast_receiver(const sockaddr_in& group, const std::string& interface, int rcvbuf,
                           ReceiverSocketInfo* info) {
    Fd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, IPPROTO_UDP));
    if (!fd) {
        fail("socket");
    }
    set_option(fd.get(), SOL_SOCKET, SO_REUSEADDR, 1, "SO_REUSEADDR");
    // Set before bind: the buffer must be ready when the first burst arrives (spec 11.5).
    set_option(fd.get(), SOL_SOCKET, SO_RCVBUF, rcvbuf, "SO_RCVBUF");
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&group), sizeof group) != 0) {
        fail("bind " + to_string(group));
    }
    ip_mreq join{};
    join.imr_multiaddr = group.sin_addr;
    join.imr_interface = parse_ipv4(interface);
    set_option(fd.get(), IPPROTO_IP, IP_ADD_MEMBERSHIP, join, "IP_ADD_MEMBERSHIP");
    if (info != nullptr) {
        int granted = 0;
        socklen_t len = sizeof granted;
        getsockopt(fd.get(), SOL_SOCKET, SO_RCVBUF, &granted, &len);
        info->rcvbuf_requested = rcvbuf;
        info->rcvbuf_granted = granted;
    }
    return fd;
}

std::uint64_t kernel_drops(int fd) {
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        return 0;
    }
    std::ifstream udp("/proc/net/udp");
    std::string line;
    std::getline(udp, line); // header
    while (std::getline(udp, line)) {
        // sl local rem st tx:rx tr:tm retr uid timeout inode ref pointer drops
        std::istringstream fields(line);
        std::string f[13];
        for (std::string& x : f) {
            fields >> x;
        }
        if (f[9] == std::to_string(st.st_ino)) {
            return std::stoull(f[12]);
        }
    }
    return 0;
}

std::int64_t now_ns() noexcept {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

} // namespace nse::net
