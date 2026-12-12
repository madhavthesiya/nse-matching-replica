#include "mtbt/codec.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace nse::mtbt {

namespace {

// --- little-endian bytes ------------------------------------------------------------------
// Shifts rather than memcpy of the host's integers: correct on any host, and GCC and Clang
// compile each of these to a single load or store on x86.

template <class T>
void put(std::byte* at, T value) noexcept {
    using U = std::make_unsigned_t<T>;
    const auto bits = static_cast<U>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        at[i] = static_cast<std::byte>(bits >> (8 * i));
    }
}

template <class T>
T get(const std::byte* at) noexcept {
    using U = std::make_unsigned_t<T>;
    U bits = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bits = static_cast<U>(bits | (static_cast<U>(at[i]) << (8 * i)));
    }
    return static_cast<T>(bits);
}

void put_char(std::byte* at, char c) noexcept { *at = static_cast<std::byte>(c); }
char get_char(const std::byte* at) noexcept { return static_cast<char>(*at); }

// --- fields with rules ----------------------------------------------------------------

[[noreturn]] void invalid(const char* what) { throw std::invalid_argument(std::string("mtbt: ") + what); }

void put_order_id(std::byte* at, OrderId id) {
    if (id > kMaxExactOrderId) {
        invalid("order id above 2^53 cannot travel exactly as a double");
    }
    put(at, std::bit_cast<std::uint64_t>(static_cast<double>(id)));
}

// Accepts only what put_order_id can produce: +0.0 or a whole number in [1, 2^53].
// NaN fails the <= test; -0.0 is refused so that decode -> encode gives the same bytes.
bool get_order_id(const std::byte* at, OrderId& id) noexcept {
    const double value = std::bit_cast<double>(get<std::uint64_t>(at));
    if (std::signbit(value) || !(value <= static_cast<double>(kMaxExactOrderId)) ||
        value != std::floor(value)) {
        return false;
    }
    id = static_cast<OrderId>(value);
    return true;
}

char side_char(Side side) noexcept { return side == Side::Buy ? 'B' : 'S'; }

bool get_side(const std::byte* at, Side& side) noexcept {
    const char c = get_char(at);
    if (c != 'B' && c != 'S') {
        return false;
    }
    side = c == 'B' ? Side::Buy : Side::Sell;
    return true;
}

bool is_order_type(MsgType t) noexcept {
    return t == MsgType::NewOrder || t == MsgType::ModifyOrder || t == MsgType::CancelOrder;
}
bool is_trade_type(MsgType t) noexcept { return t == MsgType::Trade || t == MsgType::TradeCancel; }
bool is_response_type(MsgType t) noexcept {
    return t == MsgType::RecoveryResponse || t == MsgType::SnapshotResponse;
}
// Spread order and spread trade messages: real MTBT types, but CD segment only.
bool is_spread_type(char c) noexcept { return c == 'G' || c == 'H' || c == 'J' || c == 'K'; }

void put_header(std::byte* at, std::size_t msg_len, std::int16_t stream_id, std::int32_t seq) noexcept {
    put(at, static_cast<std::int16_t>(msg_len));
    put(at + 2, stream_id);
    put(at + 4, seq);
}

void require_data_seq(std::int32_t seq) {
    if (seq < 1) {
        invalid("data messages are numbered from 1");
    }
}

// Order body, 30 bytes: type 0, timestamp 1, order id 9, token 17, side 21, price 22, qty 26.
void put_order_body(std::byte* at, const OrderMsg& o) {
    put_char(at, static_cast<char>(o.type));
    put(at + 1, o.timestamp);
    put_order_id(at + 9, o.order_id);
    put(at + 17, o.token);
    put_char(at + 21, side_char(o.side));
    put(at + 22, o.price);
    put(at + 26, o.qty);
}

bool get_order_body(const std::byte* at, OrderMsg& o) noexcept {
    o.type = static_cast<MsgType>(get_char(at));
    o.timestamp = get<std::int64_t>(at + 1);
    o.token = get<std::int32_t>(at + 17);
    o.price = get<std::int32_t>(at + 22);
    o.qty = get<std::int32_t>(at + 26);
    return get_order_id(at + 9, o.order_id) && get_side(at + 21, o.side);
}

// Trade body, 37 bytes: type 0, timestamp 1, buy id 9, sell id 17, token 25, price 29, qty 33.
void put_trade_body(std::byte* at, const TradeMsg& t) {
    put_char(at, static_cast<char>(t.type));
    put(at + 1, t.timestamp);
    put_order_id(at + 9, t.buy_id);
    put_order_id(at + 17, t.sell_id);
    put(at + 25, t.token);
    put(at + 29, t.price);
    put(at + 33, t.qty);
}

bool get_trade_body(const std::byte* at, TradeMsg& t) noexcept {
    t.type = static_cast<MsgType>(get_char(at));
    t.timestamp = get<std::int64_t>(at + 1);
    t.token = get<std::int32_t>(at + 25);
    t.price = get<std::int32_t>(at + 29);
    t.qty = get<std::int32_t>(at + 33);
    return get_order_id(at + 9, t.buy_id) && get_order_id(at + 17, t.sell_id);
}

// The packet size each type must have; 0 for a type that never travels with a header.
std::size_t packet_size_for(char type) noexcept {
    switch (static_cast<MsgType>(type)) {
    case MsgType::NewOrder:
    case MsgType::ModifyOrder:
    case MsgType::CancelOrder:
        return kOrderPacketSize;
    case MsgType::Trade:
    case MsgType::TradeCancel:
        return kTradePacketSize;
    case MsgType::Heartbeat:
        return kHeartbeatPacketSize;
    case MsgType::RecoveryResponse:
    case MsgType::SnapshotResponse:
        return kResponsePacketSize;
    case MsgType::RecoveryRequest:
    case MsgType::SnapshotRequest:
        return 0;
    }
    return 0;
}

} // namespace

const char* to_string(DecodeError error) noexcept {
    switch (error) {
    case DecodeError::Ok:
        return "ok";
    case DecodeError::TooShort:
        return "too short";
    case DecodeError::LengthMismatch:
        return "length mismatch";
    case DecodeError::UnknownType:
        return "unknown message type";
    case DecodeError::Unsupported:
        return "message type not used in the CM segment";
    case DecodeError::BadField:
        return "field out of range";
    }
    return "?";
}

// --- encoding -----------------------------------------------------------------------

std::array<std::byte, kOrderPacketSize> encode_order(std::int16_t stream_id, std::int32_t seq,
                                                     const OrderMsg& order) {
    if (!is_order_type(order.type)) {
        invalid("an order message must be N, M or X");
    }
    require_data_seq(seq);
    std::array<std::byte, kOrderPacketSize> out{};
    put_header(out.data(), out.size(), stream_id, seq);
    put_order_body(out.data() + kHeaderSize, order);
    return out;
}

std::array<std::byte, kTradePacketSize> encode_trade(std::int16_t stream_id, std::int32_t seq,
                                                     const TradeMsg& trade) {
    if (!is_trade_type(trade.type)) {
        invalid("a trade message must be T or C");
    }
    require_data_seq(seq);
    std::array<std::byte, kTradePacketSize> out{};
    put_header(out.data(), out.size(), stream_id, seq);
    put_trade_body(out.data() + kHeaderSize, trade);
    return out;
}

std::array<std::byte, kHeartbeatPacketSize> encode_heartbeat(std::int16_t stream_id,
                                                             const HeartbeatMsg& heartbeat) {
    if (heartbeat.last_seq < 0) {
        invalid("heartbeat last seq must be >= 0");
    }
    std::array<std::byte, kHeartbeatPacketSize> out{};
    put_header(out.data(), out.size(), stream_id, 0);
    put_char(out.data() + kHeaderSize, static_cast<char>(MsgType::Heartbeat));
    put(out.data() + kHeaderSize + 1, heartbeat.last_seq);
    return out;
}

std::array<std::byte, kResponsePacketSize> encode_response(std::int16_t stream_id,
                                                           const ResponseMsg& response) {
    if (!is_response_type(response.type)) {
        invalid("a response must be Y or B");
    }
    std::array<std::byte, kResponsePacketSize> out{};
    put_header(out.data(), out.size(), stream_id, 0);
    put_char(out.data() + kHeaderSize, static_cast<char>(response.type));
    put_char(out.data() + kHeaderSize + 1, response.success ? 'S' : 'E');
    return out;
}

std::array<std::byte, kRequestSize> encode_request(const Request& request) {
    if (request.type != MsgType::RecoveryRequest && request.type != MsgType::SnapshotRequest) {
        invalid("a request must be R or O");
    }
    std::array<std::byte, kRequestSize> out{};
    put_char(out.data(), static_cast<char>(request.type));
    put(out.data() + 1, request.stream_id);
    put(out.data() + 3, request.start_seq);
    put(out.data() + 7, request.end_seq);
    return out;
}

std::array<std::byte, kSnapshotHeaderSize> encode_snapshot_header(const SnapshotHeader& header) {
    const std::int64_t expected =
        static_cast<std::int64_t>(kSnapshotHeaderSize) +
        static_cast<std::int64_t>(kSnapshotRecordSize) * header.records;
    if (header.records < 0 || header.size != expected || header.last_seq < 0) {
        invalid("snapshot header: size must be 16 + 30 x records, records and last seq >= 0");
    }
    std::array<std::byte, kSnapshotHeaderSize> out{};
    put(out.data(), kSnapshotTransCode);
    put(out.data() + 2, header.size);
    put(out.data() + 6, header.records);
    put(out.data() + 10, header.last_seq);
    put(out.data() + 14, header.stream_id);
    return out;
}

std::array<std::byte, kSnapshotRecordSize> encode_snapshot_record(const OrderMsg& order) {
    if (order.type != MsgType::NewOrder) {
        invalid("snapshot records are new orders (N)");
    }
    std::array<std::byte, kSnapshotRecordSize> out{};
    put_order_body(out.data(), order);
    return out;
}

std::vector<std::byte> encode_snapshot(std::int16_t stream_id, std::int32_t last_seq,
                                       std::span<const OrderMsg> orders) {
    const std::size_t total = kSnapshotHeaderSize + kSnapshotRecordSize * orders.size();
    if (total > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        invalid("snapshot larger than its INT size field");
    }
    SnapshotHeader header;
    header.size = static_cast<std::int32_t>(total);
    header.records = static_cast<std::int32_t>(orders.size());
    header.last_seq = last_seq;
    header.stream_id = stream_id;

    std::vector<std::byte> out;
    out.reserve(total);
    const auto head = encode_snapshot_header(header);
    out.insert(out.end(), head.begin(), head.end());
    for (const OrderMsg& order : orders) {
        const auto record = encode_snapshot_record(order);
        out.insert(out.end(), record.begin(), record.end());
    }
    return out;
}

// --- decoding -----------------------------------------------------------------------

DecodeError decode_packet(std::span<const std::byte> bytes, Packet& out) noexcept {
    if (bytes.size() < kHeaderSize + 1) {
        return DecodeError::TooShort;
    }
    const std::byte* p = bytes.data();
    Header header;
    header.msg_len = get<std::int16_t>(p);
    header.stream_id = get<std::int16_t>(p + 2);
    header.seq = get<std::int32_t>(p + 4);
    if (header.msg_len < 0 || static_cast<std::size_t>(header.msg_len) != bytes.size()) {
        return DecodeError::LengthMismatch;
    }

    const char type = get_char(p + kHeaderSize);
    const std::size_t size = packet_size_for(type);
    if (size == 0) {
        return is_spread_type(type) ? DecodeError::Unsupported : DecodeError::UnknownType;
    }
    if (bytes.size() != size) {
        return DecodeError::LengthMismatch;
    }

    const std::byte* body = p + kHeaderSize;
    const auto t = static_cast<MsgType>(type);
    if (is_order_type(t) || is_trade_type(t)) {
        if (header.seq < 1) {
            return DecodeError::BadField;
        }
        if (is_order_type(t)) {
            OrderMsg order;
            if (!get_order_body(body, order)) {
                return DecodeError::BadField;
            }
            out.body = order;
        } else {
            TradeMsg trade;
            if (!get_trade_body(body, trade)) {
                return DecodeError::BadField;
            }
            out.body = trade;
        }
    } else if (t == MsgType::Heartbeat) {
        HeartbeatMsg heartbeat;
        heartbeat.last_seq = get<std::int32_t>(body + 1);
        if (header.seq != 0 || heartbeat.last_seq < 0) {
            return DecodeError::BadField;
        }
        out.body = heartbeat;
    } else { // Y or B
        const char status = get_char(body + 1);
        if (header.seq != 0 || (status != 'S' && status != 'E')) {
            return DecodeError::BadField;
        }
        out.body = ResponseMsg{t, status == 'S'};
    }
    out.header = header;
    return DecodeError::Ok;
}

DecodeError decode_request(std::span<const std::byte> bytes, Request& out) noexcept {
    if (bytes.size() < kRequestSize) {
        return DecodeError::TooShort;
    }
    if (bytes.size() > kRequestSize) {
        return DecodeError::LengthMismatch;
    }
    const std::byte* p = bytes.data();
    const auto type = static_cast<MsgType>(get_char(p));
    if (type != MsgType::RecoveryRequest && type != MsgType::SnapshotRequest) {
        return DecodeError::UnknownType;
    }
    // Whether the range makes sense is the server's call (it answers 'E'), not the decoder's.
    out.type = type;
    out.stream_id = get<std::int16_t>(p + 1);
    out.start_seq = get<std::int32_t>(p + 3);
    out.end_seq = get<std::int32_t>(p + 7);
    return DecodeError::Ok;
}

DecodeError decode_snapshot_header(std::span<const std::byte> bytes, SnapshotHeader& out) noexcept {
    if (bytes.size() < kSnapshotHeaderSize) {
        return DecodeError::TooShort;
    }
    const std::byte* p = bytes.data();
    if (get<std::int16_t>(p) != kSnapshotTransCode) {
        return DecodeError::UnknownType;
    }
    SnapshotHeader header;
    header.size = get<std::int32_t>(p + 2);
    header.records = get<std::int32_t>(p + 6);
    header.last_seq = get<std::int32_t>(p + 10);
    header.stream_id = get<std::int16_t>(p + 14);
    const std::int64_t expected =
        static_cast<std::int64_t>(kSnapshotHeaderSize) +
        static_cast<std::int64_t>(kSnapshotRecordSize) * header.records;
    if (header.records < 0 || header.last_seq < 0) {
        return DecodeError::BadField;
    }
    if (header.size != expected) {
        return DecodeError::LengthMismatch;
    }
    out = header;
    return DecodeError::Ok;
}

DecodeError decode_snapshot_record(std::span<const std::byte> bytes, OrderMsg& out) noexcept {
    if (bytes.size() < kSnapshotRecordSize) {
        return DecodeError::TooShort;
    }
    const char type = get_char(bytes.data());
    if (type != static_cast<char>(MsgType::NewOrder)) {
        return type == 'G' ? DecodeError::Unsupported : DecodeError::UnknownType;
    }
    OrderMsg order;
    if (!get_order_body(bytes.data(), order)) {
        return DecodeError::BadField;
    }
    out = order;
    return DecodeError::Ok;
}

DecodeError decode_snapshot(std::span<const std::byte> bytes, SnapshotHeader& header,
                            std::vector<OrderMsg>& orders) {
    SnapshotHeader head;
    if (const DecodeError e = decode_snapshot_header(bytes, head); e != DecodeError::Ok) {
        return e;
    }
    if (bytes.size() != static_cast<std::size_t>(head.size)) {
        return DecodeError::LengthMismatch;
    }
    orders.clear();
    orders.reserve(static_cast<std::size_t>(head.records));
    for (std::size_t offset = kSnapshotHeaderSize; offset < bytes.size(); offset += kSnapshotRecordSize) {
        OrderMsg order;
        if (const DecodeError e = decode_snapshot_record(bytes.subspan(offset), order);
            e != DecodeError::Ok) {
            orders.clear();
            return e;
        }
        orders.push_back(order);
    }
    header = head;
    return DecodeError::Ok;
}

std::optional<int> next_packet_length(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 2) {
        return std::nullopt;
    }
    return get<std::int16_t>(bytes.data());
}

} // namespace nse::mtbt
