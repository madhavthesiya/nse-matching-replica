#include "net/send_times.hpp"

#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace nse::net {

namespace {

constexpr std::int64_t kMagic = 0x53454E4454494D45; // "SENDTIME"

struct Mapping {
    std::int64_t* base;
    std::size_t bytes;
};

Mapping map_file(const std::string& path, bool create, std::size_t bytes) {
    const int fd = create ? ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644) : ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(), "open " + path);
    }
    if (create) {
        if (::ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            const int e = errno;
            ::close(fd);
            throw std::system_error(e, std::generic_category(), "ftruncate " + path);
        }
    } else {
        struct stat st {};
        ::fstat(fd, &st);
        bytes = static_cast<std::size_t>(st.st_size);
    }
    void* p = bytes > 0 ? ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    const int e = errno;
    ::close(fd);
    if (p == MAP_FAILED) {
        throw std::system_error(e, std::generic_category(), "mmap " + path);
    }
    return {static_cast<std::int64_t*>(p), bytes};
}

} // namespace

SendTimes SendTimes::create(const std::string& path, std::span<const std::int32_t> last_seq) {
    if (last_seq.empty()) {
        throw std::invalid_argument("SendTimes: no streams");
    }
    const auto streams = static_cast<std::int64_t>(last_seq.size()) - 1;
    std::int64_t slots = 0;
    for (std::size_t s = 1; s < last_seq.size(); ++s) {
        slots += last_seq[s];
    }
    const std::size_t words = 2 + 2 * static_cast<std::size_t>(streams + 1) + static_cast<std::size_t>(slots);
    // Built under a temporary name, then renamed over `path`: a receiver that still has an
    // older table mapped keeps reading that one (truncating it in place would fault it).
    const std::string temp = path + ".tmp" + std::to_string(::getpid());
    const Mapping m = map_file(temp, true, words * sizeof(std::int64_t));
    SendTimes t;
    t.base_ = m.base;
    t.bytes_ = m.bytes;
    t.streams_ = streams;
    // ftruncate zero-fills: every time starts as 0, "not sent yet".
    std::int64_t* header = m.base;
    header[1] = streams;
    std::int64_t next = 2 + 2 * (streams + 1);
    for (std::int64_t s = 0; s <= streams; ++s) {
        header[2 + s] = next;
        header[2 + streams + 1 + s] = s == 0 ? 0 : last_seq[static_cast<std::size_t>(s)];
        next += header[2 + streams + 1 + s];
    }
    std::atomic_ref<std::int64_t>(header[0]).store(kMagic, std::memory_order_release);
    if (::rename(temp.c_str(), path.c_str()) != 0) {
        throw std::system_error(errno, std::generic_category(), "rename " + temp);
    }
    return t;
}

SendTimes SendTimes::open(const std::string& path) {
    const Mapping m = map_file(path, false, 0);
    SendTimes t;
    t.base_ = m.base;
    t.bytes_ = m.bytes;
    if (m.bytes < 2 * sizeof(std::int64_t) ||
        std::atomic_ref<std::int64_t>(m.base[0]).load(std::memory_order_acquire) != kMagic) {
        throw std::runtime_error("SendTimes: " + path + " is not a send-time table");
    }
    t.streams_ = m.base[1];
    const std::size_t header_words = 2 + 2 * static_cast<std::size_t>(t.streams_ + 1);
    if (t.streams_ < 1 || m.bytes < header_words * sizeof(std::int64_t)) {
        throw std::runtime_error("SendTimes: " + path + " has a bad header");
    }
    return t;
}

SendTimes::SendTimes(SendTimes&& other) noexcept
    : base_(other.base_), bytes_(other.bytes_), streams_(other.streams_) {
    other.base_ = nullptr;
}

SendTimes& SendTimes::operator=(SendTimes&& other) noexcept {
    if (this != &other) {
        if (base_ != nullptr) {
            ::munmap(base_, bytes_);
        }
        base_ = other.base_;
        bytes_ = other.bytes_;
        streams_ = other.streams_;
        other.base_ = nullptr;
    }
    return *this;
}

SendTimes::~SendTimes() {
    if (base_ != nullptr) {
        ::munmap(base_, bytes_);
    }
}

std::int64_t* SendTimes::slot(std::int16_t stream, std::int32_t seq) const noexcept {
    if (base_ == nullptr || stream < 1 || stream > streams_ || seq < 1) {
        return nullptr;
    }
    const std::int64_t count = base_[2 + streams_ + 1 + stream];
    if (seq > count) {
        return nullptr;
    }
    const std::int64_t word = base_[2 + stream] + seq - 1;
    if (static_cast<std::size_t>(word + 1) * sizeof(std::int64_t) > bytes_) {
        return nullptr;
    }
    return base_ + word;
}

void SendTimes::set(std::int16_t stream, std::int32_t seq, std::int64_t ns) noexcept {
    if (std::int64_t* p = slot(stream, seq)) {
        std::atomic_ref<std::int64_t>(*p).store(ns, std::memory_order_release);
    }
}

std::int64_t SendTimes::get(std::int16_t stream, std::int32_t seq) const noexcept {
    if (std::int64_t* p = slot(stream, seq)) {
        return std::atomic_ref<std::int64_t>(*p).load(std::memory_order_acquire);
    }
    return 0;
}

} // namespace nse::net
