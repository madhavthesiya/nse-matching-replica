#pragma once

// NSE tick-by-tick (MTBT) messages, capital market segment: decoded values and wire sizes.
// Every layout and rule used here is written down, with its source, in docs/nse-format.md.
//
// These structs hold *values*, not the wire layout. The wire is packed and little-endian;
// codec.cpp reads and writes it byte by byte. It never casts a receive buffer to a packed
// struct: that would read misaligned memory through the wrong type, which is undefined
// behaviour in C++ even where the CPU tolerates it.

#include "core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <variant>

namespace nse::mtbt {

// The first byte of every message body (and of the two TCP requests).
enum class MsgType : char {
    NewOrder = 'N',
    ModifyOrder = 'M',
    CancelOrder = 'X',
    Trade = 'T',
    TradeCancel = 'C',      // a cancelled trade; both order ids are 0
    Heartbeat = 'Z',        // multicast only, when a stream is idle
    RecoveryResponse = 'Y', // first reply of the tick-recovery server
    SnapshotResponse = 'B', // first reply of the snapshot server
    RecoveryRequest = 'R',  // client -> tick-recovery server; sent without a header
    SnapshotRequest = 'O',  // client -> snapshot server; sent without a header
};

// --- wire sizes, in bytes ---------------------------------------------------------------

inline constexpr std::size_t kHeaderSize = 8;      // msg_len, stream_id, seq_no
inline constexpr std::size_t kOrderBodySize = 30;  // N, M, X
inline constexpr std::size_t kTradeBodySize = 37;  // T, C
inline constexpr std::size_t kHeartbeatBodySize = 5;
inline constexpr std::size_t kResponseBodySize = 2; // Y, B

inline constexpr std::size_t kOrderPacketSize = kHeaderSize + kOrderBodySize;         // 38
inline constexpr std::size_t kTradePacketSize = kHeaderSize + kTradeBodySize;         // 45
inline constexpr std::size_t kHeartbeatPacketSize = kHeaderSize + kHeartbeatBodySize; // 13
inline constexpr std::size_t kResponsePacketSize = kHeaderSize + kResponseBodySize;   // 10
inline constexpr std::size_t kSmallestPacket = kResponsePacketSize;
inline constexpr std::size_t kLargestPacket = kTradePacketSize;

inline constexpr std::size_t kRequestSize = 11; // R or O: type, stream, start seq, end seq

// Snapshot: a 16-byte header, then one 30-byte order record (an order body) per order.
inline constexpr std::size_t kSnapshotHeaderSize = 16;
inline constexpr std::size_t kSnapshotRecordSize = kOrderBodySize;
inline constexpr std::int16_t kSnapshotTransCode = 10'501;

// The largest UDP payload that fits one standard Ethernet frame (1500 - 20 IP - 8 UDP).
// NSE sends one message per packet, so every packet is far below it.
inline constexpr std::size_t kMaxUdpPayload = 1'472;
static_assert(kLargestPacket <= kMaxUdpPayload);

// Order ids travel as an 8-byte double, which holds every integer exactly only up to 2^53.
inline constexpr OrderId kMaxExactOrderId = OrderId{1} << 53;

// MTBT time: nanoseconds since 1 Jan 1980 00:00, the same epoch and clock as NSE's jiffies.
using Nanos = std::int64_t;

// --- values -------------------------------------------------------------------------

struct Header {
    std::int16_t msg_len = 0; // whole packet, header included
    std::int16_t stream_id = 0;
    std::int32_t seq = 0; // 1, 2, 3, ... per stream; 0 on heartbeats and TCP responses

    friend bool operator==(const Header&, const Header&) = default;
};

// N, M or X. Also the record format inside a snapshot (always N there).
struct OrderMsg {
    MsgType type = MsgType::NewOrder;
    Nanos timestamp = 0;
    OrderId order_id = 0;
    std::int32_t token = 0;
    Side side = Side::Buy;
    std::int32_t price = 0; // paise
    std::int32_t qty = 0;

    friend bool operator==(const OrderMsg&, const OrderMsg&) = default;
};

// T or C. An order id of 0 means "no order on this side; ignore it".
struct TradeMsg {
    MsgType type = MsgType::Trade;
    Nanos timestamp = 0;
    OrderId buy_id = 0;
    OrderId sell_id = 0;
    std::int32_t token = 0;
    std::int32_t price = 0; // paise
    std::int32_t qty = 0;

    friend bool operator==(const TradeMsg&, const TradeMsg&) = default;
};

struct HeartbeatMsg {
    std::int32_t last_seq = 0; // last data sequence number sent on this stream

    friend bool operator==(const HeartbeatMsg&, const HeartbeatMsg&) = default;
};

// Y (tick recovery) or B (snapshot): will the server answer this request?
struct ResponseMsg {
    MsgType type = MsgType::RecoveryResponse;
    bool success = false; // wire 'S' (success) or 'E' (error)

    friend bool operator==(const ResponseMsg&, const ResponseMsg&) = default;
};

using Body = std::variant<OrderMsg, TradeMsg, HeartbeatMsg, ResponseMsg>;

struct Packet {
    Header header;
    Body body;

    friend bool operator==(const Packet&, const Packet&) = default;
};

// R: resend [start_seq, end_seq] of one stream. O: send the stream's snapshot (both seqs 0).
struct Request {
    MsgType type = MsgType::RecoveryRequest;
    std::int16_t stream_id = 0;
    std::int32_t start_seq = 0;
    std::int32_t end_seq = 0;

    friend bool operator==(const Request&, const Request&) = default;
};

struct SnapshotHeader {
    std::int32_t size = 0;     // whole snapshot, this header included
    std::int32_t records = 0;  // orders that follow
    std::int32_t last_seq = 0; // the snapshot shows the book after this stream message
    std::int16_t stream_id = 0;

    friend bool operator==(const SnapshotHeader&, const SnapshotHeader&) = default;
};

} // namespace nse::mtbt
