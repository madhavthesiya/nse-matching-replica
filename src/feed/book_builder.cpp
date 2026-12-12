#include "feed/book_builder.hpp"

#include <algorithm>
#include <stdexcept>

namespace nse::feed {

namespace {

// splitmix64's finaliser: every input bit affects every output bit.
constexpr std::uint64_t mix(std::uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

std::uint64_t u64(std::int32_t v) noexcept { return static_cast<std::uint32_t>(v); }

} // namespace

std::uint64_t order_hash(const BookOrder& o) noexcept {
    const std::uint64_t image = (u64(o.price) << 32) | u64(o.qty);
    const std::uint64_t where = (u64(o.token) << 1) | (o.side == Side::Sell ? 1U : 0U);
    return mix(o.id ^ mix(image ^ mix(where)));
}

BookBuilder::BookBuilder(std::vector<std::int16_t> stream_of_token) {
    if (stream_of_token.empty()) {
        throw std::invalid_argument("BookBuilder: stream_of_token needs index 0 (unused) and one entry per token");
    }
    std::int16_t streams = 0;
    for (std::size_t t = 1; t < stream_of_token.size(); ++t) {
        if (stream_of_token[t] < 1) {
            throw std::invalid_argument("BookBuilder: streams are numbered from 1");
        }
        streams = std::max(streams, stream_of_token[t]);
    }
    tokens_.resize(stream_of_token.size());
    streams_.resize(static_cast<std::size_t>(streams) + 1);
    for (std::size_t t = 1; t < stream_of_token.size(); ++t) {
        tokens_[t].stream = stream_of_token[t];
        streams_[static_cast<std::size_t>(stream_of_token[t])].tokens.push_back(static_cast<std::int32_t>(t));
    }
}

void BookBuilder::add_hash(const BookOrder& o) noexcept {
    const std::uint64_t h = order_hash(o);
    TokenBook& t = tokens_[static_cast<std::size_t>(o.token)];
    t.hash += h;
    ++t.count;
    StreamBook& s = streams_[static_cast<std::size_t>(t.stream)];
    s.hash += h;
    ++s.count;
}

void BookBuilder::remove_hash(const BookOrder& o) noexcept {
    const std::uint64_t h = order_hash(o);
    TokenBook& t = tokens_[static_cast<std::size_t>(o.token)];
    t.hash -= h;
    --t.count;
    StreamBook& s = streams_[static_cast<std::size_t>(t.stream)];
    s.hash -= h;
    --s.count;
}

void BookBuilder::insert(const BookOrder& order) {
    Entry* e = pool_.allocate();
    e->order = order;
    TokenBook& t = tokens_[static_cast<std::size_t>(order.token)];
    e->prev = t.tail;
    e->next = nullptr;
    if (t.tail != nullptr) {
        t.tail->next = e;
    } else {
        t.head = e;
    }
    t.tail = e;
    index_.insert(order.id, e);
    add_hash(order);
}

void BookBuilder::erase(Entry* e) noexcept {
    remove_hash(e->order);
    TokenBook& t = tokens_[static_cast<std::size_t>(e->order.token)];
    (e->prev != nullptr ? e->prev->next : t.head) = e->next;
    (e->next != nullptr ? e->next->prev : t.tail) = e->prev;
    index_.erase(e->order.id);
    pool_.release(e);
}

void BookBuilder::update(Entry* e, const BookOrder& order) {
    if (order.token != e->order.token) { // not expected from a real feed; handled anyway
        erase(e);
        insert(order);
        return;
    }
    remove_hash(e->order);
    e->order = order;
    add_hash(order);
}

void BookBuilder::apply(const mtbt::OrderMsg& m) {
    const BookOrder image{m.order_id, m.token, m.side, m.price, m.qty};
    Entry* e = index_.find(m.order_id);

    if (m.type == mtbt::MsgType::CancelOrder) {
        // Only the id counts: price and quantity may differ from the book's (FAQ 7).
        if (e == nullptr) {
            ++counters_.cancel_unknown;
        } else {
            erase(e);
            ++counters_.cancelled;
        }
        return;
    }

    if (!valid_token(m.token)) {
        ++counters_.bad_token;
        return;
    }
    if (m.qty <= 0) {
        ++counters_.bad_qty;
        if (e != nullptr) {
            erase(e);
        }
        return;
    }
    if (e != nullptr) {
        // M replaces the image (FAQ 1). N for a live id is not expected; treat it the same.
        update(e, image);
        ++(m.type == mtbt::MsgType::NewOrder ? counters_.new_duplicate : counters_.modified);
        return;
    }
    insert(image);
    ++(m.type == mtbt::MsgType::NewOrder ? counters_.added : counters_.modify_as_new);
}

void BookBuilder::apply(const mtbt::TradeMsg& m) {
    if (m.type == mtbt::MsgType::TradeCancel) {
        ++counters_.trade_cancels;
        return;
    }
    ++counters_.trades;
    for (const OrderId id : {m.buy_id, m.sell_id}) {
        if (id == 0) {
            ++counters_.trade_side_zero;
            continue;
        }
        Entry* e = index_.find(id);
        if (e == nullptr) {
            ++counters_.trade_side_unknown; // e.g. a market order, never sent (FAQ 6)
            continue;
        }
        if (e->order.qty <= m.qty) {
            erase(e);
            ++counters_.trade_side_removed;
        } else {
            BookOrder reduced = e->order;
            reduced.qty -= m.qty;
            update(e, reduced);
            ++counters_.trade_side_filled;
        }
    }
}

void BookBuilder::clear_stream(std::int16_t stream) noexcept {
    for (const std::int32_t token : streams_[static_cast<std::size_t>(stream)].tokens) {
        TokenBook& t = tokens_[static_cast<std::size_t>(token)];
        while (t.head != nullptr) {
            erase(t.head);
        }
    }
}

std::optional<BookOrder> BookBuilder::find(OrderId id) const noexcept {
    const Entry* e = index_.find(id);
    if (e == nullptr) {
        return std::nullopt;
    }
    return e->order;
}

} // namespace nse::feed
