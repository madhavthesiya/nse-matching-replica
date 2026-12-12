#pragma once

// Encoder and decoder for NSE MTBT messages (docs/nse-format.md).
//
// Encoding runs where a bad value is a programming error (building the feed), so it throws
// std::invalid_argument. Decoding runs on whatever arrives from the network, so it never
// throws, never allocates (except decode_snapshot's output vector), reads only inside the
// span it is given, and reports what was wrong. It is also strict: anything it accepts
// encodes back to the very same bytes (the fuzz tests check this).

#include "mtbt/messages.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace nse::mtbt {

enum class DecodeError : std::uint8_t {
    Ok,
    TooShort,       // fewer bytes than the smallest valid message
    LengthMismatch, // msg_len disagrees with the bytes given or with the message type
    UnknownType,    // not an MTBT message type
    Unsupported,    // a real MTBT type that the CM segment never sends (spread orders, G H J K)
    BadField,       // a field outside its allowed values (side, status, order id, seq, ...)
};

const char* to_string(DecodeError error) noexcept;

// --- encoding: each returns exactly the bytes of one packet ------------------------------

// N, M or X with seq >= 1.
std::array<std::byte, kOrderPacketSize> encode_order(std::int16_t stream_id, std::int32_t seq,
                                                     const OrderMsg& order);
// T or C with seq >= 1.
std::array<std::byte, kTradePacketSize> encode_trade(std::int16_t stream_id, std::int32_t seq,
                                                     const TradeMsg& trade);
// Heartbeats and TCP responses carry seq 0 (spec), so no seq parameter.
std::array<std::byte, kHeartbeatPacketSize> encode_heartbeat(std::int16_t stream_id,
                                                             const HeartbeatMsg& heartbeat);
std::array<std::byte, kResponsePacketSize> encode_response(std::int16_t stream_id,
                                                           const ResponseMsg& response);

// Requests have no header.
std::array<std::byte, kRequestSize> encode_request(const Request& request);

std::array<std::byte, kSnapshotHeaderSize> encode_snapshot_header(const SnapshotHeader& header);
std::array<std::byte, kSnapshotRecordSize> encode_snapshot_record(const OrderMsg& order); // N only
// A whole snapshot: header (size and record count filled in) followed by every order.
std::vector<std::byte> encode_snapshot(std::int16_t stream_id, std::int32_t last_seq,
                                       std::span<const OrderMsg> orders);

// --- decoding ---------------------------------------------------------------------------

// `bytes` must be exactly one packet (one UDP datagram, or one frame cut from a TCP stream).
DecodeError decode_packet(std::span<const std::byte> bytes, Packet& out) noexcept;

// `bytes` must be exactly one request (11 bytes).
DecodeError decode_request(std::span<const std::byte> bytes, Request& out) noexcept;

// Reads the 16-byte header at the front of `bytes` (more bytes may follow) and checks that
// its size agrees with its record count.
DecodeError decode_snapshot_header(std::span<const std::byte> bytes, SnapshotHeader& out) noexcept;
// Reads one 30-byte record at the front of `bytes`.
DecodeError decode_snapshot_record(std::span<const std::byte> bytes, OrderMsg& out) noexcept;
// `bytes` must be exactly one whole snapshot. `orders` is replaced.
DecodeError decode_snapshot(std::span<const std::byte> bytes, SnapshotHeader& header,
                            std::vector<OrderMsg>& orders);

// TCP is a byte stream, so packets must be cut out of it using each header's msg_len.
// Returns the length announced by the packet at the front of `bytes`, or nullopt when fewer
// than 2 bytes are buffered. A value outside [kSmallestPacket, kLargestPacket] means the
// stream is corrupt: the caller should drop the connection.
std::optional<int> next_packet_length(std::span<const std::byte> bytes) noexcept;

// --- time ---------------------------------------------------------------------------

// One jiffy (1/65,536 s) is 1e9 / 2^16 = 1,953,125 / 128 ns = 15,258.789... ns, not a whole
// number, so the conversion floors. It is exact in the sense that matters: distinct jiffies
// give distinct nanoseconds, and nanos_to_jiffies undoes it. For any other nanosecond value,
// nanos_to_jiffies gives the first jiffy at or after it. Written without 128-bit
// arithmetic: j * 1,953,125 would overflow 64 bits for 2024 timestamps.
//
// Valid for 0 <= jiffies < kMaxConvertibleJiffies (2^49: about 270 years after 1980; 2024
// is near 2^46). Above about 6e14 jiffies the nanosecond count itself overflows 64 bits.
inline constexpr Jiffies kMaxConvertibleJiffies = Jiffies{1} << 49;

constexpr Nanos jiffies_to_nanos(Jiffies jiffies) noexcept {
    return (jiffies / 128) * 1'953'125 + (jiffies % 128) * 1'953'125 / 128;
}

constexpr Jiffies nanos_to_jiffies(Nanos nanos) noexcept {
    const Nanos remainder = nanos % 1'953'125; // = floor(r * 1,953,125 / 128) for jiffies % 128 = r
    return (nanos / 1'953'125) * 128 + (remainder * 128 + 1'953'124) / 1'953'125; // ceil
}

} // namespace nse::mtbt
