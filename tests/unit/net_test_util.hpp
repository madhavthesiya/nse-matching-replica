#pragma once

// Helpers shared by the Stage 4 network tests: a small random feed, its contract master,
// and multicast addresses of their own (so a test never meets a feed run by hand).

#include "mtbt/codec.hpp"
#include "net/feed_file.hpp"
#include "net/udp.hpp"
#include "testkit/order_generator.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace nse::net::test {

inline constexpr std::int32_t kTokens = 8;
inline constexpr std::int16_t kStreams = 2;

// Tokens 1-4 on stream 1, 5-8 on stream 2.
inline std::vector<std::int16_t> stream_of_token() {
    std::vector<std::int16_t> s(kTokens + 1, 0);
    for (std::int32_t t = 1; t <= kTokens; ++t) {
        s[static_cast<std::size_t>(t)] = static_cast<std::int16_t>(t <= kTokens / 2 ? 1 : 2);
    }
    return s;
}

// A random but well-formed feed: new orders, modifies, cancels and trades on 8 tokens.
// unused_token (if not 0) gets no messages: its new orders go to the next token.
inline FeedFile random_feed(std::uint64_t seed, int messages, std::int32_t unused_token = 0) {
    testkit::Rng rng(seed);
    const std::vector<std::int16_t> streams = stream_of_token();
    std::vector<std::int32_t> seq(kStreams + 1, 0);
    std::vector<std::pair<OrderId, std::int32_t>> live; // id, token
    std::vector<std::byte> bytes;
    OrderId next_id = 1'000;
    mtbt::Nanos time = 1'000'000'000;
    for (int i = 0; i < messages; ++i) {
        time += static_cast<mtbt::Nanos>(rng.below(5'000));
        const std::uint64_t pick = live.size() < 20 ? 0 : rng.below(10);
        if (pick < 6 || pick == 9) {
            mtbt::OrderMsg o;
            o.timestamp = time;
            if (pick < 5) { // new
                o.type = mtbt::MsgType::NewOrder;
                o.order_id = next_id++;
                o.token = static_cast<std::int32_t>(1 + rng.below(kTokens));
                if (o.token == unused_token) {
                    o.token = o.token % kTokens + 1;
                }
                live.emplace_back(o.order_id, o.token);
            } else { // modify or cancel a live order
                const std::size_t k = rng.below(live.size());
                o.type = pick == 5 ? mtbt::MsgType::ModifyOrder : mtbt::MsgType::CancelOrder;
                o.order_id = live[k].first;
                o.token = live[k].second;
                if (o.type == mtbt::MsgType::CancelOrder) {
                    live[k] = live.back();
                    live.pop_back();
                }
            }
            o.side = rng.below(2) == 0 ? Side::Buy : Side::Sell;
            o.price = static_cast<std::int32_t>(10'000 + rng.below(100) * 5);
            o.qty = static_cast<std::int32_t>(1 + rng.below(500));
            const std::int16_t s = streams[static_cast<std::size_t>(o.token)];
            const auto p = mtbt::encode_order(s, ++seq[static_cast<std::size_t>(s)], o);
            bytes.insert(bytes.end(), p.begin(), p.end());
        } else {
            const std::size_t k = rng.below(live.size());
            mtbt::TradeMsg t;
            t.timestamp = time;
            t.buy_id = live[k].first;
            t.sell_id = 0;
            t.token = live[k].second;
            t.price = 10'000;
            t.qty = static_cast<std::int32_t>(1 + rng.below(50));
            const std::int16_t s = streams[static_cast<std::size_t>(t.token)];
            const auto p = mtbt::encode_trade(s, ++seq[static_cast<std::size_t>(s)], t);
            bytes.insert(bytes.end(), p.begin(), p.end());
        }
    }
    return FeedFile(std::move(bytes));
}

// Groups 239.10.(31 + 2 shift).s / 239.10.(32 + 2 shift).s, ports 41000 + 100 shift + s /
// 42000 + 100 shift + s: a different `shift` per test file, so tests never share a group.
inline FeedAddresses test_addresses(std::uint32_t shift = 0) {
    FeedAddresses a;
    a.group_a = 0xEF0A1F00 + ((2 * shift) << 8);
    a.group_b = 0xEF0A2000 + ((2 * shift) << 8);
    a.port_a = static_cast<std::uint16_t>(41'000 + 100 * shift);
    a.port_b = static_cast<std::uint16_t>(42'000 + 100 * shift);
    return a;
}

} // namespace nse::net::test
