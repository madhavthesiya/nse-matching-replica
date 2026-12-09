#pragma once

// NSE historical order and trade records, layout v1.11 (the free sample's layout).
// Field offsets are in docs/data-format.md.
//
// Two levels of record:
//   OrderLine / TradeLine    one text line, every field kept (symbol as text).
//                            Used by the parser, the writer and round-trip tests.
//   OrderEvent / TradeEvent  compact, symbol replaced by a dense SymbolId.
//                            What the replay and the stats tools work on.

#include "core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace nse::data {

inline constexpr std::size_t kOrderLineLength = 87; // CM orders, layout v1.11
inline constexpr std::size_t kTradeLineLength = 100; // CM trades, layout v1.11

enum class Session : std::uint8_t {
    PreOpen, // record indicator "PO": 09:00 - 09:08 call auction order entry
    Regular, // record indicator "RM": continuous trading from 09:15
};

enum class Activity : std::uint8_t {
    Entry,  // '1'
    Cancel, // '3'
    Modify, // '4'
};

struct OrderLine {
    Session session = Session::Regular;
    OrderId order_id = 0;
    Jiffies time = 0;
    Side side = Side::Buy;
    Activity activity = Activity::Entry;
    std::string symbol; // without the 'b' padding
    std::string series; // "EQ", "BE", ...
    Qty disclosed = 0;
    Qty qty = 0;
    Price price = 0;   // paise; 0 for market orders
    Price trigger = 0; // paise; 0 unless stop-loss
    bool market = false;
    bool stop_loss = false;
    bool ioc = false;
    std::uint8_t algo = 0;   // 0..9 as recorded
    std::uint8_t client = 0; // 0..9 as recorded

    friend bool operator==(const OrderLine&, const OrderLine&) = default;
};

struct TradeLine {
    Session session = Session::Regular;
    std::uint64_t trade_id = 0;
    Jiffies time = 0;
    std::string symbol;
    std::string series;
    Price price = 0;
    Qty qty = 0;
    OrderId buy_id = 0;
    std::uint8_t buy_algo = 0;
    std::uint8_t buy_client = 0;
    OrderId sell_id = 0;
    std::uint8_t sell_algo = 0;
    std::uint8_t sell_client = 0;

    friend bool operator==(const TradeLine&, const TradeLine&) = default;
};

struct OrderEvent {
    Jiffies time = 0;
    OrderId order_id = 0;
    SymbolId symbol = 0;
    Session session = Session::Regular;
    Activity activity = Activity::Entry;
    Side side = Side::Buy;
    bool market = false;
    bool stop_loss = false;
    bool ioc = false;
    Qty disclosed = 0;
    Qty qty = 0;
    Price price = 0;
    Price trigger = 0;
};

struct TradeEvent {
    Jiffies time = 0;
    std::uint64_t trade_id = 0;
    SymbolId symbol = 0;
    Session session = Session::Regular;
    Price price = 0;
    Qty qty = 0;
    OrderId buy_id = 0;
    OrderId sell_id = 0;
};

} // namespace nse::data
