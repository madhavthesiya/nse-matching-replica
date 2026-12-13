#pragma once

// Fixed-width parsers and writers for NSE layout v1.11 lines (CM and F&O), plus helpers for
// jiffy timestamps and rupee prices. Hand-written: every field is checked
// (length, digits, allowed letters) and a failure says which field and why.

#include "nse/records.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace nse::data {

// Parses one line (without the trailing newline; a trailing '\r' is tolerated).
// On failure returns nullopt and, if `error` is given, a reason naming the field.
std::optional<OrderLine> parse_order_line(std::string_view line, std::string* error = nullptr);
std::optional<TradeLine> parse_trade_line(std::string_view line, std::string* error = nullptr);

// The exact inverse of the parsers (used by round-trip tests and to write synthetic
// NSE-format files for CI). Throws std::invalid_argument if a value doesn't fit its field.
std::string format_order_line(const OrderLine& order);
std::string format_trade_line(const TradeLine& trade);

// The same for F&O records (112-byte orders, 124-byte trades).
std::optional<FoOrderLine> parse_fo_order_line(std::string_view line, std::string* error = nullptr);
std::optional<FoTradeLine> parse_fo_trade_line(std::string_view line, std::string* error = nullptr);
std::string format_fo_order_line(const FoOrderLine& order);
std::string format_fo_trade_line(const FoTradeLine& trade);

// Exchange test instruments ("...NSETEST") must be ignored.
bool is_test_symbol(std::string_view symbol);

// Jiffies: 65,536 per second since 1 Jan 1980 00:00, on the IST clock.
inline constexpr Jiffies kJiffiesPerSecond = 65'536;
inline constexpr Jiffies kSecondsPerDay = 86'400;

// Time of day as "HH:MM:SS.mmm" (milliseconds truncated).
std::string format_time_of_day(Jiffies time);
// Jiffies since midnight of the same day.
Jiffies time_of_day(Jiffies time);
// The jiffy value of HH:MM:SS on the same day as `reference`.
Jiffies same_day_at(Jiffies reference, int hours, int minutes, int seconds);

// "97.44" -> 9744 paise, "112" -> 11200, "0.5" -> 50. At most two decimals.
std::optional<Price> parse_rupees(std::string_view text);

} // namespace nse::data
