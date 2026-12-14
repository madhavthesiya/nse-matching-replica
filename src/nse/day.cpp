#include "nse/day.hpp"

#include "nse/parse.hpp"

#include <cstdlib>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace nse::data {

// ---------------------------------------------------------------------------
// SymbolTable
// ---------------------------------------------------------------------------

std::string SymbolTable::key(const std::string& symbol, const std::string& series) {
    return symbol + '-' + series;
}

SymbolId SymbolTable::intern(const std::string& symbol, const std::string& series) {
    const auto [it, inserted] =
        ids_.try_emplace(key(symbol, series), static_cast<SymbolId>(instruments_.size()));
    if (inserted) {
        instruments_.push_back(Instrument{symbol, series});
    }
    return it->second;
}

std::optional<SymbolId> SymbolTable::find(const std::string& symbol,
                                          const std::string& series) const {
    const auto it = ids_.find(key(symbol, series));
    if (it == ids_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::string SymbolTable::name(SymbolId id) const {
    const Instrument& i = at(id);
    return key(i.symbol, i.series);
}

// ---------------------------------------------------------------------------
// Orders and trades
// ---------------------------------------------------------------------------

namespace {

std::ifstream open_or_throw(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + file.string());
    }
    return in;
}

[[noreturn]] void bad_line(const std::filesystem::path& file, std::size_t line_no,
                           const std::string& why) {
    throw std::runtime_error(file.string() + ":" + std::to_string(line_no) + ": " + why);
}

Day load_cm_day(const std::filesystem::path& orders_file,
                const std::filesystem::path& trades_file) {
    Day day;
    std::string line;
    std::string error;

    {
        std::ifstream in = open_or_throw(orders_file);
        std::size_t line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            const auto o = parse_order_line(line, &error);
            if (!o) {
                bad_line(orders_file, line_no, error);
            }
            ++day.counts.order_lines;
            if (is_test_symbol(o->symbol)) {
                ++day.counts.order_lines_test;
                continue;
            }
            OrderEvent e;
            e.time = o->time;
            e.order_id = o->order_id;
            e.symbol = day.instruments.intern(o->symbol, o->series);
            e.session = o->session;
            e.activity = o->activity;
            e.side = o->side;
            e.market = o->market;
            e.stop_loss = o->stop_loss;
            e.ioc = o->ioc;
            e.disclosed = o->disclosed;
            e.qty = o->qty;
            e.price = o->price;
            e.trigger = o->trigger;
            day.orders.push_back(e);
        }
    }
    {
        std::ifstream in = open_or_throw(trades_file);
        std::size_t line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            const auto t = parse_trade_line(line, &error);
            if (!t) {
                bad_line(trades_file, line_no, error);
            }
            ++day.counts.trade_lines;
            if (is_test_symbol(t->symbol)) {
                ++day.counts.trade_lines_test;
                continue;
            }
            TradeEvent e;
            e.time = t->time;
            e.trade_id = t->trade_id;
            e.symbol = day.instruments.intern(t->symbol, t->series);
            e.session = t->session;
            e.price = t->price;
            e.qty = t->qty;
            e.buy_id = t->buy_id;
            e.sell_id = t->sell_id;
            day.trades.push_back(e);
        }
    }
    return day;
}

} // namespace

std::string contract_series(const Contract& c) {
    return c.instrument + '-' + c.expiry + '-' + std::to_string(c.strike) + '-' + c.option_type;
}

namespace {

Day load_fo_day(const std::filesystem::path& orders_file,
                const std::filesystem::path& trades_file) {
    Day day;
    day.segment = Segment::Fo;
    std::string line;
    std::string error;

    const auto intern = [&day](const Contract& c) {
        const SymbolId id = day.instruments.intern(c.symbol, contract_series(c));
        if (id == day.contracts.size()) {
            day.contracts.push_back(c);
        }
        return id;
    };

    {
        std::ifstream in = open_or_throw(orders_file);
        std::size_t line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            const auto o = parse_fo_order_line(line, &error);
            if (!o) {
                bad_line(orders_file, line_no, error);
            }
            ++day.counts.order_lines;
            if (is_test_symbol(o->contract.symbol)) {
                ++day.counts.order_lines_test;
                continue;
            }
            OrderEvent e;
            e.time = o->time;
            e.order_id = o->order_id;
            e.symbol = intern(o->contract);
            e.session = o->session;
            e.activity = o->activity;
            e.side = o->side;
            e.market = o->market;
            e.stop_loss = o->stop_loss;
            e.ioc = o->ioc;
            e.combination = o->combination;
            e.disclosed = o->disclosed;
            e.qty = o->qty;
            e.price = o->price_negative ? -o->price : o->price;
            e.trigger = o->trigger;
            day.orders.push_back(e);
        }
    }
    {
        std::ifstream in = open_or_throw(trades_file);
        std::size_t line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            const auto t = parse_fo_trade_line(line, &error);
            if (!t) {
                bad_line(trades_file, line_no, error);
            }
            ++day.counts.trade_lines;
            if (is_test_symbol(t->contract.symbol)) {
                ++day.counts.trade_lines_test;
                continue;
            }
            TradeEvent e;
            e.time = t->time;
            e.trade_id = t->trade_id;
            e.symbol = intern(t->contract);
            e.session = t->session;
            e.price = t->price;
            e.qty = t->qty;
            e.buy_id = t->buy_id;
            e.sell_id = t->sell_id;
            day.trades.push_back(e);
        }
    }
    return day;
}

} // namespace

Day load_day(const std::filesystem::path& orders_file, const std::filesystem::path& trades_file,
             Segment segment) {
    return segment == Segment::Fo ? load_fo_day(orders_file, trades_file)
                                  : load_cm_day(orders_file, trades_file);
}

std::vector<Price> infer_tick_sizes(const Day& day) {
    std::vector<Price> gcd(day.instruments.size(), 0);
    for (const OrderEvent& o : day.orders) {
        if (o.price > 0) {
            gcd[o.symbol] = std::gcd(gcd[o.symbol], o.price);
        }
    }
    for (const TradeEvent& t : day.trades) {
        gcd[t.symbol] = std::gcd(gcd[t.symbol], t.price);
    }
    std::vector<Price> ticks(gcd.size());
    for (std::size_t s = 0; s < gcd.size(); ++s) {
        ticks[s] = gcd[s] % 5 == 0 ? 5 : 1;
    }
    return ticks;
}

std::vector<Qty> infer_lot_sizes(const Day& day) {
    std::vector<Qty> lots(day.instruments.size(), 1);
    if (day.segment != Segment::Fo) {
        return lots;
    }
    std::unordered_map<std::string, Qty> by_underlying;
    const auto add = [&](SymbolId s, Qty q) {
        if (s < day.contracts.size() && q > 0) {
            Qty& g = by_underlying[day.contracts[s].symbol];
            g = std::gcd(g, q);
        }
    };
    for (const OrderEvent& o : day.orders) {
        add(o.symbol, o.qty);
    }
    for (const TradeEvent& t : day.trades) {
        add(t.symbol, t.qty);
    }
    for (std::size_t s = 0; s < lots.size() && s < day.contracts.size(); ++s) {
        const Qty g = by_underlying[day.contracts[s].symbol];
        lots[s] = g > 0 ? g : 1;
    }
    return lots;
}

DataFiles find_data_files(const std::filesystem::path& data_dir, Segment segment) {
    DataFiles f;
    if (segment == Segment::Fo) {
        const std::filesystem::path fo = data_dir / "raw" / "fo" / "FAO";
        f.orders = fo / "FAO_Orders_DDMMYYYY_XX.txt";
        f.trades = fo / "FAO_Trades_DDMMYYYY_XX.txt";
        return f;
    }
    const std::filesystem::path cm = data_dir / "raw" / "cm" / "CM segment";
    f.orders = cm / "CASH_Orders_DDMMYYYY.txt";
    f.trades = cm / "CASH_Trades_DDMMYYYY.txt";
    const std::filesystem::path bhav_dir = data_dir / "raw" / "bhavcopy";
    if (std::filesystem::is_directory(bhav_dir)) {
        for (const auto& entry : std::filesystem::directory_iterator(bhav_dir)) {
            if (entry.path().extension() == ".csv") {
                f.bhavcopy = entry.path();
            }
        }
    }
    return f;
}

std::filesystem::path default_data_dir() {
    if (const char* env = std::getenv("NSE_DATA_DIR")) {
        return env;
    }
    if (const char* home = std::getenv("HOME")) {
        return std::filesystem::path(home) / "data" / "nse";
    }
    return "data/nse";
}

// ---------------------------------------------------------------------------
// Bhavcopy
// ---------------------------------------------------------------------------

namespace {

std::vector<std::string_view> split_csv(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = line.find(',', start);
        if (comma == std::string_view::npos) {
            fields.push_back(line.substr(start));
            return fields;
        }
        fields.push_back(line.substr(start, comma - start));
        start = comma + 1;
    }
}

std::optional<std::int64_t> parse_count(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

constexpr std::string_view kBhavHeader =
    "SYMBOL,SERIES,OPEN,HIGH,LOW,CLOSE,LAST,PREVCLOSE,TOTTRDQTY,TOTTRDVAL,TIMESTAMP,TOTALTRADES,ISIN";

} // namespace

std::optional<BhavRow> parse_bhav_line(std::string_view line) {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    const auto f = split_csv(line);
    if (f.size() < 13) {
        return std::nullopt;
    }
    BhavRow row;
    row.symbol.assign(f[0]);
    row.series.assign(f[1]);
    const auto open = parse_rupees(f[2]);
    const auto high = parse_rupees(f[3]);
    const auto low = parse_rupees(f[4]);
    const auto close = parse_rupees(f[5]);
    const auto last = parse_rupees(f[6]);
    const auto prev = parse_rupees(f[7]);
    const auto volume = parse_count(f[8]);
    const auto trades = parse_count(f[11]);
    if (row.symbol.empty() || !open || !high || !low || !close || !last || !prev || !volume ||
        !trades) {
        return std::nullopt;
    }
    row.open = *open;
    row.high = *high;
    row.low = *low;
    row.close = *close;
    row.last = *last;
    row.prev_close = *prev;
    row.volume = *volume;
    row.trades = *trades;
    return row;
}

std::vector<BhavRow> load_bhavcopy(const std::filesystem::path& file) {
    std::ifstream in = open_or_throw(file);
    std::string line;
    if (!std::getline(in, line) || std::string_view(line).substr(0, kBhavHeader.size()) != kBhavHeader) {
        throw std::runtime_error(file.string() + ": unexpected bhavcopy header");
    }
    std::vector<BhavRow> rows;
    std::size_t line_no = 1;
    while (std::getline(in, line)) {
        ++line_no;
        if (line.empty() || line == "\r") {
            continue;
        }
        auto row = parse_bhav_line(line);
        if (!row) {
            bad_line(file, line_no, "malformed bhavcopy row");
        }
        rows.push_back(std::move(*row));
    }
    return rows;
}

} // namespace nse::data
