#include "net/socket_reader.hpp"

#include <cerrno>
#include <stdexcept>
#include <system_error>

namespace nse::net {

const char* to_string(ReadCall call) noexcept {
    return call == ReadCall::Recv ? "recv" : "recvmmsg";
}

const char* to_string(WaitMode wait) noexcept {
    return wait == WaitMode::BusyPoll ? "busy-poll" : "block";
}

SocketReader::SocketReader(std::span<const int> fds, ReadCall call, WaitMode wait, std::size_t batch)
    : fds_(fds.begin(), fds.end()), call_(call), wait_(wait) {
    if (batch < 1 || batch > 1024) {
        throw std::invalid_argument("socket reader: the recvmmsg batch must be 1-1024");
    }
    ready_.reserve(fds_.size());
    if (wait_ == WaitMode::BusyPoll) {
        for (std::uint32_t i = 0; i < fds_.size(); ++i) {
            ready_.push_back(i); // every socket, every pass
        }
    } else {
        epoll_ = Fd(::epoll_create1(EPOLL_CLOEXEC));
        if (!epoll_) {
            throw std::system_error(errno, std::generic_category(), "epoll_create1");
        }
        for (std::uint32_t i = 0; i < fds_.size(); ++i) {
            epoll_event e{};
            e.events = EPOLLIN; // level-triggered: a socket not fully drained is reported again
            e.data.u32 = i;
            if (::epoll_ctl(epoll_.get(), EPOLL_CTL_ADD, fds_[i], &e) != 0) {
                throw std::system_error(errno, std::generic_category(), "epoll_ctl");
            }
        }
        events_.resize(fds_.size() > 0 ? fds_.size() : 1);
    }
    const std::size_t slots = call_ == ReadCall::Recv ? 1 : batch;
    buffers_.resize(slots);
    if (call_ == ReadCall::Recvmmsg) {
        iovecs_.resize(slots);
        headers_.resize(slots);
        for (std::size_t k = 0; k < slots; ++k) {
            iovecs_[k] = iovec{buffers_[k].data(), buffers_[k].size()};
            headers_[k] = mmsghdr{};
            headers_[k].msg_hdr.msg_iov = &iovecs_[k];
            headers_[k].msg_hdr.msg_iovlen = 1;
        }
    }
}

bool SocketReader::select(int timeout_ms) {
    if (wait_ == WaitMode::BusyPoll) {
        return !ready_.empty();
    }
    ready_.clear();
    ++counters_.waits;
    const int n = ::epoll_wait(epoll_.get(), events_.data(), static_cast<int>(events_.size()), timeout_ms);
    if (n < 0) {
        counters_.errors += errno == EINTR ? 0 : 1;
        ++counters_.timeouts;
        return false;
    }
    if (n == 0) {
        ++counters_.timeouts;
        return false;
    }
    for (int k = 0; k < n; ++k) {
        ready_.push_back(events_[static_cast<std::size_t>(k)].data.u32);
    }
    return true;
}

} // namespace nse::net
