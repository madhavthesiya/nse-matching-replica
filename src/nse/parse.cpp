#include "nse/parse.hpp"

#include <cstdio>
#include <stdexcept>

namespace nse::data {

namespace {

// --- reading fields -------------------------------------------------------

struct Reader {
    std::string_view line;
    std::string* error;

    bool fail(const char* field, const char* why) const {
        if (error != nullptr) {
            *error = std::string(field) + ": " + why;
        }
        return false;
    }

    std::string_view at(std::size_t offset, std::size_t length) const {
        return line.substr(offset, length);
    }

    bool digits(std::size_t offset, std::size_t length, const char* field, std::int64_t& out) const {
        std::int64_t value = 0;
        for (const char c : at(offset, length)) {
            if (c < '0' || c > '9') {
                return fail(field, "expected digits");
            }
            value = value * 10 + (c - '0');
        }
        out = value;
        return true;
    }

    bool digit(std::size_t offset, const char* field, std::uint8_t& out) const {
        const char c = line[offset];
        if (c < '0' || c > '9') {
            return fail(field, "expected a digit");
        }
        out = static_cast<std::uint8_t>(c - '0');
        return true;
    }

    bool flag(std::size_t offset, const char* field, bool& out) const {
        const char c = line[offset];
        if (c != 'Y' && c != 'N') {
            return fail(field, "expected Y or N");
        }
        out = c == 'Y';
        return true;
    }

    bool session(Session& out) const {
        const std::string_view ri = at(0, 2);
        if (ri == "PO") {
            out = Session::PreOpen;
        } else if (ri == "RM") {
            out = Session::Regular;
        } else {
            return fail("record indicator", "expected PO or RM");
        }
        if (at(2, 4) != "CASH") {
            return fail("segment", "expected CASH");
        }
        return true;
    }

    // Symbols are right-aligned and padded on the left with 'b'.
    bool symbol(std::size_t offset, std::string& out) const {
        std::string_view s = at(offset, 10);
        const std::size_t first = s.find_first_not_of('b');
        if (first == std::string_view::npos) {
            return fail("symbol", "empty");
        }
        s.remove_prefix(first);
        for (const char c : s) {
            if (c <= ' ' || c > '~') {
                return fail("symbol", "non-printable character");
            }
        }
        out.assign(s);
        return true;
    }

    bool series(std::size_t offset, std::string& out) const {
        const std::string_view s = at(offset, 2);
        for (const char c : s) {
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
            if (!ok) {
                return fail("series", "expected two letters or digits");
            }
        }
        out.assign(s);
        return true;
    }
};

std::string_view without_cr(std::string_view line) {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

// --- writing fields -------------------------------------------------------

void put_digits(std::string& out, std::int64_t value, std::size_t width, const char* field) {
    if (value < 0) {
        throw std::invalid_argument(std::string(field) + ": negative value");
    }
    std::string text = std::to_string(value);
    if (text.size() > width) {
        throw std::invalid_argument(std::string(field) + ": too wide for its field");
    }
    out.append(width - text.size(), '0');
    out += text;
}

void put_unsigned(std::string& out, std::uint64_t value, std::size_t width, const char* field) {
    std::string text = std::to_string(value);
    if (text.size() > width) {
        throw std::invalid_argument(std::string(field) + ": too wide for its field");
    }
    out.append(width - text.size(), '0');
    out += text;
}

void put_symbol(std::string& out, const std::string& symbol) {
    if (symbol.empty() || symbol.size() > 10) {
        throw std::invalid_argument("symbol: must be 1 to 10 characters");
    }
    out.append(10 - symbol.size(), 'b');
    out += symbol;
}

void put_series(std::string& out, const std::string& series) {
    if (series.size() != 2) {
        throw std::invalid_argument("series: must be 2 characters");
    }
    out += series;
}

void put_digit(std::string& out, std::uint8_t value, const char* field) {
    if (value > 9) {
        throw std::invalid_argument(std::string(field) + ": must be 0..9");
    }
    out += static_cast<char>('0' + value);
}

const char* session_text(Session s) { return s == Session::PreOpen ? "PO" : "RM"; }

} // namespace

// ---------------------------------------------------------------------------

std::optional<OrderLine> parse_order_line(std::string_view raw, std::string* error) {
    const std::string_view line = without_cr(raw);
    const Reader r{line, error};
    if (line.size() != kOrderLineLength) {
        r.fail("order line", "wrong length");
        return std::nullopt;
    }

    OrderLine o;
    std::int64_t id = 0;
    const char side = line[36];
    const char activity = line[37];
    bool ok = r.session(o.session) && r.digits(6, 16, "order number", id) &&
              r.digits(22, 14, "time", o.time);
    if (ok && side != 'B' && side != 'S') {
        ok = r.fail("side", "expected B or S");
    }
    if (ok && activity != '1' && activity != '3' && activity != '4') {
        ok = r.fail("activity", "expected 1, 3 or 4");
    }
    ok = ok && r.symbol(38, o.symbol) && r.series(48, o.series) &&
         r.digits(50, 8, "disclosed quantity", o.disclosed) &&
         r.digits(58, 8, "quantity", o.qty) && r.digits(66, 8, "price", o.price) &&
         r.digits(74, 8, "trigger price", o.trigger) && r.flag(82, "market flag", o.market) &&
         r.flag(83, "stop-loss flag", o.stop_loss) && r.flag(84, "IOC flag", o.ioc) &&
         r.digit(85, "algo indicator", o.algo) && r.digit(86, "client type", o.client);
    if (!ok) {
        return std::nullopt;
    }
    o.order_id = static_cast<OrderId>(id);
    o.side = side == 'B' ? Side::Buy : Side::Sell;
    o.activity = activity == '1'   ? Activity::Entry
                 : activity == '3' ? Activity::Cancel
                                   : Activity::Modify;
    return o;
}

std::optional<TradeLine> parse_trade_line(std::string_view raw, std::string* error) {
    const std::string_view line = without_cr(raw);
    const Reader r{line, error};
    if (line.size() != kTradeLineLength) {
        r.fail("trade line", "wrong length");
        return std::nullopt;
    }

    TradeLine t;
    std::int64_t trade_id = 0;
    std::int64_t buy = 0;
    std::int64_t sell = 0;
    const bool ok =
        r.session(t.session) && r.digits(6, 16, "trade number", trade_id) &&
        r.digits(22, 14, "time", t.time) && r.symbol(36, t.symbol) && r.series(46, t.series) &&
        r.digits(48, 8, "price", t.price) && r.digits(56, 8, "quantity", t.qty) &&
        r.digits(64, 16, "buy order number", buy) && r.digit(80, "buy algo", t.buy_algo) &&
        r.digit(81, "buy client", t.buy_client) && r.digits(82, 16, "sell order number", sell) &&
        r.digit(98, "sell algo", t.sell_algo) && r.digit(99, "sell client", t.sell_client);
    if (!ok) {
        return std::nullopt;
    }
    t.trade_id = static_cast<std::uint64_t>(trade_id);
    t.buy_id = static_cast<OrderId>(buy);
    t.sell_id = static_cast<OrderId>(sell);
    return t;
}

std::string format_order_line(const OrderLine& o) {
    std::string out;
    out.reserve(kOrderLineLength);
    out += session_text(o.session);
    out += "CASH";
    put_unsigned(out, o.order_id, 16, "order number");
    put_digits(out, o.time, 14, "time");
    out += o.side == Side::Buy ? 'B' : 'S';
    out += o.activity == Activity::Entry ? '1' : o.activity == Activity::Cancel ? '3' : '4';
    put_symbol(out, o.symbol);
    put_series(out, o.series);
    put_digits(out, o.disclosed, 8, "disclosed quantity");
    put_digits(out, o.qty, 8, "quantity");
    put_digits(out, o.price, 8, "price");
    put_digits(out, o.trigger, 8, "trigger price");
    out += o.market ? 'Y' : 'N';
    out += o.stop_loss ? 'Y' : 'N';
    out += o.ioc ? 'Y' : 'N';
    put_digit(out, o.algo, "algo indicator");
    put_digit(out, o.client, "client type");
    return out;
}

std::string format_trade_line(const TradeLine& t) {
    std::string out;
    out.reserve(kTradeLineLength);
    out += session_text(t.session);
    out += "CASH";
    put_unsigned(out, t.trade_id, 16, "trade number");
    put_digits(out, t.time, 14, "time");
    put_symbol(out, t.symbol);
    put_series(out, t.series);
    put_digits(out, t.price, 8, "price");
    put_digits(out, t.qty, 8, "quantity");
    put_unsigned(out, t.buy_id, 16, "buy order number");
    put_digit(out, t.buy_algo, "buy algo");
    put_digit(out, t.buy_client, "buy client");
    put_unsigned(out, t.sell_id, 16, "sell order number");
    put_digit(out, t.sell_algo, "sell algo");
    put_digit(out, t.sell_client, "sell client");
    return out;
}

bool is_test_symbol(std::string_view symbol) {
    return symbol.find("NSETEST") != std::string_view::npos;
}

Jiffies time_of_day(Jiffies time) {
    return time % (kSecondsPerDay * kJiffiesPerSecond);
}

std::string format_time_of_day(Jiffies time) {
    const Jiffies t = time_of_day(time);
    const Jiffies seconds = t / kJiffiesPerSecond;
    const Jiffies millis = (t % kJiffiesPerSecond) * 1000 / kJiffiesPerSecond;
    char buf[48]; // room for any int64 field values, so the output can never be cut
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld.%03lld",
                  static_cast<long long>(seconds / 3600), static_cast<long long>(seconds / 60 % 60),
                  static_cast<long long>(seconds % 60), static_cast<long long>(millis));
    return buf;
}

Jiffies same_day_at(Jiffies reference, int hours, int minutes, int seconds) {
    const Jiffies midnight = reference - time_of_day(reference);
    return midnight + (static_cast<Jiffies>(hours) * 3600 + minutes * 60 + seconds) * kJiffiesPerSecond;
}

std::optional<Price> parse_rupees(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    Price rupees = 0;
    std::size_t i = 0;
    for (; i < text.size() && text[i] != '.'; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return std::nullopt;
        }
        rupees = rupees * 10 + (text[i] - '0');
    }
    Price paise = 0;
    if (i < text.size()) { // a '.' followed by one or two digits
        const std::string_view frac = text.substr(i + 1);
        if (frac.empty() || frac.size() > 2) {
            return std::nullopt;
        }
        for (const char c : frac) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
        }
        paise = (frac[0] - '0') * 10 + (frac.size() == 2 ? frac[1] - '0' : 0);
    }
    return rupees * 100 + paise;
}

} // namespace nse::data
