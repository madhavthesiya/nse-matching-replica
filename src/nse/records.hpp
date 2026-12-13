#pragma once

// NSE historical order and trade records, layout v1.11 (the free samples' layout), for the
// cash market (CM) and futures & options (F&O). Field offsets are in docs/data-format.md.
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
inline constexpr std::size_t kFoOrderLineLength = 112; // F&O orders, layout v1.11
inline constexpr std::size_t kFoTradeLineLength = 124; // F&O trades, layout v1.11

enum class Session : std::uint8_t {
    PreOpen, // record indicator "PO": 09:00 - 09:08 call auction order entry
    Regular, // record indicator "RM": continuous trading from 09:15
};

enum class Activity : std::uint8_t {
    Entry,  // '1'
    Cancel, // '3'
    Modify, // '4'
};

// F&O order field "combination type": how an order combines contracts. CM has no such
// field, so every CM order is None.
enum class Combination : std::uint8_t {
    None,     // '*' an ordinary single-contract order
    TwoLeg,   // '2' 2-leg order: one record per leg, all with the same order number
    ThreeLeg, // '3' 3-leg order
    Spread,   // 'S' spread order: its price is the difference between its two legs
};

// One F&O contract, as each F&O record spells it out.
struct Contract {
    std::string symbol;      // underlying, without the 'b' padding
    std::string instrument;  // FUTIDX, FUTSTK, OPTIDX or OPTSTK
    std::string expiry;      // as written, e.g. "25Apr2024"
    Price strike = 0;        // paise; 0 for futures
    std::string option_type; // CE, PE, CA, PA; FF for futures

    friend bool operator==(const Contract&, const Contract&) = default;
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

// F&O order record. Field meanings that differ from CM are in docs/data-format.md.
struct FoOrderLine {
    Session session = Session::Regular;
    OrderId order_id = 0;
    Jiffies time = 0;
    Side side = Side::Buy;
    Activity activity = Activity::Entry;
    Contract contract;
    Qty disclosed = 0; // "volume disclosed": not an iceberg slice in F&O (docs/data-format.md)
    Qty qty = 0;       // shares, although the spec says lots
    Price price = 0;   // paise, unsigned as written; see price_negative
    Price trigger = 0;
    bool market = false;
    bool stop_loss = false;
    bool ioc = false;
    Combination combination = Combination::None;
    std::uint8_t algo = 0;
    std::uint8_t client = 0;
    bool price_negative = false; // last field 'N': a spread order's price is below zero

    friend bool operator==(const FoOrderLine&, const FoOrderLine&) = default;
};

struct FoTradeLine {
    Session session = Session::Regular;
    std::uint64_t trade_id = 0; // 17 digits in F&O (16 in CM)
    Jiffies time = 0;
    Contract contract;
    Price price = 0;
    Qty qty = 0;
    OrderId buy_id = 0;
    std::uint8_t buy_algo = 0;
    std::uint8_t buy_client = 0;
    OrderId sell_id = 0;
    std::uint8_t sell_algo = 0;
    std::uint8_t sell_client = 0;

    friend bool operator==(const FoTradeLine&, const FoTradeLine&) = default;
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
    Combination combination = Combination::None; // F&O only
    Qty disclosed = 0; // as recorded; an iceberg slice in CM only
    Qty qty = 0;
    Price price = 0; // negative only for F&O spread orders with a negative spread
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
