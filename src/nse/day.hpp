#pragma once

// Loading one trading day: NSE's order and trade files plus the bhavcopy.
// Every line is validated; the first bad line stops the load with its file name,
// line number and reason (the inputs are checksummed, so a bad line means a bug
// or a wrong file, never something to skip silently).

#include "nse/records.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nse::data {

struct Instrument {
    std::string symbol;
    std::string series;
};

// Maps (symbol, series) to a dense SymbolId in order of first appearance.
class SymbolTable {
public:
    SymbolId intern(const std::string& symbol, const std::string& series);
    std::optional<SymbolId> find(const std::string& symbol, const std::string& series) const;
    const Instrument& at(SymbolId id) const { return instruments_.at(id); }
    std::size_t size() const { return instruments_.size(); }
    std::string name(SymbolId id) const; // "SYMBOL-SERIES"

private:
    static std::string key(const std::string& symbol, const std::string& series);
    std::vector<Instrument> instruments_;
    std::unordered_map<std::string, SymbolId> ids_;
};

struct LoadCounts {
    std::size_t order_lines = 0;
    std::size_t order_lines_test = 0; // skipped: NSE test symbols
    std::size_t trade_lines = 0;
    std::size_t trade_lines_test = 0;
};

enum class Segment : std::uint8_t { Cm, Fo };

struct Day {
    Segment segment = Segment::Cm;
    // CM: one instrument per (symbol, series). F&O: one per contract, interned as
    // (underlying, contract_series(contract)), so names read "SBIN-FUTSTK-25Apr2024-0-FF".
    SymbolTable instruments;
    std::vector<Contract> contracts; // F&O only: the contract of each SymbolId
    std::vector<OrderEvent> orders;  // file order, which is time order
    std::vector<TradeEvent> trades;  // file order, which is time order
    LoadCounts counts;
};

// Reads one segment's order and trade files: CM (87/100-byte records) or F&O (112/124).
// Throws std::runtime_error naming the file, line number and reason on the first bad line.
// F&O: each leg of a multi-leg or spread order is its own record, so one order number can
// appear on several contracts; (order number, contract) names one leg.
Day load_day(const std::filesystem::path& orders_file, const std::filesystem::path& trades_file,
             Segment segment = Segment::Cm);

// "OPTSTK-25Apr2024-155000-CE": instrument, expiry, strike in paise, option type.
std::string contract_series(const Contract& contract);

// Tick size per instrument, inferred from the data (docs/rules/tick-size.md):
// 5 paise if every order and trade price is a multiple of 5, otherwise 1 paisa.
std::vector<Price> infer_tick_sizes(const Day& day);

// F&O lot size per instrument, inferred from the data (docs/data-format.md): the gcd of
// every order and trade quantity of its underlying (futures and options agree for 28 of
// 28 underlyings). CM: 1 for every instrument.
std::vector<Qty> infer_lot_sizes(const Day& day);

// The usual locations under a data directory laid out by scripts/fetch_data.sh.
struct DataFiles {
    std::filesystem::path orders;
    std::filesystem::path trades;
    std::filesystem::path bhavcopy; // CM only; empty for F&O
};
DataFiles find_data_files(const std::filesystem::path& data_dir, Segment segment = Segment::Cm);
// $NSE_DATA_DIR, else ~/data/nse.
std::filesystem::path default_data_dir();

// --- bhavcopy (end-of-day summary per instrument) ---------------------------

struct BhavRow {
    std::string symbol;
    std::string series;
    Price open = 0;
    Price high = 0;
    Price low = 0;
    Price close = 0;
    Price last = 0;
    Price prev_close = 0;
    Qty volume = 0;
    std::int64_t trades = 0;
};

// Reads cmDDMMMYYYYbhav.csv. Throws std::runtime_error on a malformed file.
std::vector<BhavRow> load_bhavcopy(const std::filesystem::path& file);

// Parses one bhavcopy CSV data line (exposed for tests).
std::optional<BhavRow> parse_bhav_line(std::string_view line);

} // namespace nse::data
