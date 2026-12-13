#include "net/recovery_server.hpp"

#include "mtbt/codec.hpp"
#include "net/udp.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>

namespace nse::net {

const char* to_string(Refusal refusal) noexcept {
    switch (refusal) {
    case Refusal::BadRequest:
        return "bad request";
    case Refusal::BadStream:
        return "bad stream";
    case Refusal::BadRange:
        return "bad range";
    case Refusal::TooMany:
        return "too many messages";
    case Refusal::NotSentYet:
        return "not sent yet";
    case Refusal::TooSoon:
        return "too soon after the last request";
    case Refusal::NoSnapshot:
        return "no snapshot yet";
    case Refusal::kCount:
        break;
    }
    return "?";
}

struct RecoveryServer::Client {
    int fd = -1;
    std::uint32_t address = 0;
    std::int64_t connected_at = 0;
    std::byte request[mtbt::kRequestSize] = {};
    std::size_t request_bytes = 0;
    bool answered = false;
    std::vector<std::byte> out;
    std::size_t out_at = 0;
};

RecoveryServer::RecoveryServer(const FeedFile& feed, const std::string& interface, std::uint16_t port,
                               RecoveryLimits limits, mtbt::Nanos snapshot_interval)
    : feed_(feed), limits_(limits),
      index_(static_cast<std::size_t>(feed.streams()) + 1),
      published_(std::make_unique<std::atomic<std::int32_t>[]>(static_cast<std::size_t>(feed.streams()) + 1)) {
    for (std::size_t i = 0; i < feed.size(); ++i) {
        index_[static_cast<std::size_t>(feed.ref(i).stream)].push_back(static_cast<std::uint32_t>(i));
    }
    if (snapshot_interval > 0) {
        snapshots_.emplace(feed, snapshot_interval);
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (listen_fd_ < 0) {
        throw std::system_error(errno, std::generic_category(), "recovery server: socket");
    }
    const int on = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, interface.c_str(), &a.sin_addr) != 1) {
        ::close(listen_fd_);
        throw std::invalid_argument("recovery server: not an IPv4 address: " + interface);
    }
    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || ::listen(listen_fd_, 64) != 0) {
        const int e = errno;
        ::close(listen_fd_);
        throw std::system_error(e, std::generic_category(), "recovery server: bind/listen on port " + std::to_string(port));
    }
    socklen_t len = sizeof a;
    ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
}

RecoveryServer::~RecoveryServer() {
    stop();
    for (const auto& c : clients_) {
        ::close(c->fd);
    }
    ::close(listen_fd_);
}

void RecoveryServer::publish(std::int16_t stream, std::int32_t seq) noexcept {
    if (stream >= 1 && stream <= feed_.streams()) {
        published_[static_cast<std::size_t>(stream)].store(seq, std::memory_order_release);
    }
}

void RecoveryServer::publish_all() noexcept {
    for (std::int16_t s = 1; s <= feed_.streams(); ++s) {
        publish(s, feed_.last_seq(s));
    }
}

void RecoveryServer::start() {
    stop_.store(false);
    thread_ = std::thread([this] { run(); });
}

void RecoveryServer::stop() {
    stop_.store(true);
    if (thread_.joinable()) {
        thread_.join();
    }
}

RecoveryServerStats RecoveryServer::stats() const {
    const std::lock_guard<std::mutex> lock(stats_mutex_);
    return stats_;
}

void RecoveryServer::accept_clients(std::int64_t now) {
    for (;;) {
        sockaddr_in peer{};
        socklen_t len = sizeof peer;
        const int fd = ::accept4(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len, SOCK_NONBLOCK);
        if (fd < 0) {
            return; // EAGAIN: no more waiting
        }
        const std::uint32_t address = peer.sin_addr.s_addr;
        Peer& p = peers_[address];
        std::erase_if(p.recent_connects, [now](std::int64_t t) { return now - t >= 1'000'000'000; });
        if (p.connections >= limits_.max_connections ||
            static_cast<int>(p.recent_connects.size()) >= limits_.max_connects_per_second) {
            ::close(fd);
            const std::lock_guard<std::mutex> lock(stats_mutex_);
            ++stats_.refused_connections;
            continue;
        }
        ++p.connections;
        p.recent_connects.push_back(now);
        auto c = std::make_unique<Client>();
        c->fd = fd;
        c->address = address;
        c->connected_at = now;
        clients_.push_back(std::move(c));
        const std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.connections;
    }
}

void RecoveryServer::answer(Client& c, std::int64_t now) {
    c.answered = true;
    mtbt::Request r;
    const bool decoded = mtbt::decode_request(std::span<const std::byte>(c.request, mtbt::kRequestSize), r) ==
                         mtbt::DecodeError::Ok;
    Peer& peer = peers_[c.address];
    const std::int64_t since = now - peer.last_request;
    const bool first = peer.last_request == 0;
    peer.last_request = now; // every request counts toward the spacing rule

    const bool snapshot = decoded && r.type == mtbt::MsgType::SnapshotRequest && snapshots_.has_value();
    const Snapshot* snap = nullptr;
    std::optional<Refusal> refusal;
    if (!decoded || (r.type != mtbt::MsgType::RecoveryRequest && !snapshot)) {
        refusal = Refusal::BadRequest;
    } else if (r.stream_id < 1 || r.stream_id > feed_.streams()) {
        refusal = Refusal::BadStream;
    } else if (snapshot) {
        snap = snapshots_->latest(r.stream_id);
        if (!first && since < limits_.min_request_gap) {
            refusal = Refusal::TooSoon;
        } else if (snap == nullptr) {
            refusal = Refusal::NoSnapshot;
        }
    } else if (r.start_seq < 1 || r.end_seq < r.start_seq) {
        refusal = Refusal::BadRange;
    } else if (static_cast<std::int64_t>(r.end_seq) - r.start_seq + 1 > limits_.max_messages) {
        refusal = Refusal::TooMany;
    } else if (!first && since < limits_.min_request_gap) {
        refusal = Refusal::TooSoon;
    } else if (r.end_seq > published_[static_cast<std::size_t>(r.stream_id)].load(std::memory_order_acquire)) {
        refusal = Refusal::NotSentYet;
    }

    const std::int16_t stream = decoded ? r.stream_id : 0;
    const mtbt::MsgType kind = snapshot ? mtbt::MsgType::SnapshotResponse : mtbt::MsgType::RecoveryResponse;
    const auto response = mtbt::encode_response(stream, mtbt::ResponseMsg{kind, !refusal.has_value()});
    c.out.assign(response.begin(), response.end());
    std::size_t messages = 0;
    if (!refusal && snapshot) {
        c.out.insert(c.out.end(), snap->bytes.begin(), snap->bytes.end());
    } else if (!refusal) {
        const std::vector<std::uint32_t>& packets = index_[static_cast<std::size_t>(r.stream_id)];
        for (std::int32_t seq = r.start_seq; seq <= r.end_seq; ++seq) {
            const std::span<const std::byte> p = feed_.packet(packets[static_cast<std::size_t>(seq - 1)]);
            c.out.insert(c.out.end(), p.begin(), p.end());
        }
        messages = static_cast<std::size_t>(r.end_seq - r.start_seq + 1);
    }
    const std::lock_guard<std::mutex> lock(stats_mutex_);
    ++stats_.requests;
    if (refusal) {
        ++stats_.refusals[static_cast<int>(*refusal)];
    } else if (snapshot) {
        ++stats_.snapshots_served;
    } else {
        ++stats_.served;
        stats_.messages += messages;
    }
}

bool RecoveryServer::serve(Client& c, std::int64_t now) {
    if (!c.answered) {
        const ssize_t n = ::recv(c.fd, c.request + c.request_bytes, mtbt::kRequestSize - c.request_bytes, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            return false; // the client went away
        }
        if (n > 0) {
            c.request_bytes += static_cast<std::size_t>(n);
        }
        if (c.request_bytes == mtbt::kRequestSize) {
            answer(c, now_ns()); // the time it was read, not the start of this pass: two
                                 // requests read in one pass must not look simultaneous
        } else if (now - c.connected_at >= limits_.request_deadline) {
            const std::lock_guard<std::mutex> lock(stats_mutex_);
            ++stats_.deadline_closed;
            return false; // spec: no request within 1 s, disconnect without answering
        }
    }
    while (c.answered && c.out_at < c.out.size()) {
        const ssize_t n = ::send(c.fd, c.out.data() + c.out_at, c.out.size() - c.out_at, MSG_NOSIGNAL);
        if (n < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK; // full: try again later; else gone
        }
        c.out_at += static_cast<std::size_t>(n);
    }
    return !c.answered; // answered and all sent: done, close (one request per connection)
}

void RecoveryServer::run() {
    std::vector<pollfd> fds;
    while (!stop_.load(std::memory_order_relaxed)) {
        if (snapshots_) { // follow the lines: never a snapshot of something not yet sent
            for (std::int16_t s = 1; s <= feed_.streams(); ++s) {
                snapshots_->advance(s, published_[static_cast<std::size_t>(s)].load(std::memory_order_acquire));
            }
            const std::lock_guard<std::mutex> lock(stats_mutex_);
            stats_.snapshots_taken = snapshots_->taken();
        }
        fds.clear();
        fds.push_back({listen_fd_, POLLIN, 0});
        for (const auto& c : clients_) {
            fds.push_back({c->fd, static_cast<short>(c->answered ? POLLOUT : POLLIN), 0});
        }
        ::poll(fds.data(), fds.size(), 5);
        const std::int64_t now = now_ns();
        // Every client is looked at on every pass, not only those poll() flagged, so the
        // request deadline is enforced even for a client that sends nothing.
        for (std::size_t i = 0; i < clients_.size();) {
            Client& c = *clients_[i];
            if (serve(c, now)) {
                ++i;
                continue;
            }
            ::close(c.fd);
            --peers_[c.address].connections;
            clients_[i] = std::move(clients_.back());
            clients_.pop_back();
        }
        if ((fds[0].revents & POLLIN) != 0) {
            accept_clients(now);
        }
    }
}

} // namespace nse::net
