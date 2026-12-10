#pragma once

// The replication report (plan section 10.5) and the golden files.
//
// Every Mode M difference falls into one of four categories:
//   1. an inferred NSE rule the engine cannot reproduce (named)
//   2. a data boundary (the file is cut inside its final jiffy)
//   3. an engine bug: must be zero (S6)
//   4. unexplained: listed one by one
//
// The golden files are derived numbers only (prices, counts, hashes), never NSE records.
// They are committed under tests/golden/, so a later change (Stage 3 speed work) can show
// it changed no result.

#include "nse/day.hpp"
#include "replay/auction_replay.hpp"
#include "replay/matching_replay.hpp"
#include "replay/oracle.hpp"

#include <filesystem>
#include <string>

namespace nse::replay {

enum class ReportCategory : std::uint8_t { InferredRule, DataBoundary, EngineBug, Unexplained };
const char* to_string(ReportCategory c);
ReportCategory category_of(MismatchClass c);

struct ReplicationRun {
    const data::Day& day;
    const OracleReport& oracle;     // Mode O
    const AuctionReport& auction;   // Mode A
    const MatchingReport& matching; // Mode M
    const MatchingRules& rules;
};

// The whole report as JSON. `machine_json`, if not empty, is embedded as "machine" as is
// (scripts/machine_info.sh writes it).
std::string replication_json(const ReplicationRun& run, const std::string& machine_json);

// Writes auction.csv, book-0915.csv and mode-m.csv into `dir` (created if needed).
void write_golden(const ReplicationRun& run, const std::filesystem::path& dir);

} // namespace nse::replay
