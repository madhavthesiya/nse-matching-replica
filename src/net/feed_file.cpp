#include "net/feed_file.hpp"

#include "mtbt/codec.hpp"

#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace nse::net {

FeedFile::FeedFile(std::vector<std::byte> bytes) : bytes_(std::move(bytes)) {
    std::size_t at = 0;
    const std::span<const std::byte> all(bytes_);
    while (at < all.size()) {
        const std::string where = "feed packet " + std::to_string(refs_.size() + 1) + " (byte " +
                                  std::to_string(at) + ")";
        const std::optional<int> length = mtbt::next_packet_length(all.subspan(at));
        if (!length || at + static_cast<std::size_t>(*length) > all.size()) {
            throw std::runtime_error(where + ": cut short");
        }
        mtbt::Packet p;
        const mtbt::DecodeError err = mtbt::decode_packet(all.subspan(at, static_cast<std::size_t>(*length)), p);
        if (err != mtbt::DecodeError::Ok) {
            throw std::runtime_error(where + ": " + mtbt::to_string(err));
        }
        mtbt::Nanos time = 0;
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
            time = o->timestamp;
        } else if (const auto* t = std::get_if<mtbt::TradeMsg>(&p.body)) {
            time = t->timestamp;
        } else {
            throw std::runtime_error(where + ": not a data packet");
        }
        const std::int16_t stream = p.header.stream_id;
        if (stream < 1) {
            throw std::runtime_error(where + ": stream " + std::to_string(stream));
        }
        if (static_cast<std::size_t>(stream) >= last_seq_.size()) {
            last_seq_.resize(static_cast<std::size_t>(stream) + 1, 0);
        }
        std::int32_t& last = last_seq_[static_cast<std::size_t>(stream)];
        if (p.header.seq != last + 1) {
            throw std::runtime_error(where + ": stream " + std::to_string(stream) + " seq " +
                                     std::to_string(p.header.seq) + " after " + std::to_string(last));
        }
        last = p.header.seq;
        refs_.push_back({static_cast<std::uint32_t>(at), static_cast<std::uint8_t>(*length), stream, p.header.seq, time});
        at += static_cast<std::size_t>(*length);
    }
}

FeedFile FeedFile::load(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path.string());
    }
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::byte> bytes(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        bytes[i] = static_cast<std::byte>(raw[i]);
    }
    return FeedFile(std::move(bytes));
}

std::vector<mtbt::Nanos> FeedFile::times() const {
    std::vector<mtbt::Nanos> t;
    t.reserve(refs_.size());
    for (const PacketRef& r : refs_) {
        t.push_back(r.time);
    }
    return t;
}

} // namespace nse::net
