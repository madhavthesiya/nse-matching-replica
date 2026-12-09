#pragma once

// Basic value types shared by every module. Plain aliases rather than strong types:
// see docs/decisions/0002-engine-interface.md for the trade-off.

#include <cstdint>

namespace nse {

// Whole paise: Rs 100.05 is 10005. Never floating point (0.1 + 0.2 != 0.3).
using Price = std::int64_t;

// Whole shares. Signed on purpose: a bad negative quantity can be detected and
// rejected instead of silently wrapping around to a huge positive number.
using Qty = std::int64_t;

using OrderId = std::uint64_t;

// Priority stamp: a larger value entered the book later.
using Seq = std::uint64_t;

// NSE timestamps: 65,536 jiffies per second, counted from 1 Jan 1980 00:00 IST.
using Jiffies = std::int64_t;

// Dense index of an instrument (symbol + series) within one trading day: 0, 1, 2, ...
using SymbolId = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

enum class OrderType : std::uint8_t {
    Limit,  // matches while the price crosses; the remainder rests in the book
    Market, // matches at any price; the remainder is cancelled (Stage 1 rule)
    Ioc,    // matches while the price crosses; the remainder is cancelled
};

} // namespace nse
