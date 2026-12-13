#pragma once

// A feed file (feed.mtbt, written by mtbt_encode) indexed for sending and checking: the
// packets back to back, plus where each one starts, its stream, sequence number and time.
// Loading decodes every packet strictly, so a sender never puts a bad packet on the wire.

#include "mtbt/messages.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace nse::net {

struct PacketRef {
    std::uint32_t offset = 0;
    std::uint8_t length = 0;
    std::int16_t stream = 0;
    std::int32_t seq = 0;
    mtbt::Nanos time = 0;
};

class FeedFile {
public:
    // Takes the bytes of a feed: data packets only (no heartbeats), sequence numbers
    // 1, 2, 3, ... per stream, streams numbered from 1. Throws std::runtime_error naming the
    // first packet that breaks a rule.
    explicit FeedFile(std::vector<std::byte> bytes);
    static FeedFile load(const std::filesystem::path& path);

    std::size_t size() const noexcept { return refs_.size(); }
    const PacketRef& ref(std::size_t i) const noexcept { return refs_[i]; }
    std::span<const std::byte> packet(std::size_t i) const noexcept {
        return std::span<const std::byte>(bytes_).subspan(refs_[i].offset, refs_[i].length);
    }
    std::span<const PacketRef> refs() const noexcept { return refs_; }
    std::span<const std::byte> bytes() const noexcept { return bytes_; }

    std::int16_t streams() const noexcept { return static_cast<std::int16_t>(last_seq_.size() - 1); }
    // The last sequence number of stream s (1..streams()); 0 if the stream sent nothing.
    std::int32_t last_seq(std::int16_t s) const noexcept { return last_seq_[static_cast<std::size_t>(s)]; }
    std::vector<mtbt::Nanos> times() const;

private:
    std::vector<std::byte> bytes_;
    std::vector<PacketRef> refs_;
    std::vector<std::int32_t> last_seq_{0}; // index 0 unused
};

} // namespace nse::net
