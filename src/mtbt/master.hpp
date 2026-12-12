#pragma once

// The contract master file, cm_contract_stream_info.csv: which contract (token) is sent on
// which stream. NSE publishes it daily; we don't have NSE's, so the feed builder writes its
// own in the same format (docs/nse-format.md, "Streams and the master file").

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nse::mtbt {

// One CM contract. The file's other fields are fixed for CM: instrument "EQUITY", expiry 0,
// strike 0; the "option type" column carries the series.
struct Contract {
    std::int16_t stream_id = 0;
    std::int32_t token = 0;
    std::string symbol; // 1 to 10 characters
    std::string series; // 2 characters: "EQ", "BE", ...

    friend bool operator==(const Contract&, const Contract&) = default;
};

struct ContractMaster {
    std::int32_t generated_at = 0; // seconds since 1 Jan 1980 00:00
    std::vector<Contract> contracts;

    friend bool operator==(const ContractMaster&, const ContractMaster&) = default;
};

// Header line "generated_at,count," then one "C,stream,token,EQUITY,symbol,0,0,series," per
// contract: the spec says every field is followed by a comma. Lines end with LF.
// Throws std::invalid_argument for a value the file can't hold.
std::string format_contract_master(const ContractMaster& master);

// The inverse. Tolerates CRLF line ends. On failure returns nullopt and, if `error` is
// given, says which line and why.
std::optional<ContractMaster> parse_contract_master(std::string_view text, std::string* error = nullptr);

// Splits `contracts` contracts (in token order) into `streams` contiguous blocks of nearly
// equal size, numbered from 1, as in the spec's example (contracts 1-4 on stream 1, 5-8 on
// stream 2, ...). Returns each contract's stream. Needs 1 <= streams <= 32,767.
std::vector<std::int16_t> block_streams(std::size_t contracts, int streams);

} // namespace nse::mtbt
