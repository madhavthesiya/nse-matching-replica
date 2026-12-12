// MTBT encoder/decoder tests (docs/nse-format.md).
//
// The expected bytes below are written by hand from the spec's layouts. The double and
// timestamp bytes were computed independently with Python's struct module
// (struct.pack("<d", 1000000000012345.0) and so on), not by the code under test.

#include "mtbt/codec.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>
#include <variant>
#include <vector>

using namespace nse;
using namespace nse::mtbt;

namespace {

// "26 00 'N'" -> bytes: two hex digits per byte, or a quoted character.
std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> out;
    std::size_t i = 0;
    auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    while (i < text.size()) {
        if (text[i] == ' ') {
            ++i;
        } else if (text[i] == '\'') {
            out.push_back(static_cast<std::byte>(text[i + 1]));
            i += 3;
        } else {
            out.push_back(static_cast<std::byte>(nibble(text[i]) * 16 + nibble(text[i + 1])));
            i += 2;
        }
    }
    return out;
}

template <std::size_t N>
std::vector<std::byte> vec(const std::array<std::byte, N>& a) {
    return {a.begin(), a.end()};
}

// 10 Apr 2024 09:15:00 + 1234 jiffies, in ns since 1980.
// Its bytes, little-endian: 21 18 10 1d 00 e1 63 13.
constexpr Nanos kTime = 1'397'207'700'018'829'345;

OrderMsg sample_order() {
    OrderMsg o;
    o.type = MsgType::NewOrder;
    o.timestamp = kTime;
    o.order_id = 1'000'000'000'012'345;
    o.token = 2'885;
    o.side = Side::Sell;
    o.price = 123'455;
    o.qty = 150;
    return o;
}

TradeMsg sample_trade() {
    TradeMsg t;
    t.timestamp = kTime;
    t.buy_id = 1'000'000'000'000'101;
    t.sell_id = 1'000'000'000'000'202;
    t.token = 2'885;
    t.price = 123'455;
    t.qty = 25;
    return t;
}

// Re-encodes a decoded packet; used to check that decode -> encode gives the same bytes.
std::vector<std::byte> encode_packet(const Packet& p) {
    return std::visit(
        [&](const auto& body) -> std::vector<std::byte> {
            using T = std::decay_t<decltype(body)>;
            if constexpr (std::is_same_v<T, OrderMsg>) {
                return vec(encode_order(p.header.stream_id, p.header.seq, body));
            } else if constexpr (std::is_same_v<T, TradeMsg>) {
                return vec(encode_trade(p.header.stream_id, p.header.seq, body));
            } else if constexpr (std::is_same_v<T, HeartbeatMsg>) {
                return vec(encode_heartbeat(p.header.stream_id, body));
            } else {
                return vec(encode_response(p.header.stream_id, body));
            }
        },
        p.body);
}

DecodeError decode(const std::vector<std::byte>& b, Packet& p) { return decode_packet(b, p); }

DecodeError decode(const std::vector<std::byte>& b) {
    Packet p;
    return decode_packet(b, p);
}

void put_double(std::vector<std::byte>& b, std::size_t offset, double value) {
    std::memcpy(b.data() + offset, &value, sizeof value); // the test host is little-endian
}

} // namespace

TEST_CASE("wire sizes follow the spec", "[mtbt]") {
    CHECK(kHeaderSize == 8);
    CHECK(kOrderPacketSize == 38);
    CHECK(kTradePacketSize == 45);
    CHECK(kHeartbeatPacketSize == 13);
    CHECK(kResponsePacketSize == 10);
    CHECK(kRequestSize == 11);
    CHECK(kSnapshotHeaderSize == 2 + 4 + 4 + 4 + 2); // the spec states 16
    CHECK(kSnapshotRecordSize == 30);
}

TEST_CASE("order packet: exact bytes both ways", "[mtbt]") {
    const auto expected = bytes("26 00 03 00 07 00 00 00 'N' 21 18 10 1d 00 e1 63 13 "
                                "c8 81 35 26 f5 6b 0c 43 45 0b 00 00 'S' 3f e2 01 00 96 00 00 00");
    REQUIRE(expected.size() == kOrderPacketSize);
    CHECK(vec(encode_order(3, 7, sample_order())) == expected);

    Packet p;
    REQUIRE(decode(expected, p) == DecodeError::Ok);
    CHECK(p.header == Header{38, 3, 7});
    REQUIRE(std::holds_alternative<OrderMsg>(p.body));
    CHECK(std::get<OrderMsg>(p.body) == sample_order());
}

TEST_CASE("modify and cancel share the order layout", "[mtbt]") {
    for (const MsgType type : {MsgType::ModifyOrder, MsgType::CancelOrder}) {
        OrderMsg o = sample_order();
        o.type = type;
        const auto encoded = vec(encode_order(1, 2, o));
        CHECK(encoded[8] == static_cast<std::byte>(type));
        Packet p;
        REQUIRE(decode(encoded, p) == DecodeError::Ok);
        CHECK(std::get<OrderMsg>(p.body) == o);
    }
}

TEST_CASE("trade packet: exact bytes both ways", "[mtbt]") {
    const auto expected = bytes("2d 00 03 00 08 00 00 00 'T' 21 18 10 1d 00 e1 63 13 "
                                "28 03 34 26 f5 6b 0c 43 50 06 34 26 f5 6b 0c 43 "
                                "45 0b 00 00 3f e2 01 00 19 00 00 00");
    REQUIRE(expected.size() == kTradePacketSize);
    CHECK(vec(encode_trade(3, 8, sample_trade())) == expected);

    Packet p;
    REQUIRE(decode(expected, p) == DecodeError::Ok);
    CHECK(p.header == Header{45, 3, 8});
    CHECK(std::get<TradeMsg>(p.body) == sample_trade());
}

TEST_CASE("trade cancel: both order ids zero", "[mtbt]") {
    TradeMsg t = sample_trade();
    t.type = MsgType::TradeCancel;
    t.buy_id = 0;
    t.sell_id = 0;
    const auto encoded = vec(encode_trade(1, 9, t));
    CHECK(std::vector<std::byte>(encoded.begin() + 17, encoded.begin() + 33) ==
          std::vector<std::byte>(16, std::byte{0})); // +0.0 is all zero bits
    Packet p;
    REQUIRE(decode(encoded, p) == DecodeError::Ok);
    CHECK(std::get<TradeMsg>(p.body) == t);
}

TEST_CASE("heartbeat: seq 0 and the last data seq", "[mtbt]") {
    const auto expected = bytes("0d 00 03 00 00 00 00 00 'Z' e8 03 00 00");
    CHECK(vec(encode_heartbeat(3, HeartbeatMsg{1000})) == expected);
    Packet p;
    REQUIRE(decode(expected, p) == DecodeError::Ok);
    CHECK(p.header == Header{13, 3, 0});
    CHECK(std::get<HeartbeatMsg>(p.body).last_seq == 1000);
}

TEST_CASE("recovery and snapshot responses", "[mtbt]") {
    const auto ok = bytes("0a 00 02 00 00 00 00 00 'Y' 'S'");
    CHECK(vec(encode_response(2, ResponseMsg{MsgType::RecoveryResponse, true})) == ok);
    const auto error = bytes("0a 00 02 00 00 00 00 00 'B' 'E'");
    CHECK(vec(encode_response(2, ResponseMsg{MsgType::SnapshotResponse, false})) == error);

    Packet p;
    REQUIRE(decode(ok, p) == DecodeError::Ok);
    CHECK(std::get<ResponseMsg>(p.body) == ResponseMsg{MsgType::RecoveryResponse, true});
    REQUIRE(decode(error, p) == DecodeError::Ok);
    CHECK(std::get<ResponseMsg>(p.body) == ResponseMsg{MsgType::SnapshotResponse, false});
}

TEST_CASE("requests travel without a header", "[mtbt]") {
    const Request r{MsgType::RecoveryRequest, 2, 100, 250};
    const auto expected = bytes("'R' 02 00 64 00 00 00 fa 00 00 00");
    CHECK(vec(encode_request(r)) == expected);
    Request back;
    REQUIRE(decode_request(expected, back) == DecodeError::Ok);
    CHECK(back == r);

    const Request snap{MsgType::SnapshotRequest, 4, 0, 0};
    REQUIRE(decode_request(vec(encode_request(snap)), back) == DecodeError::Ok);
    CHECK(back == snap);

    CHECK(decode_request(bytes("'R' 02 00 64 00 00 00 fa 00 00"), back) == DecodeError::TooShort);
    CHECK(decode_request(bytes("'R' 02 00 64 00 00 00 fa 00 00 00 00"), back) ==
          DecodeError::LengthMismatch);
    CHECK(decode_request(bytes("'Q' 02 00 64 00 00 00 fa 00 00 00"), back) == DecodeError::UnknownType);
    CHECK_THROWS_AS(encode_request(Request{MsgType::Trade, 1, 1, 1}), std::invalid_argument);
}

TEST_CASE("snapshot: exact header bytes and a whole round trip", "[mtbt]") {
    const SnapshotHeader h{76, 2, 5000, 1};
    const auto expected = bytes("05 29 4c 00 00 00 02 00 00 00 88 13 00 00 01 00");
    CHECK(vec(encode_snapshot_header(h)) == expected);
    SnapshotHeader back;
    REQUIRE(decode_snapshot_header(expected, back) == DecodeError::Ok);
    CHECK(back == h);

    // A snapshot record is an order body: the order packet without its 8-byte header.
    const auto record = vec(encode_snapshot_record(sample_order()));
    const auto packet = vec(encode_order(3, 7, sample_order()));
    CHECK(record == std::vector<std::byte>(packet.begin() + 8, packet.end()));

    for (const std::size_t n : {0U, 1U, 3U}) {
        std::vector<OrderMsg> orders;
        for (std::size_t i = 0; i < n; ++i) {
            OrderMsg o = sample_order();
            o.order_id += i;
            o.side = i % 2 == 0 ? Side::Buy : Side::Sell;
            orders.push_back(o);
        }
        const auto snapshot = encode_snapshot(4, 1234, orders);
        CHECK(snapshot.size() == 16 + 30 * n);
        SnapshotHeader head;
        std::vector<OrderMsg> decoded{sample_order()}; // replaced, not appended to
        REQUIRE(decode_snapshot(snapshot, head, decoded) == DecodeError::Ok);
        CHECK(head == SnapshotHeader{static_cast<std::int32_t>(16 + 30 * n),
                                     static_cast<std::int32_t>(n), 1234, 4});
        CHECK(decoded == orders);
    }
}

TEST_CASE("snapshot: damaged input is rejected", "[mtbt]") {
    const std::vector<OrderMsg> orders{sample_order(), sample_order()};
    const auto good = encode_snapshot(1, 10, orders);
    SnapshotHeader head;
    std::vector<OrderMsg> out;

    auto truncated = good;
    truncated.pop_back();
    CHECK(decode_snapshot(truncated, head, out) == DecodeError::LengthMismatch);
    CHECK(decode_snapshot(std::vector<std::byte>(good.begin(), good.begin() + 15), head, out) ==
          DecodeError::TooShort);

    auto wrong_code = good;
    wrong_code[0] = std::byte{0x06};
    CHECK(decode_snapshot(wrong_code, head, out) == DecodeError::UnknownType);

    auto wrong_count = good;
    wrong_count[6] = std::byte{3}; // 3 records claimed, size still says 2
    CHECK(decode_snapshot(wrong_count, head, out) == DecodeError::LengthMismatch);

    // The header alone must catch a size that disagrees with its record count; the whole-
    // snapshot check would also fail, but for a different reason, hiding a header bug.
    auto wrong_size = good;
    wrong_size[2] = std::byte{77}; // 76 is right for 2 records
    CHECK(decode_snapshot_header(wrong_size, head) == DecodeError::LengthMismatch);
    auto negative = good;
    negative[9] = std::byte{0x80}; // records < 0
    CHECK(decode_snapshot_header(negative, head) == DecodeError::BadField);

    auto spread = good;
    spread[16] = static_cast<std::byte>('G');
    CHECK(decode_snapshot(spread, head, out) == DecodeError::Unsupported);
    CHECK(out.empty());

    auto modify = good;
    modify[46] = static_cast<std::byte>('M'); // the second record
    CHECK(decode_snapshot(modify, head, out) == DecodeError::UnknownType);

    OrderMsg m = sample_order();
    m.type = MsgType::ModifyOrder;
    CHECK_THROWS_AS(encode_snapshot_record(m), std::invalid_argument);
    CHECK_THROWS_AS(encode_snapshot_header(SnapshotHeader{17, 0, 0, 1}), std::invalid_argument);
}

TEST_CASE("order ids: exact as a double up to 2^53, refused above", "[mtbt]") {
    for (const OrderId id : {OrderId{0}, OrderId{1}, kMaxExactOrderId - 1, kMaxExactOrderId}) {
        OrderMsg o = sample_order();
        o.order_id = id;
        Packet p;
        REQUIRE(decode(vec(encode_order(1, 1, o)), p) == DecodeError::Ok);
        CHECK(std::get<OrderMsg>(p.body).order_id == id);
    }
    // 2^53 + 1 would silently become 2^53 as a double: refuse rather than corrupt it.
    OrderMsg o = sample_order();
    o.order_id = kMaxExactOrderId + 1;
    CHECK_THROWS_AS(encode_order(1, 1, o), std::invalid_argument);
    TradeMsg t = sample_trade();
    t.sell_id = kMaxExactOrderId + 1;
    CHECK_THROWS_AS(encode_trade(1, 1, t), std::invalid_argument);
}

TEST_CASE("decoder refuses order ids no encoder would send", "[mtbt]") {
    const auto good = vec(encode_order(1, 1, sample_order()));
    for (const double bad : {std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity(), -0.0, -1.0, 1.5,
                             static_cast<double>(kMaxExactOrderId) * 2}) {
        auto b = good;
        put_double(b, 17, bad);
        CHECK(decode(b) == DecodeError::BadField);
    }
    auto trade = vec(encode_trade(1, 1, sample_trade()));
    put_double(trade, 25, 0.25); // the sell id
    CHECK(decode(trade) == DecodeError::BadField);
}

TEST_CASE("decoder: every kind of bad packet has its own answer", "[mtbt]") {
    const auto order = vec(encode_order(3, 7, sample_order()));
    CHECK(decode(order) == DecodeError::Ok);

    CHECK(decode(std::vector<std::byte>{}) == DecodeError::TooShort);
    CHECK(decode(std::vector<std::byte>(order.begin(), order.begin() + 8)) == DecodeError::TooShort);

    auto shorter = order; // datagram shorter than its msg_len
    shorter.pop_back();
    CHECK(decode(shorter) == DecodeError::LengthMismatch);

    auto longer = order; // msg_len and size agree, but an order is 38 bytes
    longer.push_back(std::byte{0});
    longer[0] = std::byte{39};
    CHECK(decode(longer) == DecodeError::LengthMismatch);

    auto negative = order;
    negative[1] = std::byte{0xff};
    CHECK(decode(negative) == DecodeError::LengthMismatch);

    auto as_heartbeat = order; // a heartbeat type inside a 38-byte packet
    as_heartbeat[8] = static_cast<std::byte>('Z');
    CHECK(decode(as_heartbeat) == DecodeError::LengthMismatch);

    for (const char type : {'Q', 'R', 'O', '\0'}) {
        auto b = order;
        b[8] = static_cast<std::byte>(type);
        CHECK(decode(b) == DecodeError::UnknownType);
    }
    for (const char type : {'G', 'H', 'J', 'K'}) {
        auto b = order;
        b[8] = static_cast<std::byte>(type);
        CHECK(decode(b) == DecodeError::Unsupported);
    }

    auto bad_side = order;
    bad_side[8 + 21] = static_cast<std::byte>('b');
    CHECK(decode(bad_side) == DecodeError::BadField);

    auto seq_zero = order; // data messages are numbered from 1
    seq_zero[4] = std::byte{0};
    CHECK(decode(seq_zero) == DecodeError::BadField);

    auto heartbeat = vec(encode_heartbeat(1, HeartbeatMsg{5}));
    heartbeat[4] = std::byte{1}; // heartbeats carry seq 0
    CHECK(decode(heartbeat) == DecodeError::BadField);

    auto response = vec(encode_response(1, ResponseMsg{}));
    response[9] = static_cast<std::byte>('s');
    CHECK(decode(response) == DecodeError::BadField);
}

TEST_CASE("encoder refuses what the wire cannot say", "[mtbt]") {
    OrderMsg o = sample_order();
    CHECK_THROWS_AS(encode_order(1, 0, o), std::invalid_argument); // seq starts at 1
    o.type = MsgType::Trade;
    CHECK_THROWS_AS(encode_order(1, 1, o), std::invalid_argument);
    TradeMsg t = sample_trade();
    t.type = MsgType::NewOrder;
    CHECK_THROWS_AS(encode_trade(1, 1, t), std::invalid_argument);
    CHECK_THROWS_AS(encode_heartbeat(1, HeartbeatMsg{-1}), std::invalid_argument);
    CHECK_THROWS_AS(encode_response(1, ResponseMsg{MsgType::Heartbeat, true}), std::invalid_argument);
}

TEST_CASE("TCP framing: cut a byte stream into packets by msg_len", "[mtbt]") {
    std::vector<std::byte> stream = vec(encode_response(2, ResponseMsg{MsgType::RecoveryResponse, true}));
    const auto o = encode_order(2, 100, sample_order());
    const auto t = encode_trade(2, 101, sample_trade());
    stream.insert(stream.end(), o.begin(), o.end());
    stream.insert(stream.end(), t.begin(), t.end());

    std::vector<std::int32_t> seqs;
    std::span<const std::byte> rest(stream);
    while (!rest.empty()) {
        const auto length = next_packet_length(rest);
        REQUIRE(length.has_value());
        REQUIRE(*length >= static_cast<int>(kSmallestPacket));
        REQUIRE(static_cast<std::size_t>(*length) <= rest.size());
        Packet p;
        REQUIRE(decode_packet(rest.first(static_cast<std::size_t>(*length)), p) == DecodeError::Ok);
        seqs.push_back(p.header.seq);
        rest = rest.subspan(static_cast<std::size_t>(*length));
    }
    CHECK(seqs == std::vector<std::int32_t>{0, 100, 101});
    CHECK_FALSE(next_packet_length(std::span<const std::byte>(stream).first(1)).has_value());
}

TEST_CASE("jiffies <-> nanoseconds", "[mtbt]") {
    CHECK(jiffies_to_nanos(0) == 0);
    CHECK(jiffies_to_nanos(65'536) == 1'000'000'000); // one second
    CHECK(jiffies_to_nanos(1) == 15'258);             // 15,258.789 ns, floored
    CHECK(jiffies_to_nanos(128) == 1'953'125);

    // 10 Apr 2024 09:15:00 + 1234 jiffies; the expected value was computed in Python
    // with exact integers: j * 1953125 // 128.
    constexpr Jiffies j = (Jiffies{16'171} * 86'400 + 9 * 3600 + 15 * 60) * 65'536 + 1234;
    STATIC_REQUIRE(jiffies_to_nanos(j) == kTime);
    STATIC_REQUIRE(nanos_to_jiffies(kTime) == j);

    std::mt19937_64 rng(42);
    std::uniform_int_distribution<Jiffies> any(0, kMaxConvertibleJiffies - 1);
    for (int i = 0; i < 100'000; ++i) {
        const Jiffies x = any(rng);
        const Nanos n = jiffies_to_nanos(x);
        REQUIRE(nanos_to_jiffies(n) == x);
        REQUIRE(jiffies_to_nanos(x + 1) > n); // distinct jiffies stay distinct
        // Any nanosecond value maps to the first jiffy at or after it.
        const Nanos between = n + 1 + static_cast<Nanos>(rng() % 15'000);
        const Jiffies up = nanos_to_jiffies(between);
        REQUIRE(jiffies_to_nanos(up) >= between);
        REQUIRE(jiffies_to_nanos(up - 1) < between);
    }
}

TEST_CASE("fuzz: random and mutated bytes never crash; accepted input re-encodes exactly",
          "[mtbt][fuzz]") {
    std::mt19937_64 rng(20261213);
    int accepted = 0;

    auto check = [&](const std::vector<std::byte>& b) {
        Packet p;
        if (decode_packet(b, p) == DecodeError::Ok) {
            ++accepted;
            REQUIRE(encode_packet(p) == b);
        }
        Request r;
        if (decode_request(b, r) == DecodeError::Ok) {
            REQUIRE(vec(encode_request(r)) == b);
        }
        SnapshotHeader h;
        std::vector<OrderMsg> orders;
        if (decode_snapshot(b, h, orders) == DecodeError::Ok) {
            REQUIRE(encode_snapshot(h.stream_id, h.last_seq, orders) == b);
        }
    };

    // Random bytes, with the length field and type usually made plausible so that the
    // decoder gets past its first checks.
    const char types[] = {'N', 'M', 'X', 'T', 'C', 'Z', 'Y', 'B', 'G', 'R', 'O', 'q'};
    for (int i = 0; i < 200'000; ++i) {
        std::vector<std::byte> b(rng() % 64);
        for (auto& x : b) {
            x = static_cast<std::byte>(rng());
        }
        if (b.size() > kHeaderSize && rng() % 4 != 0) {
            b[0] = static_cast<std::byte>(b.size());
            b[1] = std::byte{0};
            b[8] = static_cast<std::byte>(types[rng() % sizeof types]);
        }
        check(b);
    }

    // Valid packets with one to three bytes changed.
    const std::vector<std::vector<std::byte>> seeds{
        vec(encode_order(3, 7, sample_order())),
        vec(encode_trade(3, 8, sample_trade())),
        vec(encode_heartbeat(3, HeartbeatMsg{99})),
        vec(encode_response(3, ResponseMsg{MsgType::SnapshotResponse, true})),
        vec(encode_request(Request{MsgType::RecoveryRequest, 1, 5, 9})),
        encode_snapshot(2, 77, std::vector<OrderMsg>{sample_order()}),
    };
    for (int i = 0; i < 200'000; ++i) {
        auto b = seeds[rng() % seeds.size()];
        for (int k = 0, n = 1 + static_cast<int>(rng() % 3); k < n; ++k) {
            b[rng() % b.size()] = static_cast<std::byte>(rng());
        }
        check(b);
    }
    CHECK(accepted > 10'000); // the mutated packets must exercise the accepting paths too
}
