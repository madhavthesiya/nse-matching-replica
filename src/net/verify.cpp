#include "net/verify.hpp"

#include "mtbt/codec.hpp"

#include <variant>

namespace nse::net {

namespace {

bool covered(const StreamReport& r, std::int32_t seq) {
    for (const auto& [first, last] : r.skipped_ranges) {
        if (seq >= first && seq <= last) {
            return true;
        }
    }
    return false;
}

} // namespace

VerifyResult verify_run(const FeedFile& feed, const std::vector<std::int16_t>& stream_of_token,
                        const ReceiverReport& report, const feed::BookBuilder& receiver_book) {
    VerifyResult v;
    feed::BookBuilder reference{std::vector<std::int16_t>(stream_of_token)};
    for (std::size_t i = 0; i < feed.size(); ++i) {
        mtbt::Packet p;
        mtbt::decode_packet(feed.packet(i), p); // FeedFile already checked every packet
        if (const auto* o = std::get_if<mtbt::OrderMsg>(&p.body)) {
            reference.apply(*o);
        } else if (const auto* t = std::get_if<mtbt::TradeMsg>(&p.body)) {
            reference.apply(*t);
        }
        const PacketRef& r = feed.ref(i);
        const auto s = static_cast<std::size_t>(r.stream);
        const auto at = static_cast<std::size_t>(r.seq - 1);
        if (s < report.streams.size() && covered(report.streams[s], r.seq)) {
            ++v.states_skipped;
            continue;
        }
        const bool have = s < report.streams.size() && at < report.streams[s].states.size();
        if (!have) {
            ++v.states_missing;
        } else {
            ++v.states_checked;
            if (report.streams[s].states[at] != reference.stream_hash(r.stream)) {
                ++v.state_mismatches;
            }
        }
        if (v.first_bad_stream == 0 && (!have || v.state_mismatches > 0)) {
            v.first_bad_stream = r.stream;
            v.first_bad_seq = r.seq;
        }
    }
    for (std::int32_t token = 1; token <= reference.max_token(); ++token) {
        ++v.tokens_checked;
        if (token > receiver_book.max_token() || reference.token_hash(token) != receiver_book.token_hash(token) ||
            reference.token_orders(token) != receiver_book.token_orders(token)) {
            ++v.token_mismatches;
        }
    }
    v.reference_orders = reference.orders();
    v.receiver_orders = receiver_book.orders();
    return v;
}

} // namespace nse::net
