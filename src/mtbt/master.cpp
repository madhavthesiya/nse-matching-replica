#include "mtbt/master.hpp"

#include <charconv>
#include <limits>
#include <stdexcept>

namespace nse::mtbt {

namespace {

bool valid_symbol(std::string_view s) {
    if (s.empty() || s.size() > 10) {
        return false;
    }
    for (const char c : s) {
        if (c <= ' ' || c > '~' || c == ',') {
            return false;
        }
    }
    return true;
}

bool valid_series(std::string_view s) {
    if (s.size() != 2) {
        return false;
    }
    for (const char c : s) {
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return true;
}

// Splits "a,b,c," into {"a","b","c"}: every field must end with a comma.
bool split_fields(std::string_view line, std::vector<std::string_view>& fields) {
    fields.clear();
    if (line.empty() || line.back() != ',') {
        return false;
    }
    std::size_t start = 0;
    while (start < line.size()) {
        const std::size_t comma = line.find(',', start);
        fields.push_back(line.substr(start, comma - start));
        start = comma + 1;
    }
    return true;
}

template <class T>
bool parse_int(std::string_view text, T& out) {
    if (text.empty()) {
        return false;
    }
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc{} && ptr == end;
}

bool fail(std::string* error, std::size_t line_no, const char* why) {
    if (error != nullptr) {
        *error = "line " + std::to_string(line_no) + ": " + why;
    }
    return false;
}

} // namespace

std::string format_contract_master(const ContractMaster& master) {
    if (master.contracts.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        throw std::invalid_argument("contract master: too many contracts");
    }
    std::string out = std::to_string(master.generated_at) + "," +
                      std::to_string(master.contracts.size()) + ",\n";
    for (const Contract& c : master.contracts) {
        if (!valid_symbol(c.symbol)) {
            throw std::invalid_argument("contract master: symbol must be 1-10 printable characters, no comma");
        }
        if (!valid_series(c.series)) {
            throw std::invalid_argument("contract master: series must be 2 letters or digits");
        }
        out += "C,";
        out += std::to_string(c.stream_id);
        out += ',';
        out += std::to_string(c.token);
        out += ",EQUITY,";
        out += c.symbol;
        out += ",0,0,";
        out += c.series;
        out += ",\n";
    }
    return out;
}

std::optional<ContractMaster> parse_contract_master(std::string_view text, std::string* error) {
    ContractMaster master;
    std::vector<std::string_view> fields;
    std::size_t line_no = 0;
    std::int32_t expected = -1;

    while (!text.empty()) {
        const std::size_t newline = text.find('\n');
        if (newline == std::string_view::npos) {
            fail(error, line_no + 1, "missing line end");
            return std::nullopt;
        }
        std::string_view line = text.substr(0, newline);
        text.remove_prefix(newline + 1);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        ++line_no;
        if (!split_fields(line, fields)) {
            fail(error, line_no, "every field must end with a comma");
            return std::nullopt;
        }

        if (line_no == 1) {
            if (fields.size() != 2 || !parse_int(fields[0], master.generated_at) ||
                !parse_int(fields[1], expected) || expected < 0) {
                fail(error, line_no, "header must be generation time, contract count");
                return std::nullopt;
            }
            continue;
        }

        Contract c;
        if (fields.size() != 8 || fields[0] != "C") {
            fail(error, line_no, "expected 8 fields starting with C");
            return std::nullopt;
        }
        if (!parse_int(fields[1], c.stream_id) || !parse_int(fields[2], c.token)) {
            fail(error, line_no, "stream and token must be numbers");
            return std::nullopt;
        }
        if (fields[3] != "EQUITY" || fields[5] != "0" || fields[6] != "0") {
            fail(error, line_no, "CM contracts are EQUITY with expiry 0 and strike 0");
            return std::nullopt;
        }
        if (!valid_symbol(fields[4]) || !valid_series(fields[7])) {
            fail(error, line_no, "bad symbol or series");
            return std::nullopt;
        }
        c.symbol.assign(fields[4]);
        c.series.assign(fields[7]);
        master.contracts.push_back(std::move(c));
    }

    if (line_no == 0) {
        fail(error, 1, "empty file");
        return std::nullopt;
    }
    if (master.contracts.size() != static_cast<std::size_t>(expected)) {
        fail(error, line_no, "contract count in the header does not match the records");
        return std::nullopt;
    }
    return master;
}

std::vector<std::int16_t> block_streams(std::size_t contracts, int streams) {
    if (streams < 1 || streams > std::numeric_limits<std::int16_t>::max()) {
        throw std::invalid_argument("block_streams: streams must be 1..32767");
    }
    std::vector<std::int16_t> out(contracts);
    const auto s = static_cast<std::size_t>(streams);
    for (std::size_t i = 0; i < contracts; ++i) {
        out[i] = static_cast<std::int16_t>(1 + i * s / contracts); // i < contracts, so <= streams
    }
    return out;
}

} // namespace nse::mtbt
