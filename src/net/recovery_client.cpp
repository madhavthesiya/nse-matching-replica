#include "net/recovery_client.hpp"

#include "net/udp.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <variant>

namespace nse::net {

RecoveryClient::RecoveryClient(std::string interface, std::uint16_t port, std::int16_t streams, RecoveryPolicy policy)
    : interface_(std::move(interface)), port_(port), policy_(policy),
      slots_(static_cast<std::size_t>(streams) + 1) {
    if (policy_.max_messages < 1 || policy_.gap_timeout < 0 || policy_.min_request_gap < 0) {
        throw std::invalid_argument("recovery: bad policy");
    }
    for (std::size_t s = 0; s < slots_.size(); ++s) {
        slots_[s].stream = static_cast<std::int16_t>(s);
        slots_[s].in.reserve(1 << 16);
    }
}

RecoveryClient::~RecoveryClient() {
    for (Slot& s : slots_) {
        if (s.fd >= 0) {
            ::close(s.fd);
        }
    }
}

bool RecoveryClient::may_request(std::int16_t stream, std::int64_t now) const noexcept {
    return slots_[static_cast<std::size_t>(stream)].fd < 0 &&
           (!requested_before_ || now - last_request_ >= policy_.min_request_gap);
}

bool RecoveryClient::may_snapshot(std::int16_t stream, std::int64_t now) const noexcept {
    return may_request(stream, now) && now >= slots_[static_cast<std::size_t>(stream)].snapshot_backoff_until;
}

void RecoveryClient::request(std::int16_t stream, std::int32_t first, std::int32_t last, std::int64_t now) {
    Slot& slot = slots_[static_cast<std::size_t>(stream)];
    const std::int64_t cap = static_cast<std::int64_t>(first) + policy_.max_messages - 1;
    last = static_cast<std::int32_t>(std::min<std::int64_t>(last, cap));
    ++slot.counters.requests;
    slot.snapshot = false;
    start(slot, mtbt::Request{mtbt::MsgType::RecoveryRequest, stream, first, last}, now);
}

void RecoveryClient::request_snapshot(std::int16_t stream, std::int64_t now) {
    Slot& slot = slots_[static_cast<std::size_t>(stream)];
    ++slot.counters.snapshots;
    slot.snapshot = true;
    start(slot, mtbt::Request{mtbt::MsgType::SnapshotRequest, stream, 0, 0}, now);
}

void RecoveryClient::start(Slot& slot, const mtbt::Request& request, std::int64_t now) {
    last_request_ = now;
    requested_before_ = true;
    slot.started = now;
    slot.request_sent = 0;
    slot.response_seen = false;
    slot.eof = false;
    slot.in.clear();
    slot.in_at = 0;
    const auto bytes = mtbt::encode_request(request);
    std::copy(bytes.begin(), bytes.end(), slot.request);
    connect_slot(slot);
}

void RecoveryClient::connect_slot(Slot& slot) {
    slot.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (slot.fd < 0) {
        ++slot.counters.failed;
        return;
    }
    const int on = 1;
    ::setsockopt(slot.fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on); // the request is one small write
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port_);
    inet_pton(AF_INET, interface_.c_str(), &a.sin_addr);
    if (::connect(slot.fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 && errno != EINPROGRESS) {
        close(slot, true);
    }
}

bool RecoveryClient::progress(Slot& slot, std::int64_t now) {
    if (now - slot.started >= policy_.response_timeout) {
        close(slot, true);
        return true;
    }
    bool any = false;
    while (slot.request_sent < mtbt::kRequestSize) {
        const ssize_t n = ::send(slot.fd, slot.request + slot.request_sent, mtbt::kRequestSize - slot.request_sent,
                                 MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOTCONN || errno == EINPROGRESS) {
                return any; // still connecting
            }
            close(slot, true); // refused or reset
            return true;
        }
        slot.request_sent += static_cast<std::size_t>(n);
        any = true;
        if (slot.request_sent == mtbt::kRequestSize) {
            last_request_ = std::max(last_request_, now_ns()); // spacing counts from here
        }
    }
    if (slot.in_at > 0) { // drop what was already handed out
        slot.in.erase(slot.in.begin(), slot.in.begin() + static_cast<std::ptrdiff_t>(slot.in_at));
        slot.in_at = 0;
    }
    std::byte buffer[1 << 14];
    for (;;) {
        const ssize_t n = ::recv(slot.fd, buffer, sizeof buffer, MSG_DONTWAIT);
        if (n > 0) {
            slot.in.insert(slot.in.end(), buffer, buffer + n);
            any = true;
            continue;
        }
        if (n == 0) {
            slot.eof = true; // the server closes after the last message
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            slot.eof = true;
        }
        break;
    }
    return any;
}

bool RecoveryClient::take_response(Slot& slot, std::span<const std::byte> packet) {
    mtbt::Packet p;
    const auto* r = mtbt::decode_packet(packet, p) == mtbt::DecodeError::Ok ? std::get_if<mtbt::ResponseMsg>(&p.body)
                                                                            : nullptr;
    const mtbt::MsgType want = slot.snapshot ? mtbt::MsgType::SnapshotResponse : mtbt::MsgType::RecoveryResponse;
    if (r == nullptr || r->type != want) {
        ++slot.counters.bad_packets;
        close(slot, true);
        return false;
    }
    if (!r->success) {
        ++slot.counters.refused;
        if (slot.snapshot) {
            slot.snapshot_backoff_until = slot.started + policy_.snapshot_backoff;
        }
        close(slot, false);
        return false;
    }
    slot.response_seen = true;
    return true;
}

bool RecoveryClient::accept(Slot& slot, std::span<const std::byte> packet) {
    mtbt::Packet p;
    if (mtbt::decode_packet(packet, p) != mtbt::DecodeError::Ok || p.header.stream_id != slot.stream ||
        p.header.seq < 1) {
        ++slot.counters.bad_packets;
        return false;
    }
    ++slot.counters.packets;
    return true;
}

void RecoveryClient::finish_if_done(Slot& slot) {
    if (slot.fd >= 0 && slot.eof) {
        // A clean end: the response came and every byte formed whole packets.
        close(slot, !slot.response_seen || slot.in_at != slot.in.size());
    }
}

void RecoveryClient::close(Slot& slot, bool failed) {
    if (slot.fd >= 0) {
        ::close(slot.fd);
    }
    slot.fd = -1;
    slot.in.clear();
    slot.in_at = 0;
    slot.eof = false;
    if (failed) {
        ++slot.counters.failed;
        if (slot.snapshot) {
            slot.snapshot_backoff_until = slot.started + policy_.snapshot_backoff;
        }
    }
}

} // namespace nse::net
