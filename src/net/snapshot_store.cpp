#include "net/snapshot_store.hpp"

#include "mtbt/codec.hpp"

#include <stdexcept>
#include <variant>

namespace nse::net {

namespace {

// token -> stream, read off the feed (index 0 unused). A token with no messages in the feed
// (the sample has such instruments) goes on stream 1: BookBuilder needs a stream for every
// token, and a token with no orders adds nothing to any hash or snapshot.
std::vector<std::int16_t> streams_of_tokens(const FeedFile& feed) {
    std::vector<std::int16_t> stream_of;
    stream_of.push_back(0);
    for (std::size_t i = 0; i < feed.size(); ++i) {
        mtbt::Packet p;
        mtbt::decode_packet(feed.packet(i), p);
        std::int32_t token = 0;
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
            token = o->token;
        } else if (const auto* t = std::get_if<mtbt::TradeMsg>(&p.body)) {
            token = t->token;
        }
        if (token < 1) {
            continue;
        }
        if (static_cast<std::size_t>(token) >= stream_of.size()) {
            stream_of.resize(static_cast<std::size_t>(token) + 1, 1);
        }
        stream_of[static_cast<std::size_t>(token)] = p.header.stream_id;
    }
    return stream_of;
}

} // namespace

SnapshotStore::SnapshotStore(const FeedFile& feed, mtbt::Nanos interval)
    : feed_(feed), interval_(interval), book_(streams_of_tokens(feed)),
      index_(static_cast<std::size_t>(feed.streams()) + 1), applied_(index_.size(), 0),
      next_boundary_(index_.size(), 0), last_time_(index_.size(), 0), latest_(index_.size()) {
    if (interval <= 0) {
        throw std::invalid_argument("snapshots: the interval must be positive");
    }
    for (std::size_t i = 0; i < feed.size(); ++i) {
        index_[static_cast<std::size_t>(feed.ref(i).stream)].push_back(static_cast<std::uint32_t>(i));
    }
}

void SnapshotStore::take(std::int16_t stream) {
    const auto s = static_cast<std::size_t>(stream);
    std::vector<mtbt::OrderMsg> orders;
    orders.reserve(book_.stream_orders(stream));
    book_.for_each_order(stream, [&](const feed::BookOrder& o) {
        mtbt::OrderMsg m;
        m.type = mtbt::MsgType::NewOrder;
        m.timestamp = last_time_[s]; // the book does not keep entry times: the snapshot's time
        m.order_id = o.id;
        m.token = o.token;
        m.side = o.side;
        m.price = o.price;
        m.qty = o.qty;
        orders.push_back(m);
    });
    Snapshot& snap = latest_[s];
    snap.bytes = mtbt::encode_snapshot(stream, applied_[s], orders);
    snap.last_seq = applied_[s];
    snap.time = last_time_[s];
    snap.orders = orders.size();
    ++taken_;
}

void SnapshotStore::advance(std::int16_t stream, std::int32_t published) {
    if (stream < 1 || stream > feed_.streams()) {
        return;
    }
    const auto s = static_cast<std::size_t>(stream);
    const std::vector<std::uint32_t>& packets = index_[s];
    published = std::min<std::int32_t>(published, static_cast<std::int32_t>(packets.size()));
    while (applied_[s] < published) {
        const std::size_t i = packets[static_cast<std::size_t>(applied_[s])];
        const mtbt::Nanos t = feed_.ref(i).time;
        if (next_boundary_[s] == 0) {
            next_boundary_[s] = (t / interval_ + 1) * interval_;
        } else if (t >= next_boundary_[s]) {
            take(stream); // the book just before the first message past the boundary
            next_boundary_[s] = (t / interval_ + 1) * interval_;
        }
        mtbt::Packet p;
        mtbt::decode_packet(feed_.packet(i), p); // FeedFile checked every packet
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
            book_.apply(*o);
        } else if (const auto* tr = std::get_if<mtbt::TradeMsg>(&p.body)) {
            book_.apply(*tr);
        }
        ++applied_[s];
        last_time_[s] = t;
    }
}

const Snapshot* SnapshotStore::latest(std::int16_t stream) const noexcept {
    if (stream < 1 || stream > feed_.streams()) {
        return nullptr;
    }
    const Snapshot& snap = latest_[static_cast<std::size_t>(stream)];
    return snap.bytes.empty() ? nullptr : &snap;
}

} // namespace nse::net
